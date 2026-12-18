"""kit/game.txt as games.sh writes it: what the launcher tidies away (old_files)
never names a file the launcher itself keeps.

work/built-with.txt is the launcher's record of the build (launcher/build.cpp):
listed in old_files, the tidy at every start deleted it, and the game was
rebuilt at every start (Windows and Linux downloads; the same bug was fixed in
Barbie Horse Adventures QilinRecomp).
"""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
GAMES_SH = ROOT / "tools" / "player-kit" / "games.sh"
LAUNCHER = ROOT / "tools" / "player-kit" / "launcher"


def old_files():
    """The ';'-separated old_files entries games.sh prints (its printf lines joined)."""
    text = GAMES_SH.read_text(encoding="utf-8")
    start = text.index("printf 'old_files=")
    value = ""
    for line in text[start:].splitlines():
        m = re.search(r"printf '([^']*)'", line)
        if not m:
            break
        value += m.group(1)
        if value.endswith("\\n"):
            break
    value = value.removeprefix("old_files=").removesuffix("\\n")
    return [v for v in value.split(";") if v]


class GameTxt(unittest.TestCase):
    def test_old_files_spare_the_launchers_own(self):
        files = old_files()
        self.assertIn("kit/play.ps1", files)  # (the parse found the list)
        # Every file the launcher reads or writes under work/ by name.
        kept = set()
        for src in LAUNCHER.glob("*.cpp"):
            if src.name.endswith("_test.cpp") or src.name.startswith("test_"):
                continue
            for m in re.finditer(r'work\s*/\s*"([^"]+)"', src.read_text(encoding="utf-8", errors="replace")):
                kept.add("work/" + m.group(1))
        self.assertIn("work/built-with.txt", kept)
        self.assertEqual(sorted(set(files) & kept), [], "old_files names files the launcher keeps")


if __name__ == "__main__":
    unittest.main()
