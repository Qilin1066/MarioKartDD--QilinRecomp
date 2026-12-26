"""tools/check/compare_speed.py: its verdict, and that it measures a program's own work."""
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/check"))
import compare_speed  # noqa: E402

TOOL = ROOT / "tools/check/compare_speed.py"


def run(*arguments):
    return subprocess.run([sys.executable, str(TOOL), *arguments], capture_output=True, text=True, timeout=120)


class CompareSpeedTest(unittest.TestCase):
    def test_one_disturbed_round_changes_nothing(self):
        change, _, slower = compare_speed.verdict([10.0, 10.1, 18.0], [10.0, 25.0, 10.1], 2.0)
        self.assertAlmostEqual(change, 0.0)
        self.assertFalse(slower)

    def test_a_real_loss_is_seen_and_a_gain_is_not_a_loss(self):
        self.assertTrue(compare_speed.verdict([10.0, 10.1, 10.2], [11.0, 11.1, 11.1], 2.0)[2])
        self.assertFalse(compare_speed.verdict([11.0, 11.1, 11.1], [10.0, 10.1, 10.2], 2.0)[2])

    def test_rounds_that_differ_much_prove_nothing(self):
        self.assertFalse(compare_speed.verdict([10.0, 12.0, 12.0], [11.0, 11.1, 11.1], 2.0)[2])

    def test_programs(self):
        python = f'"{sys.executable}" -c '
        little, much = python + '"print(sum(range(1000)),40)"', python + '"print(sum(range(30000000)),90)"'
        slower = run("--before", little, "--after", much, "--rounds", "2", "--allow", "10")
        self.assertEqual(slower.returncode, 1, slower.stdout + slower.stderr)
        self.assertIn("SLOWER", slower.stdout)
        by_number = run("--before", much, "--after", little, "--rounds", "2", "--number", r"\d+ (\d+)")
        self.assertEqual(by_number.returncode, 0, by_number.stdout + by_number.stderr)
        self.assertIn("-55.6%", by_number.stdout)

    def test_a_failed_run_is_not_a_verdict(self):
        failed = run("--before", f'"{sys.executable}" -c "raise(SystemExit(3))"', "--after", f'"{sys.executable}" -c "1"', "--rounds", "2")
        self.assertEqual(failed.returncode, 2)
        self.assertIn("ended with 3", failed.stderr)


if __name__ == "__main__":
    unittest.main()
