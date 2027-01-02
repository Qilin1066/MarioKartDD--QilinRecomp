import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


PUBLISH = Path(__file__).resolve().parents[1] / "player-kit" / "publish-pair.py"


class PublishPairTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.new_first, self.first, self.new_second, self.second, self.backup = (
            root / name for name in ("first.staged", "first", "second.staged", "second", "first.before")
        )
        for name, path in (("new first", self.new_first), ("new second", self.new_second),
                           ("old first", self.first), ("old second", self.second)):
            path.write_text(name, encoding="utf-8")

    def publish(self):
        return subprocess.run([sys.executable, PUBLISH, self.new_first, self.first,
                               self.new_second, self.second, self.backup], text=True, capture_output=True, timeout=10)

    def test_publishes_both_replacements(self):
        result = self.publish()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.first.read_text(), "new first")
        self.assertEqual(self.second.read_text(), "new second")
        self.assertFalse(self.backup.exists())

    def test_preserves_existing_backup(self):
        self.backup.write_text("earlier backup", encoding="utf-8")
        self.assertNotEqual(self.publish().returncode, 0)
        self.assertEqual(self.first.read_text(), "old first")
        self.assertEqual(self.backup.read_text(), "earlier backup")

    def test_does_not_publish_over_a_directory(self):
        self.second.unlink()
        self.second.mkdir()
        self.assertNotEqual(self.publish().returncode, 0)
        self.assertEqual(self.first.read_text(), "old first")
        self.assertTrue(self.second.is_dir())

    def test_destination_may_not_alias_staged_file(self):
        self.second.unlink()
        try:
            os.link(self.new_first, self.second)
        except OSError:
            self.skipTest("hard links unavailable")
        self.assertNotEqual(self.publish().returncode, 0)
        self.assertEqual(self.first.read_text(), "old first")
        self.assertEqual(self.new_first.read_text(), "new first")


if __name__ == "__main__":
    unittest.main()
