"""tools/player-kit/trim-zig.sh on a made-up zig release: what stays for each processor, and that it
stops when the release isn't laid out as it expects. Skipped (77) without a shell."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
KEPT = ["zig", "LICENSE", "lib/std/std.zig", "lib/include/stddef.h", "lib/include/stdatomic.h",
        "lib/libcxx/include/vector", "lib/libcxxabi/include/cxxabi.h", "lib/libunwind/LICENSE.TXT", "lib/libc/glibc/abilists",
        "lib/libc/include/generic-glibc/stdio.h", "lib/libc/include/any-linux-any/linux/errno.h"]
X86 = ["lib/include/immintrin.h", "lib/include/xmmintrin.h", "lib/include/mm_malloc.h", "lib/include/avx512fintrin.h", "lib/include/cpuid.h",
       "lib/libc/include/x86-linux-gnu/bits/a.h", "lib/libc/include/x86-linux-any/asm/a.h"]
ARM = ["lib/include/arm_neon.h", "lib/include/arm_acle.h", "lib/libc/include/aarch64-linux-gnu/bits/a.h", "lib/libc/include/aarch64-linux-any/asm/a.h"]
GONE = ["lib/std/crypto/a.zig", "lib/c.zig", "lib/c/a.zig", "lib/compiler_rt.zig", "lib/compiler_rt/a.zig", "lib/libcxx/src/new.cpp", "lib/libcxxabi/src/cxa_exception.cpp",
        "lib/libunwind/src/libunwind.cpp", "lib/libc/include/any-linux-any/drm/drm.h", "lib/libc/include/any-linux-any/linux/usb/ch9.h",
        "doc/langref.html", "lib/docs/a", "lib/libtsan/a.cpp", "lib/libc/musl/a.c", "lib/libc/mingw/a.c", "lib/libc/include/any-windows-any/windows.h",
        "lib/libc/include/generic-musl/stdio.h", "lib/libc/include/riscv-linux-gnu/a.h", "lib/libc/include/x86_64-linux-musl/a.h",
        "lib/include/altivec.h", "lib/include/riscv_vector.h", "lib/include/ppc_wrappers/emmintrin.h"]


def shell():
    found = shutil.which("sh")
    git = shutil.which("git")
    if not found and git:
        beside = Path(git).resolve().parent.parent / "usr/bin/sh.exe"
        found = str(beside) if beside.is_file() else None
    return found


class TrimZigTest(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory(prefix="trim zig ")  # (a space: players have them)
        self.addCleanup(self.folder.cleanup)
        self.zig = Path(self.folder.name, "zig release")
        for name in KEPT + X86 + ARM + GONE:
            path = self.zig / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("#!/bin/sh\n", encoding="utf-8")
        (self.zig / "zig").chmod(0o755)

    def trim(self, out, processor):
        return subprocess.run([shell(), (ROOT / "tools/player-kit/trim-zig.sh").as_posix(), self.zig.as_posix(), out.as_posix(), processor],
                              capture_output=True, text=True, timeout=120)

    def test_each_processor_keeps_its_own(self):
        for processor, own in (("x86_64", X86), ("aarch64", ARM)):
            with self.subTest(processor):
                out = Path(self.folder.name, processor)
                done = self.trim(out, processor)
                self.assertEqual(done.returncode, 0, done.stderr)
                present = {(Path(at) / f).relative_to(out).as_posix() for at, _, files in os.walk(out) for f in files}
                self.assertEqual(present, set(KEPT + own))
        self.assertTrue((self.zig / GONE[0]).is_file())  # the release itself is left as it was

    def test_a_release_laid_out_otherwise_stops(self):
        (self.zig / "lib/libcxx/include/vector").unlink()
        done = self.trim(Path(self.folder.name, "out"), "x86_64")
        self.assertEqual(done.returncode, 1)
        self.assertIn("missing from the zig release: lib/libcxx/include/vector", done.stderr)
        self.assertEqual(self.trim(Path(self.folder.name, "other"), "mips").returncode, 2)


if __name__ == "__main__":
    if not shell():
        sys.exit(77)
    unittest.main()
