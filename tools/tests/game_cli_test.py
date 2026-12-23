"""Validate the native program's command line with no game or renderer."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


PROGRAM = Path(sys.argv.pop(1)).resolve()


class NativeCommandLineTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.scratch = Path(temp.name)
        self.data = self.scratch / "profile"

    def run_game(self, *args):
        return subprocess.run([PROGRAM, *args], cwd=self.scratch, env=dict(os.environ, MKDD_SAVE_DIR=str(self.data)),
                              capture_output=True, text=True, errors="replace", timeout=60)

    def test_help_and_bad_arguments_leave_settings_unopened(self):
        help_text = self.run_game("--help")
        self.assertEqual(help_text.returncode, 0)
        self.assertIn("usage: mkdd", help_text.stdout)
        for args, diagnostic in (
            (("--unknown",), "unknown option: --unknown"),
            (("--headless", "--offscreen", "example.iso"), "cannot be used together"),
            (("--bench-record", "scene.dff", "1", "extra"), "usage: mkdd"),
            (("--render-dff", "scene.dff", "output.ppm", "1", "extra"), "usage: mkdd"),
        ):
            with self.subTest(args=args):
                run = self.run_game(*args)
                self.assertEqual(run.returncode, 2, run.stderr)
                self.assertIn(diagnostic, run.stderr)
        self.assertFalse(self.data.exists())

    def test_end_of_options_preserves_a_leading_dash_in_a_path(self):
        run = self.run_game("--headless", "--", "-example.iso")
        self.assertNotEqual(run.returncode, 2, run.stderr)
        self.assertIn("-example.iso", run.stderr)
        self.assertNotIn("unknown option", run.stderr)

    def test_failed_log_rotation_preserves_the_previous_report(self):
        self.data.mkdir()
        previous = self.data / "mkdd.log"
        previous.write_text("previous diagnostic", encoding="utf-8")
        (self.data / "mkdd.old.log").mkdir()
        run = self.run_game("--headless", "missing.iso")
        self.assertIn("was preserved because it could not be moved", run.stderr)
        self.assertEqual(previous.read_text(encoding="utf-8"), "previous diagnostic")

    def test_unusable_disc_leaves_the_queued_restore_unconsumed(self):
        self.data.mkdir()
        request = self.data / "restore-save.txt"
        request.write_bytes(b"fixture: still queued\n")
        run = self.run_game("--headless", "missing.iso")
        self.assertIn("missing.iso", run.stderr)
        self.assertEqual(request.read_bytes(), b"fixture: still queued\n")
        self.assertFalse((self.data / "restore-save.failed.txt").exists())


if __name__ == "__main__":
    unittest.main()
