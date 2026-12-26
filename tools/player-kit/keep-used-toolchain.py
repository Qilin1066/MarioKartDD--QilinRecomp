#!/usr/bin/env python3
"""Leave in the Windows download's compiler only the Windows headers and libraries the game's build uses.

    keep-used-toolchain.py <kit folder> <llvm-mingw for this computer, unpacked>

llvm-mingw brings the whole Windows SDK: some 1,600 header files (65 MB, counted in zig's copy of them) and an import library for every
system DLL. What a player's computer compiles, the code lifted from the disc, reads 39 of the headers (51 with
every header of the C++ library, which are what is kept); the rest was downloaded, unpacked file by file past the virus scanner, and looked at by the launcher
before every build. The compiler itself says what is read (-M) and linked (-###): the cross compiler of
the same release, with the kit's own flags, for the oldest and the newest processors. The C++
library's headers stay, but for its second copy of itself for C++03 (a thousand files, 10 MB).
"""
import argparse
from pathlib import Path, PurePosixPath
import re
import shlex
import subprocess
import sys
import tempfile

TARGET = "x86_64-w64-mingw32"
PROCESSORS = ("x86-64", "x86-64-v2", "x86-64-v3", "x86-64-v4")


def flags(text, name, kit):
    """The words of a build-flags.txt line, as the launcher reads them ($kit filled in)."""
    for line in text.splitlines():
        key, separator, value = line.partition("=")
        if separator and key.strip() == name:
            return [word.replace("$kit", kit) for word in value.split()]
    return []


def read_headers(rule):
    """The files a -M rule names."""
    words = shlex.split(rule.replace("\\\n", " ").replace("\\\r\n", " "))
    return [PurePosixPath(word) for word in words if not word.endswith(":")]


def windows_header(path):
    """A header's path in the toolchain's include folder; None for the C++ library's, the compiler's and ours."""
    parts = PurePosixPath(re.sub(r"/[^/]+/\.\.(?=/)", "", path.as_posix())).parts
    if "include" not in parts or "clang" in parts or "qilin" in parts:
        return None
    at = len(parts) - 1 - parts[::-1].index("include")
    inside = parts[at + 1:]
    return None if not inside or inside[0] == "c++" else "/".join(inside)


def standard_headers(library):
    """The C++ library's own headers, <algorithm> to <version>: whichever of them lifted code comes to include."""
    return sorted(p.name for p in library.iterdir() if p.is_file() and re.fullmatch(r"[a-z_]+", p.name) and not p.name.startswith("__"))


def library_files(name):
    """What -l<name> may mean: -l:libunwind.a is a file's own name."""
    return (name[1:],) if name.startswith(":") else (f"lib{name}.a", f"lib{name}.dll.a")


def linked(text):
    """(library names given with -l, names of object files) of the linker's line in -### output."""
    lines = [line for line in text.splitlines() if re.search(r'ld(\.lld)?(\.exe)?"', line)]
    if not lines:
        raise ValueError("the compiler names no linker line")
    words = shlex.split(lines[-1])
    return {w[2:] for w in words if w.startswith("-l")}, {PurePosixPath(w).name for w in words if w.endswith(".o")}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("kit", type=Path)
    parser.add_argument("cross", type=Path)
    a = parser.parse_args()
    kit, toolchain = a.kit.resolve(), a.kit.resolve() / "toolchain"
    compiler = str(a.cross / "bin" / f"{TARGET}-clang++")
    text = (kit / "build-flags.txt").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as folder:
        source, empty = Path(folder, "all.cpp"), Path(folder, "all.o")
        ours = sorted(p.relative_to(kit / "include").as_posix() for p in (kit / "include").rglob("*.hpp"))
        ours += sorted(p.name for p in (kit / "sound").glob("*.hpp"))
        if not ours:
            sys.exit("keep-used-toolchain: the kit has no headers")
        standard = standard_headers(toolchain / "include/c++/v1")
        source.write_text("".join(f'#include "{name}"\n' for name in ours) + "".join(f"#include <{name}>\n" for name in standard), encoding="utf-8")
        headers, for_cxx03 = set(), False
        for processor in PROCESSORS:
            rule = subprocess.run([compiler, *flags(text, "cxxflags", str(kit)), f"-march={processor}", "-M", str(source)],
                                  check=True, stdout=subprocess.PIPE, text=True).stdout
            read = read_headers(rule)
            for_cxx03 |= any("__cxx03" in path.parts for path in read)
            headers |= {name for path in read if (name := windows_header(path))}
        empty.write_bytes(b"")
        line = subprocess.run([compiler, "-###", *flags(text, "ldflags", str(kit)), str(empty), *flags(text, "libs", str(kit)), "-o", "game.exe"],
                              check=True, stderr=subprocess.PIPE, text=True).stderr
        libraries, objects = linked(line)
    include, lib = toolchain / "include", toolchain / TARGET / "lib"
    keep = {include / name for name in headers}
    missing = [p for p in keep if not p.is_file()]
    if missing or not {"stdio.h", "stdint.h", "math.h", "_mingw.h"} <= headers:
        sys.exit(f"keep-used-toolchain: the two compilers' headers differ: {', '.join(map(str, missing)) or sorted(headers)}")
    absent = [name for name in libraries if not any((lib / file).is_file() for file in library_files(name))]
    if absent or not objects:
        sys.exit(f"keep-used-toolchain: not in the bundled compiler: {', '.join(absent) or 'its start-up object'}")
    keep |= {lib / file for name in libraries for file in library_files(name)}
    left_out, size = 0, 0
    unread = [p for p in include.rglob("*") if p.is_file() and
              ("c++" not in p.relative_to(include).parts or (not for_cxx03 and "__cxx03" in p.relative_to(include).parts))]
    for path in unread + \
                [p for p in lib.iterdir() if p.is_file() and p.suffix != ".o"]:
        if path not in keep:
            left_out, size = left_out + 1, size + path.stat().st_size
            path.unlink()
    for folder in sorted((p for p in include.rglob("*") if p.is_dir()), reverse=True):
        if not any(folder.iterdir()):
            folder.rmdir()
    print(f"keep-used-toolchain: {len(headers)} Windows headers and {len(libraries)} libraries kept; {left_out} files, {size >> 20} MB left out")


if __name__ == "__main__":
    main()
