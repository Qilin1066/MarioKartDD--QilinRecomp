#!/usr/bin/env python3
"""One Windows download: Android runtime, native desktop tools and build UI."""
import argparse
from pathlib import Path
import re
import shutil
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent / "android"))
from android_setup import extract_zip, file_path


def check_windows_executable(path, *, x64_only=False):
    if not path.is_file():
        raise RuntimeError(f"Missing Windows executable: {path}.")
    with path.open("rb") as source:
        dos_header = source.read(64)
        if len(dos_header) == 64 and dos_header.startswith(b"MZ"):
            pe_offset = int.from_bytes(dos_header[60:64], "little")
            if pe_offset >= len(dos_header):
                source.seek(pe_offset)
                pe_header = source.read(26)
                if len(pe_header) == 26 and pe_header.startswith(b"PE\0\0"):
                    machine = int.from_bytes(pe_header[4:6], "little")
                    flags = int.from_bytes(pe_header[22:24], "little")
                    magic = int.from_bytes(pe_header[24:26], "little")
                    x64 = machine == 0x8664 and magic == 0x020B
                    x86 = machine == 0x014C and magic == 0x010B
                    # Executable image, without the DLL characteristic.
                    if flags & 0x0002 and not flags & 0x2000 and (x64 or (x86 and not x64_only)):
                        return
    target = "64-bit Windows" if x64_only else "Windows x86 or x64"
    raise RuntimeError(f"Expected a {target} executable: {path}.")


def kit_version(folder):
    marker = folder / "VERSION"
    if not marker.is_file():
        raise RuntimeError(f"Missing VERSION in {folder}.")
    version = marker.read_text(encoding="utf-8-sig").strip()
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9]+-g[0-9a-f]+)?", version):
        raise RuntimeError(f"Expected one valid VERSION line in {folder}.")
    return version


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kit", type=Path)
    parser.add_argument("--tools", type=Path, required=True, help="desktop executables and their matching VERSION file")
    parser.add_argument("--builder", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    inputs = (args.kit, args.builder, *(args.tools / leaf for leaf in ("VERSION", "qilin.exe", "qilin-disc.exe", "qilin-dsp.exe")))
    if any(args.output.resolve() == item.resolve() or (args.output.exists() and item.exists() and args.output.samefile(item)) for item in inputs):
        parser.error("The combined package output must be separate from all source artifacts")
    with tempfile.TemporaryDirectory(dir=file_path(tempfile.gettempdir())) as temporary:
        root = file_path(temporary)
        extract_zip(args.kit, root)
        folders = list(root.iterdir())
        if len(folders) != 1 or not folders[0].is_dir():
            raise RuntimeError("Expected one Android kit folder.")
        kit = folders[0]
        version = kit_version(kit)
        for name in ("android_setup.py", "build-apk.py", "dependencies.json",
                     "build.gradle", "settings.gradle", "gradle.properties", "app/build.gradle",
                     "app/src/main/AndroidManifest.xml", "app/src/main/cpp/CMakeLists.txt",
                     "gradle/wrapper/gradle-wrapper.jar", "gradle/wrapper/gradle-wrapper.properties",
                     "lib/libmkdd_android_kit.a", "include/qilin/rt/lifted.hpp", "include/dsp_core.hpp",
                     "plan.tsv", "plans/GM4E01/plan.tsv"):
            path = kit / name
            if not path.is_file() or path.stat().st_size == 0:
                raise RuntimeError(f"Android runtime kit is missing {name}.")
        tools = file_path(args.tools)
        if kit_version(tools) != version:
            raise RuntimeError("The desktop tools and Android runtime kit have different versions.")
        native_tools = [tools / name for name in ("qilin.exe", "qilin-disc.exe", "qilin-dsp.exe")]
        for tool in native_tools:
            check_windows_executable(tool, x64_only=True)
        builder = file_path(args.builder)
        check_windows_executable(builder)
        desktop = kit / "desktop-tools"
        desktop.mkdir()
        for tool in native_tools:
            shutil.copy2(tool, desktop / tool.name)
        (desktop / "VERSION").write_text(version + "\n", encoding="utf-8")
        shutil.copy2(builder, kit / "Set up Double Dash for Android.exe")
        source = Path(__file__).resolve().parent / "android-builder"
        builder_source = kit / "builder-source"
        builder_source.mkdir()
        for name in ("AndroidBuilder.cs", "build.ps1"):
            shutil.copy2(source / name, builder_source / name)
        shutil.copy2(source.parent / "launcher/launcher.ico", builder_source / "launcher.ico")
        name = "Double Dash Android setup"
        destination = file_path(args.output)
        destination.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".qilin-package-", dir=destination.parent) as archive_dir:
            archive = Path(archive_dir) / "package.zip"
            with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as output:
                for path in sorted(kit.rglob("*")):
                    if path.is_file():
                        output.write(path, Path(name) / path.relative_to(kit))
            archive.replace(destination)
    print(args.output)


if __name__ == "__main__":
    main()
