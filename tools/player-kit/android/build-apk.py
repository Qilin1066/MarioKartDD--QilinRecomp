#!/usr/bin/env python3
"""Build a personal APK from an Android kit, desktop kit, and player's disc."""
import argparse
import contextlib
import json
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


def run(args, **kwargs):
    print("Running:", args[0], flush=True)
    subprocess.run([str(a) for a in args], check=True, **kwargs)


def file_path(path):
    value = str(Path(path).absolute())
    if os.name == "nt" and not value.startswith("\\\\?\\"):
        value = "\\\\?\\UNC\\" + value[2:] if value.startswith("\\\\") else "\\\\?\\" + value
    return Path(value)


def desktop_executables(tools):
    suffix = ".exe" if os.name == "nt" else ""
    return [tools / (name + suffix) for name in ("qilin", "qilin-disc", "qilin-dsp")]


def android_version_code(version):
    match = re.fullmatch(r"([0-9]+)\.([0-9]+)\.([0-9]+)(?:-[0-9]+-g[0-9a-fA-F]+)?", version)
    if not match:
        return 1
    major, minor, patch = map(int, match.groups())
    code = major * 1_000_000 + minor * 1_000 + patch
    if minor >= 1_000 or patch >= 1_000 or code > 2_100_000_000:
        raise ValueError(f"Kit version {version} does not fit Android's release version code.")
    return max(1, code)


def update_file_digest(digest, path):
    with file_path(path).open("rb") as source:
        for chunk in iter(lambda: source.read(1 << 20), b""):
            digest.update(chunk)


DISC_TYPES = (".iso", ".gcm", ".ciso", ".gcz", ".rvz", ".wia", ".tgc", ".zip", ".7z", ".gz", ".xz", ".zst", ".bz2", ".001", ".part1", ".z01")


def fingerprint(kit, disc, tools):
    kit = file_path(kit)
    h = hashlib.sha256()
    for name in ("app", "gradle", "lib", "include", "plans"):
        for path in sorted((kit / name).rglob("*")):
            if path.is_file():
                h.update(path.relative_to(kit).as_posix().encode("utf-8"))
                update_file_digest(h, path)
    for name in ("VERSION", "plan.tsv", "build.gradle", "settings.gradle", "gradle.properties"):
        update_file_digest(h, kit / name)
    tool_hashes = {}
    for executable in desktop_executables(tools):
        tool_hash = hashlib.sha256()
        update_file_digest(tool_hash, executable)
        tool_hashes[executable.name] = tool_hash.hexdigest()
    stat = disc.stat()
    return dict(schema=2, kit=h.hexdigest(), disc=str(disc), size=stat.st_size,
                modified=stat.st_mtime_ns, tools=str(tools), tool_hashes=tool_hashes)


