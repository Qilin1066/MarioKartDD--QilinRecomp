"""tools/player-kit/keep-used-toolchain.py (and check-kit-includes.py beside it): how it reads the compiler's answers, and what it leaves, with a
stand-in for the compiler (a script: the whole run is skipped where a script can't be one, as on Windows)."""
import importlib.util
import os
from pathlib import Path, PurePosixPath
import subprocess
import sys
import tempfile
import unittest

TOOL = Path(__file__).resolve().parents[2] / "tools/player-kit/keep-used-toolchain.py"


def load(path):
    spec = importlib.util.spec_from_file_location(path.stem.replace("-", "_"), path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


tool = load(TOOL)

LINK = '''clang version 22.1.0
Target: x86_64-w64-windows-gnu
 "/x y/bin/ld.lld" "-m" "i386pep" "-Bstatic" "-o" "game.exe" "/x y/lib/crt2.o" "/x y/lib/crtbegin.o" "all.o" "-lkernel32" "-lc++" "/k/libmkdd_kit.a" "-lmingw32" "-l:libunwind.a" "/x y/lib/crtend.o"
'''


class KeepUsedToolchainTest(unittest.TestCase):
    def test_reads_the_compiler(self):
        self.assertEqual(tool.flags("a = 1\ncxxflags = -O2 -I$kit/include\n", "cxxflags", "/my kit"), ["-O2", "-I/my kit/include"])
        self.assertEqual(tool.read_headers("all.o: all.cpp /a\\ b/include/stdio.h \\\n  /c.h\n"),
                         [PurePosixPath("all.cpp"), PurePosixPath("/a b/include/stdio.h"), PurePosixPath("/c.h")])
        for path, name in (("/t/include/sec_api/stdio_s.h", "sec_api/stdio_s.h"), ("/t/x86_64-w64-mingw32/include/math.h", "math.h"),
                           ("/t/bin/../include/c++/v1/vector", None), ("/t/bin/../include/time.h", "time.h"),
                           ("/t/lib/clang/22/include/stddef.h", None), ("/kit/include/qilin/rt/cpu.hpp", None), ("/tmp/all.cpp", None)):
            self.assertEqual(tool.windows_header(PurePosixPath(path)), name, path)
        self.assertEqual(tool.linked(LINK), ({"kernel32", "c++", "mingw32", ":libunwind.a"}, {"crt2.o", "crtbegin.o", "crtend.o", "all.o"}))
        with self.assertRaises(ValueError):
            tool.linked("nothing")
        self.assertEqual(tool.library_files(":libunwind.a"), ("libunwind.a",))
        self.assertEqual(tool.library_files("c++"), ("libc++.a", "libc++.dll.a"))
        with tempfile.TemporaryDirectory() as folder:
            for name in ("vector", "version", "__config", "stdio.h", "module.modulemap"):
                Path(folder, name).write_text("")
            Path(folder, "__algorithm").mkdir()
            self.assertEqual(tool.standard_headers(Path(folder)), ["vector", "version"])

    def test_finds_a_header_the_kit_lacks(self):
        check = load(TOOL.with_name("check-kit-includes.py"))
        include = TOOL.parents[2] / "runtime/include"
        def missing(folder):
            return set(check.look(lambda name: folder / name if (folder / name).is_file() else None)[1])
        self.assertEqual(missing(include), {"dsp_core.hpp"})  # (kit/sound's)
        with tempfile.TemporaryDirectory() as folder:
            for header in (include / "qilin/rt").glob("*.hpp"):
                if header.name != "native_szs.hpp":  # (named in a table, not in an #include)
                    Path(folder, "qilin/rt").mkdir(parents=True, exist_ok=True)
                    Path(folder, "qilin/rt", header.name).write_bytes(header.read_bytes())
            self.assertIn("qilin/rt/native_szs.hpp", missing(Path(folder)))

    @unittest.skipIf(os.name == "nt", "a script can't stand in for the compiler")
    def test_leaves_what_is_used(self):
        with tempfile.TemporaryDirectory(prefix="keep used ") as folder:
            root = Path(folder)
            kit, cross = root / "kit", root / "cross"
            include, lib = kit / "toolchain/include", kit / "toolchain/x86_64-w64-mingw32/lib"
            used = ["stdio.h", "stdint.h", "math.h", "_mingw.h", "sec_api/stdio_s.h"]
            for name in used + ["d3d12.h", "ddk/wdm.h", "c++/v1/vector", "c++/v1/__cxx03/vector"]:
                (include / name).parent.mkdir(parents=True, exist_ok=True)
                (include / name).write_text("x")
            lib.mkdir(parents=True)
            for name in ("libkernel32.a", "libc++.a", "libmingw32.a", "libunwind.a", "libd3d12.a", "crt2.o", "crtbegin.o", "crtend.o"):
                (lib / name).write_text("x")
            for name in ("include/qilin/rt/cpu.hpp", "sound/dsp_core.hpp"):
                (kit / name).parent.mkdir(parents=True, exist_ok=True)
                (kit / name).write_text("")
            (kit / "build-flags.txt").write_text("cxxflags = -O2 -I$kit/include\nldflags = -static\nlibs = -lkernel32\n")
            compiler = cross / "bin/x86_64-w64-mingw32-clang++"
            compiler.parent.mkdir(parents=True)
            rule = "all.o: all.cpp " + " ".join(f"/t/include/{name}" for name in used)
            compiler.write_text(f"#!/bin/sh\ncase \"$*\" in\n*-###*) cat >&2 <<'EOF'\n{LINK}EOF\n;;\n*) echo '{rule}' ;;\nesac\n")
            compiler.chmod(0o755)

            def run():
                return subprocess.run([sys.executable, str(TOOL), str(kit), str(cross)], capture_output=True, text=True, timeout=60)
            done = run()
            self.assertEqual(done.returncode, 0, done.stderr)
            self.assertEqual({p.relative_to(include).as_posix() for p in include.rglob("*") if p.is_file()}, {*used, "c++/v1/vector"})
            self.assertFalse((include / "ddk").exists())
            self.assertEqual({p.name for p in lib.iterdir()}, {"libkernel32.a", "libc++.a", "libmingw32.a", "libunwind.a", "crt2.o", "crtbegin.o", "crtend.o"})
            (lib / "libmingw32.a").unlink()
            self.assertIn("not in the bundled compiler: mingw32", run().stderr)


if __name__ == "__main__":
    unittest.main()
