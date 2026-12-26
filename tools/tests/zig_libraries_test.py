"""tools/player-kit/zig-libraries.sh with a stand-in for zig: the four libraries it takes, that the link with
them is the player's (nothing of zig's own), and that it stops when zig links something else. Skipped (77)
without a shell."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[2] / "tools/player-kit/zig-libraries.sh"
NAMES = ["libc++.a", "libc++abi.a", "libunwind.a", "libcompiler_rt.a"]
# Says what it links as zig does with ZIG_VERBOSE_LINK=1; every call's words go to calls.txt.
STAND_IN = r'''#!/bin/sh
here=$(dirname "$0")
echo "$*" >> "$here/calls.txt"
out=; previous=
for word in "$@"; do [ "$previous" = -o ] && out=$word; previous=$word; done
[ -z "${ZIG_VERBOSE_LINK:-}" ] || echo "ld.lld -o $out crt1.o $(cat "$here/links.txt") --as-needed -lm" >&2
printf '#!/bin/sh\nexit %s\n' "$(cat "$here/exit.txt")" > "$out"
chmod 755 "$out"
'''


def shell():
    found = shutil.which("sh")
    git = shutil.which("git")
    if not found and git:
        beside = Path(git).resolve().parent.parent / "usr/bin/sh.exe"
        found = str(beside) if beside.is_file() else None
    return found


class ZigLibrariesTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory(prefix="zig-libraries-")
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.out = self.root / "kit with space/lib"
        (self.root / "zig-c++").write_text(STAND_IN, encoding="utf-8", newline="\n")
        (self.root / "zig-c++").chmod(0o755)
        (self.root / "exit.txt").write_text("0")
        for name in NAMES:
            (self.root / "o" / name).parent.mkdir(exist_ok=True)
            (self.root / "o" / name).write_text("the " + name)
        self.links(NAMES)

    def links(self, names):
        (self.root / "links.txt").write_text(" ".join((self.root / "o" / name).as_posix() for name in names))

    def run_it(self):
        return subprocess.run([shell(), SCRIPT.as_posix(), (self.root / "zig-c++").as_posix(), self.out.as_posix()],
                              capture_output=True, text=True, timeout=60)

    def test_takes_the_four_and_links_with_them(self):
        done = self.run_it()
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual({p.name: p.read_text() for p in self.out.iterdir()}, {name: "the " + name for name in NAMES})
        last = (self.root / "calls.txt").read_text().splitlines()[-1]
        for word in ("-nostdlib++", "-rtlib=none", *NAMES):
            self.assertIn(word, last)

    def test_stops(self):
        self.links(NAMES[:3])
        done = self.run_it()
        self.assertEqual(done.returncode, 1)
        self.assertIn("libcompiler_rt.a isn't in what zig links", done.stderr)
        self.links(NAMES)
        (self.root / "exit.txt").write_text("3")
        done = self.run_it()
        self.assertEqual(done.returncode, 1)
        self.assertIn("doesn't run", done.stderr)


if __name__ == "__main__":
    if not shell():
        sys.exit(77)
    unittest.main()