def unpacked_images(tools):
    """The disc images the kit's readers have unpacked from archives into their cache (qilin-disc unpacked)."""
    tool = tools / ("qilin-disc.exe" if os.name == "nt" else "qilin-disc")
    try:
        listed = subprocess.run([str(tool), "unpacked"], capture_output=True, text=True, encoding="utf-8", errors="replace",
                                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    except OSError:  # (an incomplete kit: said where the disc is checked)
        return set()
    return {m[1] for line in listed.stdout.splitlines() if (m := re.fullmatch(r"(.+\.image) \(\d+ MB\)", line))}


@contextlib.contextmanager
def without_leftovers(tools):
    """What is unpacked meanwhile goes again: only the build reads it, and it is 1.4 GB. One that was there stays."""
    before = unpacked_images(tools)
    try:
        yield
    finally:
        for image in unpacked_images(tools) - before:
            with contextlib.suppress(OSError):  # (in use: by the desktop game, say)
                os.unlink(image)


def generated_hash(folder):
    h = hashlib.sha256()
    folder = file_path(folder)
    for path in sorted(folder.rglob("*")):
        if path.is_file():
            h.update(path.relative_to(folder).as_posix().encode("utf-8"))
            update_file_digest(h, path)
    return h.hexdigest()


def remove_generated(folder, work):
    # Only this builder's generated directory, never a junction out of it.
    if (folder.name != "generated" or folder.parent.resolve() != work.resolve() or
            folder.is_symlink() or (hasattr(folder, "is_junction") and folder.is_junction()) or
            not folder.resolve().is_relative_to(work.resolve())):
        raise RuntimeError("Refusing to remove a generated folder outside this build.")
    shutil.rmtree(folder)


def select_build_sdk(env, ndk):
    from android_setup import sdk_missing

    candidates = [Path(value).resolve() for variable in ("ANDROID_HOME", "ANDROID_SDK_ROOT")
                  if (value := env.get(variable)) and Path(value).is_dir()]
    if not candidates:
        return None
    return next((sdk for sdk in candidates if not sdk_missing(sdk, ndk=ndk, require_adb=False)), candidates[0])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("disc", type=Path, help="your USA GM4E01 revision 0 image, .iso, .gcm, .ciso, .gcz, .rvz, .wia or .tgc, also in an archive or in parts (the European GM4P01 revision 0 is experimental)")
    p.add_argument("--tools", required=True, type=Path, help="kit/ from the matching desktop download")
    p.add_argument("--work", required=True, type=Path, help="a new, writable folder for the Android project")
    p.add_argument("--jobs", type=int, default=2, help="parallel compiles (about 2.4 GB RAM each; default 2)")
    p.add_argument("--resume", action="store_true", help="resume only a build created by this version of the script")
    p.add_argument("--ndk", type=Path, help="optional standalone NDK r29 folder (otherwise SDK Manager's NDK)")
    a = p.parse_args()
    kit = Path(__file__).resolve().parent
    tools, disc, work = a.tools.resolve(), a.disc.resolve(), a.work.resolve()
    # The kit's qilin-disc, and the game on the phone, read each of these (by their contents).
    if not disc.is_file() or disc.suffix.lower() not in DISC_TYPES:
        p.error("choose your disc image (.iso, .gcm, .ciso, .gcz, .rvz, .wia or .tgc, also in an archive or in parts)")
    if a.jobs < 1:
        p.error("--jobs must be at least 1")
    if work.is_relative_to(kit):
        p.error("choose a build folder outside the downloaded kit")
    executables = desktop_executables(tools)
    if any(not x.is_file() for x in executables):
        p.error("--tools must contain qilin, qilin-disc and qilin-dsp from the desktop kit")
    if not (tools / "VERSION").is_file() or not (kit / "VERSION").is_file():
        p.error("use the complete Android and desktop kits, including their VERSION files")
    version = (kit / "VERSION").read_text(encoding="utf-8").strip()
    if not version or (tools / "VERSION").read_text(encoding="utf-8").strip() != version:
        p.error("the desktop and Android kits must have the same version")
    version_code = android_version_code(version)
    with without_leftovers(tools):
        create(p, a, kit, tools, disc, work, executables, version, version_code)


def create(p, a, kit, tools, disc, work, executables, version, version_code):
    from android_setup import NDK, valid_ndk

    # Validate the supported build before lifting or compiling anything.
    identified = subprocess.run([str(executables[0]), "identify", str(disc), "--json", "--build", "Mario Kart: Double Dash!! (USA)"],
                                capture_output=True, text=True, encoding="utf-8")
    try:
        result = json.loads(identified.stdout)
    except ValueError:
        result = None
    if not isinstance(result, dict):  # (no answer at all: a crash, say, rather than a traceback here)
        p.error("The disc-checking tool could not read the image. " + identified.stderr.strip()[-500:])
    if identified.returncode != 0 or not result.get("ok"):
        p.error(result.get("message", "this is not the supported disc"))
    env = os.environ.copy()
    env["CMAKE_BUILD_PARALLEL_LEVEL"] = str(a.jobs)
    java_home = env.get("JAVA_HOME")
    ndk = a.ndk.resolve() if a.ndk is not None else None
    if ndk is not None and not valid_ndk(ndk):
        p.error(f"--ndk must point to Android NDK {NDK} for this computer: {ndk}")
    sdk = select_build_sdk(env, ndk)
    if not java_home or not sdk:
        raise RuntimeError("Open Set up Double Dash for Android.exe to prepare this PC, or follow the manual setup in README.txt.")
    env.update(ANDROID_HOME=str(sdk), ANDROID_SDK_ROOT=str(sdk))
    jdk = Path(java_home).resolve() / "bin"
    suffix = ".exe" if os.name == "nt" else ""
    java = jdk / ("java" + suffix)
    if not java.is_file() or not (jdk / ("javac" + suffix)).is_file():
        raise RuntimeError("The JDK was not found. Click Install dependencies in the desktop builder.")
    identity = fingerprint(kit, disc, tools)
    marker = work / ".qilin-android-build.json"
    if work.exists() and any(work.iterdir()):
        if not a.resume or not marker.is_file():
            p.error("choose a new build folder, or use --resume with a folder created by this builder")
        if json.loads(marker.read_text(encoding="utf-8")) != identity:
            p.error("this build folder belongs to a different disc, kit or set of desktop tools; choose a new folder")
    else:
        work.mkdir(parents=True, exist_ok=True)
        marker.write_text(json.dumps(identity, sort_keys=True), encoding="utf-8")
    # Retry repairs a cancelled copy, without overwriting another kit's build.
    for name in ("app", "gradle", "lib", "include", "plan.tsv", "plans", "VERSION", "build.gradle",
                 "settings.gradle", "gradle.properties"):
        src, dst = kit / name, work / name
        if not dst.resolve().is_relative_to(work):
            raise RuntimeError("A project folder points outside this build. Choose a new build folder.")
        shutil.copytree(file_path(src), file_path(dst), dirs_exist_ok=True) if src.is_dir() else shutil.copy2(src, dst)
    generated = work / "generated"
    complete = work / ".qilin-generated.json"
    valid = (generated.is_dir() and complete.is_file() and
             complete.read_text(encoding="utf-8") == generated_hash(generated))
    if not valid:
        print("Reading and recompiling your disc (no upload)...", flush=True)
        dol = work / "main.dol"
        run([executables[1], "dol", disc, dol])
        with tempfile.TemporaryDirectory(prefix=".qilin-generated-", dir=work) as temporary:
            stage = Path(temporary)
            # The plan of main.dol's own build (GM4E01's, or the European GM4P01's): plans/<ID>/plan.tsv.
            run([executables[0], "lift", dol, "-o", stage, "--plans", work / "plans", "--files", "64"])
            run([executables[2], "lift", dol, "-o", stage / "dsp_ucode.cpp"])
            if not (stage / "dsp_ucode.cpp").is_file() or not list(stage.glob("*.hpp")):
                raise RuntimeError("The game could not be prepared. Click Create Android app to retry.")
            digest = generated_hash(stage)
            if generated.exists():
                remove_generated(generated, work)
            # TemporaryDirectory removes its old, now absent name on exit.
            stage.rename(generated)
            complete.write_text(digest, encoding="utf-8")
    else:
        print("Reusing the completed recompilation; resuming the Android build...", flush=True)
    # Java directly also works with the portable Python distribution and paths
    # containing spaces, ampersands or non-ASCII characters: no shell/.bat.
    command = [java, "-Dfile.encoding=UTF-8", "-Dorg.gradle.appname=gradlew", "-classpath",
               work / "gradle/wrapper/gradle-wrapper.jar", "org.gradle.wrapper.GradleWrapperMain",
               "--no-daemon", "--max-workers", str(a.jobs), "-PqilinJobs=" + str(a.jobs),
               "-PqilinVersion=" + version, "-PqilinVersionCode=" + str(version_code)]
    if ndk is not None:
        command.append("-PqilinNdk=" + str(ndk))
    apk = work / "app/build/outputs/apk/release/app-release.apk"
    if not apk.parent.resolve().is_relative_to(work):
        raise RuntimeError("The APK output directory points outside this build. Choose a new build folder.")
    native_apk = file_path(apk)
    # Keep the previously published APK. Removing Gradle's intermediate output
    # ensures a successful return actually produced an APK for this build.
    native_apk.unlink(missing_ok=True)
    run(command + ["assembleRelease"], cwd=work, env=env)
    if native_apk.is_symlink() or not apk.parent.resolve().is_relative_to(work):
        raise RuntimeError("Gradle's APK output must be a regular file inside this build.")
    if not native_apk.is_file() or native_apk.stat().st_size == 0:
        raise RuntimeError("Gradle returned successfully but did not produce a nonempty APK")
    destination = work / "DoubleDash-Android.apk"
    with tempfile.TemporaryDirectory(prefix=".qilin-apk-", dir=file_path(work)) as stage:
        temporary = Path(stage) / destination.name
        shutil.copy2(native_apk, temporary)
        temporary.replace(file_path(destination))
    print(f"\nYour Android app: {destination}\nCopy this file to your phone and tap it to install.\nOpen Double Dash, choose the same game image, then tap Play.")
    print("Keep the APK and generated sources private: they contain code from your disc.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError, RuntimeError) as e:
        sys.exit(str(e))
