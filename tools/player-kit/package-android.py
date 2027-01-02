#!/usr/bin/env python3
"""Package the cross-built Android runtime; no game data or generated code."""
import argparse
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile


# Each ABI: zig 0.17.1's executable for that CPU's Linux (unmodified), clang's names for it.
# x86_64 is the emulator's: CI's self-test APK, which runs without ARM translation.
ABIS = {
    "arm64-v8a": {"zig": "e7eef14c4b674845fa65bbd6ad0dbf82037f6cb4364db7973ed23579a5fc26c0",
                  "triple": "aarch64-linux-android", "clang_arch": "aarch64", "machine": 183},
    "x86_64": {"zig": "58959f01285c05a74276f09327b551d42ed6006bf325a78dc661a024e314987b",
               "triple": "x86_64-linux-android", "clang_arch": "x86_64", "machine": 62},
}


def build_settings(build):
    settings = {}
    cache = build / "CMakeCache.txt"
    if cache.is_file():
        for line in cache.read_text(encoding="utf-8-sig").splitlines():
            match = re.fullmatch(r"([^/#][^:=]*):[A-Z]+=(.*)", line)
            if match:
                settings[match[1]] = match[2]
    return settings


def sdl_source(build, settings):
    if override := settings.get("FETCHCONTENT_SOURCE_DIR_SDL3"):
        if not override.endswith("-NOTFOUND"):
            return build / override
    deps = settings.get("FETCHCONTENT_BASE_DIR") or build / "_deps"
    return (build / deps if isinstance(deps, str) else deps) / "sdl3-src"


# The compiler's own headers for other processors than the phone's (vector intrinsics, megabytes of them),
# and for languages the game's code isn't in: never read there, and unpacked onto every phone.
OTHER_HEADERS = re.compile(
    r"^(cuda|hlsl|llvm_offload|llvm_libc|openmp|ppc|zos)_?\w*/|"
    r"^(altivec|hexagon|hvx|riscv|sifive|andes|velintrin|vecintrin|s390|msa|la?sxintrin|larch|wasm|spirv|opencl|nvptx|amdgpu|"
    r"gpuintrin|__clang_cuda|__clang_hip|arm_sve|arm_sme|arm_mve|arm_cde|htm)")
# Of the system's: what the prebuilt runtime was compiled with and the game's code never is, and libc++'s
# second copy of itself for C++03 (a third of its files).
OTHER_SYSTEM_HEADERS = {"EGL", "GLES", "GLES2", "GLES3", "KHR", "OMXAL", "SLES", "aaudio", "amidi", "camera", "drm", "media",
                        "mtd", "rdma", "scsi", "sound", "unicode", "video", "vulkan"}
X86_HEADERS = re.compile(r"^(?!arm|vec)\w*(intrin|intrin0|mm3dnow|cpuid|mm_malloc)\w*\.h$")


def wanted_header(name, prefix, spec):
    """Whether a header (its path under its folder) goes into the phone's compiler kit."""
    if prefix == "clang/include":
        return not OTHER_HEADERS.match(name) and (spec["clang_arch"] != "aarch64" or not X86_HEADERS.match(name))
    if prefix == "sysroot/usr/include":  # each processor's own system headers are in a folder by its name
        top = name.split("/")[0]
        return top == spec["triple"] or not (re.fullmatch(r"\w+-linux-android(eabi)?", top) or top in OTHER_SYSTEM_HEADERS
                                             or name.startswith("c++/v1/__cxx03/"))
    return True


def without_debug(ndk, path):
    """The file less its debug information, its functions' names kept (a crash report's). The NDK's own CMake
    files compile everything with -g, so the runtime and the tools carried several times their size of it."""
    for strip in sorted((ndk / "toolchains/llvm/prebuilt").glob("*/bin/llvm-strip*")):
        if strip.stem == "llvm-strip" and strip.stat().st_size:
            subprocess.run([str(strip), "--strip-debug", str(path)], check=True)
            return


