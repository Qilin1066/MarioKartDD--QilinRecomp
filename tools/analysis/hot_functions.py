#!/usr/bin/env python3
"""Write recomp/src/hot_functions.hpp: the game's functions that MKDD_PROFILE saw running.

    MKDD_PROFILE=race.txt mkdd <disc> ...      (docs/profiling: one file a run)
    python tools/analysis/hot_functions.py race.txt more.txt --exe build/Release/mkdd.exe

qilin lift puts these first, together, so that what a race runs lies in a few megabytes of the
program and not all over it. Addresses only: nothing of the game is in the file. Every run's
functions count, however rarely they were seen; --least leaves out those with fewer samples.
"""
import argparse
import collections
from pathlib import Path
import re
import subprocess
import sys

HEADER = """// Written by tools/analysis/hot_functions.py: do not edit.
// The game's functions seen running by MKDD_PROFILE in races, by address (nothing of the game is
// here but where they are). qilin lift puts them into the first files, so they lie together in the
// program: read from the disc, and kept in the processor's caches and address tables, together.
// Only the order of the functions depends on it.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace qilin {

inline constexpr uint32_t kHotGm4e01[] = {
"""
FOOTER = """};

inline std::span<const uint32_t> hot_functions(std::string_view disc_id) {
    if (disc_id == "GM4E01") return kHotGm4e01;
    return {};
}

}  // namespace qilin
"""


def functions(report):
    """{address: share of the run in percent} of the lifted functions a profile report names."""
    found = collections.Counter()
    for line in report.split("--- grouped")[0].splitlines():
        match = re.match(r"\s*([\d.]+)%\s+(?:qilin::gen::)?fn_([0-9A-F]{8})(?:_wrapped)?\b", line)
        if match:
            found[int(match[2], 16)] += float(match[1])
    return found


def header(addresses):
    addresses = sorted(addresses)
    rows = ["    " + " ".join(f"0x{a:08X}," for a in addresses[i:i + 10]) for i in range(0, len(addresses), 10)]
    return HEADER + "\n".join(rows) + "\n" + FOOTER


def main():
    root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("samples", nargs="+", type=Path)
    parser.add_argument("--exe", type=Path, required=True, help="the program that was profiled, with its symbols")
    parser.add_argument("--least", type=float, default=0.0, metavar="PERCENT", help="leave out functions with less of the runs (added up)")
    parser.add_argument("-o", "--output", type=Path, default=root / "recomp/src/hot_functions.hpp")
    a = parser.parse_args()
    total = collections.Counter()
    for samples in a.samples:
        run = subprocess.run([sys.executable, str(Path(__file__).with_name("profile_report.py")), str(a.exe), str(samples), "1000000", "1"],
                             capture_output=True, text=True, encoding="utf-8", errors="replace")
        if run.returncode:
            sys.exit(f"{samples}: {run.stderr.strip()}")
        seen = functions(run.stdout)
        if not seen:
            sys.exit(f"{samples}: no lifted function in it (is {a.exe} the program that was profiled, with its symbols?)")
        total.update(seen)
    chosen = [address for address, share in total.items() if share >= a.least]
    a.output.write_text(header(chosen), encoding="utf-8", newline="\n")
    print(f"{len(chosen)} functions in {a.output}")


if __name__ == "__main__":
    main()
