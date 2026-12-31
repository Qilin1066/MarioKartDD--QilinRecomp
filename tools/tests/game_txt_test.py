"""kit/game.txt as games.sh writes it: what the launcher tidies away (old_files)
never names a file the launcher itself keeps.

work/built-with.txt is the launcher's record of the build (launcher/build.cpp):
listed in old_files, the tidy at every start deleted it, and the game was
rebuilt at every start (Windows and Linux downloads; the same bug was fixed in
Barbie Horse Adventures QilinRecomp).
"""
import json
import os
import pathlib
import re
import subprocess
import tempfile
import unittest

from shell_syntax_test import find_shell

ROOT = pathlib.Path(__file__).resolve().parents[2]
GAMES_SH = ROOT / "tools" / "player-kit" / "games.sh"
LAUNCHER = ROOT / "tools" / "player-kit" / "launcher"


def static_old_files():
    """Keep checking literal cleanup entries when no shell is available."""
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


def write_game_txt(shell, platform, exe, compiler, compiler_args=""):
    env = dict(os.environ, GAME_TXT_CRLF="1" if platform == "Windows" else "0")
    env["PATH"] = str(pathlib.Path(shell).parent) + os.pathsep + env.get("PATH", "")
    with tempfile.TemporaryDirectory(prefix="game kit settings ") as temporary:
        output = pathlib.Path(temporary) / "game.txt"
        subprocess.run([shell, "-eu", "-c", '. "$1"; shift; write_game_txt "$@"', "game-txt",
                        GAMES_SH.as_posix(), output.as_posix(), exe, compiler, compiler_args],
                       cwd=ROOT, env=env, check=True, capture_output=True, timeout=60)
        return output.read_bytes()


def settings(text):
    pairs = (line.partition("=") for line in text.decode("utf-8").splitlines()
             if not line.lstrip().startswith("#"))
    return {key.strip(): value.strip() for key, equals, value in pairs if key.strip() and equals}


def portable_path(name):
    return pathlib.PurePosixPath(name.strip().replace("\\", "/")).as_posix().casefold()


def front_end_extensions():
    """What recomplauncher.json lets a player choose as the game's file. (sys/main.dol, the
    launcher takes as the folder it is in, input_inside: no extension of its own.)"""
    manifest = json.loads((ROOT / "recomplauncher.json").read_text(encoding="utf-8"))
    found = []

    def look(node):
        if isinstance(node, dict):
            if node.get("role") == "game":
                found.extend(e for f in node["formats"] for e in f.get("extensions", []))
            for value in node.values():
                look(value)
        elif isinstance(node, list):
            for value in node:
                look(value)

    look(manifest)
    return set(found) - {"dol"}


class GameTxt(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shell = find_shell("sh") or find_shell("bash")

    def test_old_files_spare_the_launchers_own(self):
        if self.shell:
            content = write_game_txt(self.shell, "Windows", "Double Dash.exe", "fixture-compiler.exe")
            files = settings(content)["old_files"].split(";")
        else:
            files = static_old_files()
        files = {portable_path(name) for name in files if name.strip()}
        self.assertIn("kit/play.ps1", files)
        # Every file the launcher reads or writes under work/ by name.
        kept = set()
        for src in LAUNCHER.glob("*.cpp"):
            if src.name.endswith("_test.cpp") or src.name.startswith("test_"):
                continue
            for m in re.finditer(r'work\s*/\s*"([^"]+)"', src.read_text(encoding="utf-8", errors="replace")):
                kept.add(portable_path("work/" + m.group(1)))
        self.assertIn("work/built-with.txt", kept)
        self.assertEqual(sorted(files & kept), [], "old_files names files the launcher keeps")

    def test_archives_the_readme_promises(self):
        # The launcher refuses a file whose ending game.txt doesn't list: up to v0.10.1 it sent
        # players with a .zip or .7z away, which the disc reader takes.
        text = GAMES_SH.read_text(encoding="utf-8")
        listed = set(re.search(r"input_extensions=([a-z0-9;]+)", text).group(1).split(";"))
        self.assertEqual(listed, front_end_extensions())
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        line = next(l for l in readme.splitlines() if l.startswith("- **File types:**"))
        promised = set(re.findall(r"`\.([a-z0-9]+)`", line))
        self.assertLessEqual({"7z", "z01"}, promised)
        self.assertEqual(promised - listed, set())
        pinned = re.search(r"input_extensions=[a-z0-9;]+", text).group(0) + "'"
        for check in (ROOT / "tools/player-kit/smoke-linux.sh", ROOT / ".github/workflows/player-kit.yml"):
            self.assertIn(pinned, check.read_text(encoding="utf-8"), f"{check.name} checks for another list")
        # The choosers of the build from source and of the Android builder, and what that one's scripts take.
        for name, kinds in (("tools/build-mkdd.ps1", r"\)\|((?:\*\.[a-z0-9]+;)+)main\.dol\|All files"),
                            ("tools/player-kit/android-builder/AndroidBuilder.cs", r"image\|((?:\*\.[a-z0-9]+;?)+)\|All files"),
                            ("tools/player-kit/android-builder/AndroidBuilder.cs", r"DiscTypes = \{(.*?)\}"),
                            ("tools/player-kit/android/build-apk.py", r"DISC_TYPES = \((.*?)\)"),
                            ("tools/player-kit/android/android_setup.py", r"DISC_TYPES = \((.*?)\)")):
            found = re.findall(kinds, (ROOT / name).read_text(encoding="utf-8"))
            self.assertEqual(len(found), 1, (name, found))
            self.assertEqual(promised ^ set(re.findall(r"\.([a-z0-9]+)", found[0])), set(), name)

    def test_emitted_platform_settings(self):
        if not self.shell:
            self.skipTest("no shell is available to run games.sh")
        fixtures = (
            ("Windows", "Double Dash.exe", "toolchain/bin/x86_64-w64-mingw32-clang++.exe", ""),
            ("macOS", "Double Dash", "/usr/bin/clang++", ""),
            ("Linux", "Double Dash", "toolchain/zig/zig", "c++"),
        )
        for platform, exe, compiler, compiler_args in fixtures:
            with self.subTest(platform=platform):
                emitted = write_game_txt(self.shell, platform, exe, compiler, compiler_args)
                line_endings = b"\r\n" if platform == "Windows" else b"\n"
                self.assertTrue(emitted.endswith(line_endings))
                self.assertNotIn(b"\r", emitted.replace(line_endings, b""))
                self.assertNotIn(b"\n", emitted.replace(line_endings, b""))
                values = settings(emitted)
                self.assertEqual(values["exe"], exe)
                self.assertEqual(set(values["input_extensions"].split(";")), front_end_extensions())
                self.assertEqual(values["compiler"], compiler)
                self.assertEqual(values.get("compiler_args"), compiler_args or None)
                self.assertEqual(values["release_asset_prefix"], values["package"] + "-")


if __name__ == "__main__":
    unittest.main()
