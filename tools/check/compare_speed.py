#!/usr/bin/env python3
"""Tell whether one program is slower than another, on a computer that is busy with other work.

    python tools/check/compare_speed.py --before "old/mkdd --bench-record frame.dff 200" \\
                                        --after  "new/mkdd --bench-record frame.dff 200"

Runs the two in turn (before, after, after, before, ...) and compares the processor time each
used itself, which another program's load moves far less than the clock on the wall. --number
takes a number out of each run's output instead (a regular expression with one group: a benchmark's
own figure). The least of the rounds stands for each program: whatever else runs only ever adds.

Ends with 0 when the second isn't slower than --allow percent beyond what the rounds themselves
differ by, 1 when it is, 2 when a run failed.
"""
import argparse
import json
import math
import os
import re
import shlex
import statistics
import subprocess
import sys
import tempfile


def cpu_seconds(command, timeout, measure_cpu=True):
    """(processor time of the whole run, its output)."""
    if measure_cpu and os.name != "nt":
        import resource
        before = resource.getrusage(resource.RUSAGE_CHILDREN)
    used = 0.0
    # A child of the benchmark can inherit stdout. A file lets the deadline
    # depend on the benchmark process, without waiting for that child to close a pipe.
    with tempfile.TemporaryFile() as output:
        with subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT) as process:
            try:
                process.wait(timeout=timeout)
            except subprocess.TimeoutExpired as error:
                process.kill()
                process.wait()
                output.seek(max(0, output.seek(0, os.SEEK_END) - 2000))
                error.output = output.read().decode("utf-8", "replace")
                raise
            if measure_cpu and process.returncode == 0:
                if os.name == "nt":
                    import ctypes
                    from ctypes import wintypes
                    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
                    kernel.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
                    created, ended, system, user = (wintypes.FILETIME() for _ in range(4))
                    if not kernel.GetProcessTimes(int(process._handle), *(ctypes.byref(value) for value in (created, ended, system, user))):
                        raise OSError(ctypes.get_last_error(), "GetProcessTimes")
                    used = sum((value.dwHighDateTime << 32) + value.dwLowDateTime for value in (system, user)) / 10_000_000
                else:
                    after = resource.getrusage(resource.RUSAGE_CHILDREN)
                    used = after.ru_utime + after.ru_stime - before.ru_utime - before.ru_stime
        output.seek(0 if not measure_cpu else max(0, output.seek(0, os.SEEK_END) - 2000))
        captured = output.read().decode("utf-8", "replace")
    if process.returncode:
        name = command if isinstance(command, str) else shlex.join(command)
        raise RuntimeError(f"{name} ended with {process.returncode}:\n{captured[-2000:]}")
    return used, captured


def number_in(output, pattern):
    found = pattern.search(output)
    if not found:
        raise RuntimeError(f"no match for {pattern.pattern!r} in the output:\n{output[-2000:]}")
    try:
        value = float(found[1])
    except (ValueError, TypeError):
        raise RuntimeError(f"{pattern.pattern!r} captured {found[1]!r}, which is not a number") from None
    if not math.isfinite(value) or value <= 0:
        raise RuntimeError(f"{pattern.pattern!r} captured {found[1]!r}: the number must be finite and positive")
    return value


def verdict(before, after, allow):
    """(change in percent, the rounds' own spread in percent, slower?). The spread is how far each
    program's second-best round is from its best: what a repeated run differs by with nothing changed."""
    least = [min(before), min(after)]
    if least[0] <= 0 or least[1] <= 0:
        raise RuntimeError("a run used no processor time: give the benchmark more to do")
    change = 100.0 * (least[1] / least[0] - 1.0)
    spread = max((100.0 * (sorted(runs)[1] / min(runs) - 1.0) for runs in (before, after) if len(runs) > 1), default=0.0)
    return change, spread, change > allow + spread


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--before", required=True, help="the command to compare with")
    parser.add_argument("--after", required=True, help="the command to judge")
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--allow", type=float, default=2.0, metavar="PERCENT")
    parser.add_argument("--number", metavar="REGEX", help="compare the number this finds in the output (less is better)")
    parser.add_argument("--timeout", type=float, default=300.0, metavar="SECONDS", help="for one run")
    parser.add_argument("--warmup", type=int, default=0, metavar="ROUNDS", help="unmeasured rounds before sampling")
    parser.add_argument("--json", action="store_true", help="print the result and every sample as JSON")
    a = parser.parse_args()
    if a.rounds < 2:
        parser.error("--rounds: at least 2")
    if a.warmup < 0:
        parser.error("--warmup cannot be negative")
    if not math.isfinite(a.allow) or a.allow < 0:
        parser.error("--allow: a finite, nonnegative percentage")
    if not math.isfinite(a.timeout) or a.timeout <= 0:
        parser.error("--timeout: a finite, positive number of seconds")
    try:
        pattern = re.compile(a.number, re.M) if a.number is not None else None
        # Windows passes a command line intact to CreateProcess. POSIX passes a list of arguments.
        commands = [text.strip() if os.name == "nt" else shlex.split(text) for text in (a.before, a.after)]
    except (ValueError, re.error) as error:
        parser.error(str(error))
    if pattern is not None and pattern.groups != 1:
        parser.error("--number: the regular expression must have one capture group")
    if any(not command or command in ('""', "''") or not command[0] for command in commands):
        parser.error("--before and --after: a command each")
    results = ([], [])
    try:
        for turn in range(a.warmup):
            for which in (0, 1) if turn % 2 == 0 else (1, 0):
                cpu_seconds(commands[which], a.timeout)
        for turn in range(a.rounds):
            for which in (0, 1) if turn % 2 == 0 else (1, 0):
                used, output = cpu_seconds(commands[which], a.timeout, measure_cpu=pattern is None)
                results[which].append(number_in(output, pattern) if pattern is not None else used)
        change, spread, slower = verdict(*results, a.allow)
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(f"compare_speed: {error}", file=sys.stderr)
        if isinstance(error, subprocess.TimeoutExpired) and error.output:
            print(error.output, file=sys.stderr, end="")
        return 2
    if a.json:
        print(json.dumps({"before": results[0], "after": results[1], "change_percent": change, "spread_percent": spread,
                          "slower": slower, "unit": "benchmark" if pattern is not None else "seconds"}, allow_nan=False))
        return int(slower)
    unit = "" if pattern is not None else " s"
    for name, runs in zip(("before", "after"), results):
        print(f"{name:6}  least {min(runs):.4g}{unit}, median {statistics.median(runs):.4g}{unit}, {len(runs)} rounds")
    print(f"{change:+.1f}% (the rounds differ by {spread:.1f}%): {'SLOWER' if slower else 'not slower'}")
    return int(slower)


if __name__ == "__main__":
    sys.exit(main())