def package_device_builder(kit, build, compiler, ndk, abi="arm64-v8a"):
    spec = ABIS[abi]
    with compiler.open("rb") as source:
        if hashlib.file_digest(source, "sha256").hexdigest() != spec["zig"]:
            raise ValueError(f"Use the unmodified Zig 0.17.1 Linux executable for {abi}.")
    properties = dict(line.split("=", 1) for line in (ndk / "source.properties").read_text().splitlines()
                      if "=" in line)
    properties = {key.strip(): value.strip() for key, value in properties.items()}
    if properties.get("Pkg.Revision") != "29.0.14206865":
        raise ValueError("The device builder requires the Android NDK r29 used for the game runtime.")
    toolchains = sorted(path for path in (ndk / "toolchains/llvm/prebuilt").glob("*")
                        if (path / "sysroot/usr/include/stdio.h").is_file())
    if len(toolchains) != 1:
        raise ValueError(f"Expected one complete Android NDK toolchain under {ndk / 'toolchains/llvm/prebuilt'}.")
    prebuilt = toolchains[0]
    sysroot = prebuilt / "sysroot"
    clang = prebuilt / "lib/clang/21"
    triple = spec["triple"]
    lib = sysroot / "usr/lib" / triple
    # The compiler's own headers (its intrinsics), from zig's release beside the executable:
    # the NDK's are its clang 21's, and zig's clang 22 doesn't have some builtins they use.
    headers = compiler.parent / "lib/include"
    if not (headers / "arm_neon.h").is_file():
        raise ValueError(f"Zig's lib/include folder is missing beside {compiler}: use its whole release.")
    tools = (("qilin", "lift"), ("qilin-disc", "disc"), ("qilin-dsp", "dsp"))
    for tool, _ in tools:
        path = build / tool
        with path.open("rb") as source:
            header = source.read(64)
        # ELF64 little-endian, executable or position-independent, for this ABI.
        kind = int.from_bytes(header[16:18], "little")
        machine = int.from_bytes(header[18:20], "little")
        if len(header) != 64 or header[:6] != b"\x7fELF\x02\x01" or kind not in (2, 3) or machine != spec["machine"]:
            raise ValueError(f"{path} is not an ELF executable for {abi}.")
    builder = kit / "device-builder"
    native = builder / "jniLibs" / abi
    native.mkdir(parents=True)
    shutil.copy2(compiler, native / "libqilin_clang.so")
    for source, bundled in tools:
        shutil.copy2(build / source, native / f"libqilin_{bundled}.so")
        without_debug(ndk, native / f"libqilin_{bundled}.so")
    assets = builder / "assets"
    assets.mkdir()
    without_debug(ndk, kit / "lib/libmkdd_android_kit.a")
    shutil.copytree(kit / "LICENSES", assets / "licenses")
    shutil.copy2(kit / "LICENSE.txt", assets / "licenses/Project.txt")
    shutil.copy2(compiler.with_name("LICENSE"), assets / "licenses/Zig.txt")
    shutil.copy2(ndk / "NOTICE.toolchain", assets / "licenses/NDK.txt")
    with zipfile.ZipFile(assets / "device-kit.zip", "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for source, prefix in ((kit / "include", "include"),
                               (headers, "clang/include"),
                               (sysroot / "usr/include", "sysroot/usr/include")):
            for path in sorted(source.rglob("*")):
                if path.is_file() and wanted_header(path.relative_to(source).as_posix(), prefix, spec):
                    archive.write(path, prefix + "/" + path.relative_to(source).as_posix())
        archive.write(kit / "plan.tsv", "plan.tsv")
        for plan in sorted((kit / "plans").glob("*/plan.tsv")):
            archive.write(plan, "plans/" + plan.parent.name + "/plan.tsv")
        # The self-test's stand-in for the sound recompiler's output (DeviceBuild.selfTest):
        # its program has no microcode.
        root = Path(__file__).resolve().parents[2]
        archive.write(root / "mkdd/src/dsp_no_ucode.cpp", "selftest/dsp_no_ucode.cpp")
        archive.write(kit / "lib/libmkdd_android_kit.a", "runtime.a")
        archive.write(clang / f"lib/linux/libclang_rt.builtins-{spec['clang_arch']}-android.a", "builtins.a")
        prefix = f"sysroot/usr/lib/{triple}"
        archive.write(clang / f"lib/linux/{spec['clang_arch']}/libunwind.a", f"{prefix}/libunwind.a")
        for name in ("libc++_static.a", "libc++abi.a"):
            archive.write(lib / name, f"{prefix}/{name}")
        for name in ("crtbegin_so.o", "crtend_so.o", "libandroid.so", "liblog.so",
                     "libOpenSLES.so", "libdl.so", "libm.so", "libc.so"):
            archive.write(lib / "33" / name, f"{prefix}/33/{name}")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("build", type=Path)
    p.add_argument("--sdl", type=Path, help="SDL3 checkout (default: from the Android build's CMake cache)")
    p.add_argument("--licenses", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--device-zig", type=Path, help="stage the on-device builder with this Zig executable")
    p.add_argument("--ndk", type=Path, help="NDK r29 used to build the Android runtime")
    p.add_argument("--abi", choices=sorted(ABIS), default="arm64-v8a",
                   help="the on-device builder's CPU (x86_64: CI's emulator self-test only)")
    a = p.parse_args()
    if (a.device_zig is None) != (a.ndk is None):
        p.error("--device-zig and --ndk must be supplied together")
    if a.abi != "arm64-v8a" and a.device_zig is None:
        p.error("--abi x86_64 is only supported with the on-device builder")
    if not a.licenses.is_dir():
        p.error(f"The license directory is missing: {a.licenses}")
    settings = build_settings(a.build)
    for key in ("ANDROID_ABI", "CMAKE_ANDROID_ARCH_ABI"):
        cached_abi = settings.get(key)
        if cached_abi and cached_abi != a.abi:
            p.error(f"The runtime build targets {cached_abi} ({key}), but the package requests {a.abi}.")
    runtime_archive = a.build / "android-kit/lib/libmkdd_android_kit.a"
    if not runtime_archive.is_file() or not runtime_archive.stat().st_size:
        p.error(f"The Android runtime archive is missing or empty: {runtime_archive}")
    if a.output.resolve() == runtime_archive.resolve() or (a.output.exists() and a.output.samefile(runtime_archive)):
        p.error("The package output must be separate from the runtime archive")
    sdl_project = (a.sdl or sdl_source(a.build, settings)) / "android-project"
    for required in ("app/src/main/java/org/libsdl/app/SDLActivity.java", "gradlew", "gradlew.bat",
                     "gradle/wrapper/gradle-wrapper.jar"):
        if not (sdl_project / required).is_file():
            p.error(f"SDL3's Android project is missing {sdl_project / required}")
    root = Path(__file__).resolve().parents[2]
    version_match = re.search(r"^project\(MarioKartDDQilinRecomp VERSION ([0-9]+\.[0-9]+\.[0-9]+) ",
                              (root / "CMakeLists.txt").read_text(encoding="utf-8"), re.M)
    if not version_match:
        p.error("CMakeLists.txt has no valid project version")
    version = version_match[1]
    if settings.get("CMAKE_PROJECT_VERSION", version) != version:
        p.error(f"The runtime archive was configured for {settings['CMAKE_PROJECT_VERSION']}; rebuild it for {version}.")
    architecture = "arm64" if a.abi == "arm64-v8a" else a.abi
    with tempfile.TemporaryDirectory() as temporary:
        kit = Path(temporary) / f"MarioKartDD--QilinRecomp-{version}-android-{architecture}"
        shutil.copytree(root / "tools/player-kit/android", kit, ignore=shutil.ignore_patterns(
            "__pycache__", ".gradle", ".cxx", ".externalNativeBuild", "build", "generated",
            "local.properties", "*.apk", "*.aab", "*.keystore", "*.jks"))
        (kit / "lib").mkdir()
        shutil.copy2(runtime_archive, kit / "lib")
        # (The headers the lifted code reads, and no others: each is part of the phone's kept files' keys.)
        subprocess.run([sys.executable, str(root / "tools/player-kit/check-kit-includes.py"), "--copy", str(kit / "include")], check=True)
        shutil.copy2(root / "data/GM4E01/plan.tsv", kit)
        # Each build's plan, for qilin lift --plans (GM4E01's; GM4P01's, the European release's, unchecked).
        for plan in sorted(root.glob("data/*/plan.tsv")):
            (kit / "plans" / plan.parent.name).mkdir(parents=True)
            shutil.copy2(plan, kit / "plans" / plan.parent.name / "plan.tsv")
        shutil.copytree(sdl_project / "app/src/main/java/org", kit / "app/src/main/java/org")
        for name in ("gradlew", "gradlew.bat", "gradle"):
            src, dst = sdl_project / name, kit / name
            shutil.copytree(src, dst) if src.is_dir() else shutil.copy2(src, dst)
        properties = kit / "gradle/wrapper/gradle-wrapper.properties"
        properties.write_text("distributionBase=GRADLE_USER_HOME\ndistributionPath=wrapper/dists\n"
                              "distributionUrl=https\\://services.gradle.org/distributions/gradle-8.12-bin.zip\n"
                              "distributionSha256Sum=7a00d51fb93147819aab76024feece20b6b84e420694101f276be952e08bef03\n"
                              "zipStoreBase=GRADLE_USER_HOME\nzipStorePath=wrapper/dists\n")
        shutil.copytree(a.licenses, kit / "LICENSES")
        shutil.copy2(root / "LICENSE", kit / "LICENSE.txt")
        (kit / "VERSION").write_text(version + "\n")
        if a.device_zig:
            try:
                package_device_builder(kit, a.build, a.device_zig, a.ndk, a.abi)
            except (OSError, ValueError) as error:
                p.error(str(error))
        a.output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".qilin-package-", dir=a.output.parent) as archive_dir:
            archive = Path(archive_dir) / "package.zip"
            with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as z:
                for path in sorted(kit.rglob("*")):
                    if path.is_file():
                        z.write(path, path.relative_to(kit.parent))
            archive.replace(a.output)
    print(a.output)


if __name__ == "__main__":
    main()
