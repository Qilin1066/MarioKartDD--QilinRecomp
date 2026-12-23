"""Exercise the source launcher's publication and runtime lookup without building a game."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from shell_syntax_test import find_shell

ROOT = Path(__file__).resolve().parents[2]
SHELL = find_shell("sh")


class SourceLauncherTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        (self.root / "mkdd.sh").write_bytes((ROOT / "mkdd.sh").read_bytes().replace(b"\r\n", b"\n"))
        self.bin = self.root / "bin"
        self.bin.mkdir()
        self.build = self.root / "build-game"
        self.build.mkdir()
        self.build.joinpath("Release").mkdir()
        self.build.joinpath("CMakeCache.txt").write_text("CMAKE_GENERATOR:INTERNAL=Ninja\n", encoding="utf-8")
        self.image = self.root / "existing disc.iso"
        self.image.touch()
        self.selection = self.build / "disc-folder.txt"
        self.shell = SHELL
        self.shell_path = os.environ["PATH"]
        posix_root = self.root.as_posix()
        if os.name == "nt":
            self.shell_path = str(Path(self.shell).parent) + os.pathsep + self.shell_path
            posix_root = subprocess.run([self.shell, "-c", "pwd -P"], cwd=self.root, capture_output=True,
                                        text=True, timeout=60, check=True).stdout.strip()
        self.remembered = f"{posix_root}/{self.image.name}"
        self.selection.write_text(self.remembered, encoding="utf-8")
        self.dol = self.build / "main.dol"
        self.dol.write_bytes(b"old")
        self.script(self.bin / "cmake", "printf '%s\\n' \"$*\" >> \"$PWD/steps\"")
        self.script(self.bin / "uname", "echo Darwin")
        self.script(self.bin / "cxx", "case \"$1\" in -dumpversion) echo 20;; *) echo 'fixture clang';; esac")
        self.script(self.build / "qilin", """printf '%s\n' "$2" >> "$PWD/discs"
            printf '%s\n' '{"ok": true, "checked": true}'""")
        self.script(self.build / "qilin-disc", """
            case "$QILIN_FIXTURE_EXTRACTION" in
                empty) : > "$3" ;;
                failure) printf partial > "$3"; exit 7 ;;
                *) printf finished > "$3" ;;
            esac
        """)
        self.script(self.build / "mkdd", 'echo single')
        self.script(self.build / "Release" / "mkdd", 'echo stale')

    def script(self, path, text):
        path.write_bytes(("#!/bin/sh\n" + text + "\n").encode())
        path.chmod(0o755)

    def launcher(self, *args, extraction="", cwd=None):
        env = dict(os.environ, PATH=str(self.bin) + os.pathsep + self.shell_path, CC="cxx", CXX="cxx",
                   QILIN_FIXTURE_EXTRACTION=extraction)
        return subprocess.run([self.shell, str(self.root / "mkdd.sh"), *args], cwd=cwd or self.root, env=env, capture_output=True,
                              text=True, timeout=60)

    def test_tool_failure_or_empty_output_keeps_old_dol_and_selection(self):
        selected = self.root / "requested disc.iso"
        selected.touch()
        for failure in ("failure", "empty"):
            with self.subTest(failure=failure):
                run = self.launcher("build", "--disc", selected.name, extraction=failure)
                self.assertNotEqual(run.returncode, 0)
                self.assertIn("couldn't be copied out", run.stderr)
                self.assertEqual(self.dol.read_bytes(), b"old")
                self.assertEqual(self.selection.read_text(encoding="utf-8"), self.remembered)
                self.assertEqual(list(self.build.glob(".main.dol.*")), [])

    def test_staging_ignores_other_files_and_tool_config_clears_old_dol(self):
        for filename in ("main.dol.new", "disc-folder.txt.tmp"):
            self.build.joinpath(filename).write_bytes(b"other run")
        run = self.launcher("build")
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertTrue(run.stdout.rstrip().endswith("/build-game/mkdd"), run.stdout)
        self.assertEqual(self.dol.read_bytes(), b"finished")
        for filename in ("main.dol.new", "disc-folder.txt.tmp"):
            self.assertEqual(self.build.joinpath(filename).read_bytes(), b"other run")
        configure = [line for line in self.root.joinpath("steps").read_text(encoding="utf-8").splitlines()
                     if line.startswith("-S ")]
        self.assertTrue(configure[0].endswith("-DQILIN_GAME_DOL="))
        self.assertIn("-DQILIN_GAME_DOL=", configure[1])
        self.assertFalse(configure[1].endswith("-DQILIN_GAME_DOL="))

    def test_fast_path_uses_the_active_generator_output(self):
        normal = self.launcher()
        self.assertEqual(normal.returncode, 0, normal.stderr)
        self.assertEqual(normal.stdout.strip(), "single")
        self.build.joinpath("CMakeCache.txt").write_text("CMAKE_CONFIGURATION_TYPES:STRING=Release\n", encoding="utf-8")
        multi = self.launcher()
        self.assertEqual(multi.returncode, 0, multi.stderr)
        self.assertEqual(multi.stdout.strip(), "stale")

    def test_remembered_relative_disc_stays_anchored_to_the_checkout(self):
        elsewhere = self.root / "other directory"
        elsewhere.mkdir()
        self.selection.write_text(self.image.name, encoding="utf-8")
        run = self.launcher(cwd=elsewhere)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(run.stdout.strip(), "single")

    def test_extracted_sys_folder_and_metadata_file_select_the_extracted_root(self):
        extracted = self.root / "extracted game"
        system = extracted / "SYS"
        system.mkdir(parents=True)
        marker = system / "MaIn.DoL"
        marker.touch()
        for selected in (system, marker):
            run = self.launcher("build", "--disc", selected.relative_to(self.root).as_posix())
            self.assertEqual(run.returncode, 0, run.stderr)
        disc_paths = self.root.joinpath("discs").read_text(encoding="utf-8").splitlines()
        self.assertEqual(disc_paths, [self.remembered.rsplit("/", 1)[0] + "/extracted game"] * 2)


if __name__ == "__main__":
    if not SHELL:
        print("no local POSIX shell available")
        sys.exit(77)
    unittest.main()
