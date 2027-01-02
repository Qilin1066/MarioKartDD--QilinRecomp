"""tools/check/compare_speed.py: its verdict, and that it measures a program's own work."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile
import time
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

    def test_embedded_quotes_and_backslashes_reach_the_benchmark(self):
        arguments = [sys.executable, "-c", 'import sys; assert sys.argv[1] == \'a"b\\\\c\'; print("score 42")', 'a"b\\c']
        command = subprocess.list2cmdline(arguments) if os.name == "nt" else shlex.join(arguments)
        result = run("--before", command, "--after", command, "--rounds", "2", "--number", r"score (\d+)")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_invalid_options_fail_before_running(self):
        for option, value, diagnostic in (
            ("--allow", "nan", "nonnegative percentage"),
            ("--allow", "-1", "nonnegative percentage"),
            ("--timeout", "0", "positive number of seconds"),
            ("--timeout", "inf", "positive number of seconds"),
            ("--number", "(a)(b)", "one capture group"),
            ("--number", "[", "unterminated"),
        ):
            with self.subTest(option=option, value=value):
                result = run("--before", "missing-executable", "--after", "also-missing", option, value)
                self.assertEqual(result.returncode, 2)
                self.assertIn(diagnostic, result.stderr)

    def test_a_nonfinite_measurement_is_not_a_verdict(self):
        command = f'"{sys.executable}" -c "print(float(1e999))"'
        result = run("--before", command, "--after", command, "--number", "(inf)", "--rounds", "2")
        self.assertEqual(result.returncode, 2)
        self.assertIn("finite and positive", result.stderr)

    def test_console_measurement_does_not_collect_cpu_time(self):
        args = [sys.executable, "-c", "print(42)"]
        command = subprocess.list2cmdline(args) if os.name == "nt" else args
        used, output = compare_speed.cpu_seconds(command, 10, measure_cpu=False)
        self.assertEqual(used, 0.0)
        self.assertEqual(output.strip(), "42")

    def test_timeout_does_not_wait_for_an_inherited_stdout(self):
        child = ("import pathlib, sys, time\n"
                 "stop = pathlib.Path(sys.argv[1])\n"
                 "stop.with_suffix('.ready').touch()\n"
                 "deadline = time.monotonic() + 12\n"
                 "while not stop.exists() and time.monotonic() < deadline: time.sleep(0.05)\n"
                 "if stop.exists(): stop.with_suffix('.ready').unlink()\n")
        parent = "import subprocess, sys, time; subprocess.Popen([sys.executable, '-c', *sys.argv[1:]]); time.sleep(20)"
        with tempfile.TemporaryDirectory() as temporary:
            stop = Path(temporary) / "stop"
            args = [sys.executable, "-c", parent, child, str(stop)]
            command = subprocess.list2cmdline(args) if os.name == "nt" else args
            start = time.monotonic()
            try:
                with self.assertRaises(subprocess.TimeoutExpired):
                    compare_speed.cpu_seconds(command, 3)
                self.assertLess(time.monotonic() - start, 9)
                self.assertTrue(stop.with_suffix(".ready").is_file())
            finally:
                stop.touch()
                for _ in range(40):
                    if not stop.with_suffix(".ready").exists():
                        break
                    time.sleep(0.05)


if __name__ == "__main__":
    unittest.main()
