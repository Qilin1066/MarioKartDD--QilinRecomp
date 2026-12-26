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
import os
import re
import shlex
import statistics
import subprocess
import sys


def cpu_seconds(command, timeout):
    """(processor time of the whole run, its output)."""
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.QueryProcessCycleTime.argtypes = [wintypes.HANDLE, ctypes.POINTER(ctypes.c_ulonglong)]
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            output, _ = process.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate()
            raise
        cycles = ctypes.c_ulonglong()  # (the kernel's times step by 15.6 ms)
        if not kernel.QueryProcessCycleTime(int(process._handle), ctypes.byref(cycles)):
            raise OSError(ctypes.get_last_error(), "QueryProcessCycleTime")
        used = cycles.value / 1e9
    else:
        import resource
        before = resource.getrusage(resource.RUSAGE_CHILDREN)
        process = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
        after = resource.getrusage(resource.RUSAGE_CHILDREN)
        output = process.stdout
        used = after.ru_utime + after.ru_stime - before.ru_utime - before.ru_stime
    if process.returncode:
        raise RuntimeError(f"{shlex.join(command)} ended with {process.returncode}:\n{output.decode('utf-8', 'replace')[-2000:]}")
    return used, output.decode("utf-8", "replace")


def number_in(output, pattern):
    found = re.search(pattern, output, re.M)
    if not found:
        raise RuntimeError(f"no match for {pattern!r} in the output:\n{output[-2000:]}")
    return float(found[1])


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
    a = parser.parse_args()
    if a.rounds < 2:
        parser.error("--rounds: at least 2")
    commands = [shlex.split(text, posix=os.name != "nt") for text in (a.before, a.after)]
    commands = [[part.strip('"') for part in command] for command in commands]
    if not all(commands):
        parser.error("--before and --after: a command each")
    results = ([], [])
    try:
        for turn in range(a.rounds):
            for which in (0, 1) if turn % 2 == 0 else (1, 0):
                used, output = cpu_seconds(commands[which], a.timeout)
                results[which].append(number_in(output, a.number) if a.number else used)
        change, spread, slower = verdict(*results, a.allow)
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(f"compare_speed: {error}", file=sys.stderr)
        return 2
    unit = "" if a.number else (" G cycles" if os.name == "nt" else " s")
    for name, runs in zip(("before", "after"), results):
        print(f"{name:6}  least {min(runs):.4g}{unit}, median {statistics.median(runs):.4g}{unit}, {len(runs)} rounds")
    print(f"{change:+.1f}% (the rounds differ by {spread:.1f}%): {'SLOWER' if slower else 'not slower'}")
    return int(slower)


if __name__ == "__main__":
    sys.exit(main())
