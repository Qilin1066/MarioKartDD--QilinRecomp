#!/usr/bin/env python3
"""What the lifted code costs, function by function, and what a change to the lifter did to it.

    python tools/analysis/lift_report.py <generated folder>                  the dearest functions
    python tools/analysis/lift_report.py <old folder> <new folder>           what grew and what shrank
        [--objects <folder> [--objects-old <folder>]]   compiled sizes, from the object files (.o, .obj)
        [--all] [--top 30] [--fail-over PERCENT]

Counts, for each function: statements; reads and writes of the guest's registers in memory (Cpu:
what a call or a rare path makes the code put back and fetch); checked reads and writes of guest
memory; calls. By default only of the functions races run (recomp/src/hot_functions.hpp).
--fail-over ends with 1 when the total of any of them, or of the compiled size, grew by more: a
lifter that got worse is noticed without compiling or playing the game.
"""
import argparse
import collections
from pathlib import Path
import re
import struct
import sys

COLUMNS = ("statements", "state", "memory", "calls")
START = re.compile(r"^(?:static |\[\[\w+(?:::\w+)?\]\] |QILIN_\w+ |inline |__declspec\(\w+\) )*void (fn_[0-9A-F]{8})(\w*)\(Cpu& c(?:,[^)\n]*)?\) \{(.*)$", re.MULTILINE)
STATE = re.compile(r"\bc\.(?!hooks|mem\b)\w+")
MEMORY = re.compile(r"\b(?:read|write)(?:8|16|32|64|_\w+)?\w*\(m\b")
CALL = re.compile(r"\bfn_[0-9A-F]{8}\w*\(c\)")


def measure(text, wanted=None):
    """{function: Counter of COLUMNS}, each function's parts (its rare half, its cold pieces) added to it.
    `wanted`: only these functions."""
    found, end = {}, 0
    for start in START.finditer(text):
        if start.start() < end or (wanted is not None and start[1] not in wanted):
            continue
        if start[3].endswith("}"):  # (all on one line)
            body, end = start[3][:-1], start.end()
        else:
            end = text.find("\n}", start.end())
            end = len(text) if end < 0 else end
            body = text[start.start(3):end]
        counts = found.setdefault(start[1], collections.Counter({c: 0 for c in COLUMNS}))
        counts["statements"] += body.count(";")
        counts["state"] += len(STATE.findall(body))
        counts["memory"] += len(MEMORY.findall(body))
        counts["calls"] += len(CALL.findall(body))
    return found


def measure_folder(folder, wanted=None):
    files = sorted(Path(folder).glob("lifted_*.cpp"))
    if not files:
        raise ValueError(f"no lifted_*.cpp in {folder}")
    found = {}
    for path in files:
        for name, counts in measure(path.read_text(encoding="utf-8"), wanted).items():
            found.setdefault(name, collections.Counter()).update(counts)
    return found


def object_sizes(data):
    """{symbol: bytes} of the functions in an ELF64 or x86-64/ARM64 COFF object file."""
    if data[:6] == b"\x7fELF\x02\x01":
        return elf_sizes(data)
    big = data[:4] == b"\0\0\xff\xff"
    machine = struct.unpack_from("<H", data, 6 if big else 0)[0]
    if machine not in (0x8664, 0xAA64):
        raise ValueError("neither a 64-bit ELF nor an x86-64 or ARM64 COFF object")
    return coff_sizes(data, big)


def elf_sizes(data):
    offset, = struct.unpack_from("<Q", data, 40)
    size, number = struct.unpack_from("<HH", data, 58)
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, offset + i * size) for i in range(number)]
    sizes = collections.Counter()
    for _, kind, _, _, at, length, link, _, _, each in sections:
        if kind != 2:  # the symbol table
            continue
        names = sections[link][4]
        for entry in range(at, at + length, each):
            name, info, _, _, _, bytes_ = struct.unpack_from("<IBBHQQ", data, entry)
            if info & 15 == 2:  # a function
                begin = names + name
                sizes[data[begin:data.index(b"\0", begin)].decode()] += bytes_
    return sizes


def coff_sizes(data, big):
    # No sizes in COFF: each function ends where the next begins, or its section does.
    if big:
        number, table, symbols = struct.unpack_from("<III", data, 44)
        first, entry, sections_at = "<8sIiHBB", 20, 56
    else:
        number, = struct.unpack_from("<H", data, 2)
        table, symbols = struct.unpack_from("<II", data, 8)
        first, entry, sections_at = "<8sIhHBB", 18, 20
    lengths = [struct.unpack_from("<I", data, sections_at + 40 * i + 16)[0] for i in range(number)]
    strings, places, i = table + symbols * entry, collections.defaultdict(list), 0
    while i < symbols:
        raw, value, section, kind, _, more = struct.unpack_from(first, data, table + i * entry)
        i += 1 + more
        if section > 0 and kind == 0x20:
            if raw[:4] == b"\0\0\0\0":
                begin = strings + struct.unpack_from("<I", raw, 4)[0]
                name = data[begin:data.index(b"\0", begin)]
            else:
                name = raw.rstrip(b"\0")
            places[section].append((value, name.decode()))
    sizes = collections.Counter()
    for section, starts in places.items():
        starts.sort()
        for (at, name), (end, _) in zip(starts, starts[1:] + [(lengths[section - 1], "")]):
            sizes[name] += end - at
    return sizes


def add_objects(found, folder):
    files = [p for p in Path(folder).iterdir() if p.suffix in (".o", ".obj")]
    if not files:
        raise ValueError(f"no object files in {folder}")
    for path in files:
        for symbol, size in object_sizes(path.read_bytes()).items():
            name = re.search(r"fn_[0-9A-F]{8}", symbol)
            if name and name[0] in found:
                found[name[0]]["bytes"] += size


def hot(root):
    text = (root / "recomp/src/hot_functions.hpp").read_text(encoding="utf-8")
    return {"fn_" + a for a in re.findall(r"0x([0-9A-F]{8}),", text)}


def total(found, names, column):
    return sum(found[n][column] for n in names)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folders", nargs="+", type=Path, metavar="folder")
    parser.add_argument("--objects", type=Path)
    parser.add_argument("--objects-old", type=Path)
    parser.add_argument("--all", action="store_true", help="every function, not only those races run")
    parser.add_argument("--top", type=int, default=30)
    parser.add_argument("--fail-over", type=float, metavar="PERCENT")
    a = parser.parse_args()
    if len(a.folders) > 2:
        parser.error("one folder, or two to compare")
    if a.fail_over is not None and len(a.folders) != 2:
        parser.error("--fail-over compares two folders")
    if a.objects_old and (not a.objects or len(a.folders) != 2):
        parser.error("--objects-old goes with --objects and two folders")
    try:
        wanted = None if a.all else hot(Path(__file__).resolve().parents[2])
        sets = [measure_folder(folder, wanted) for folder in a.folders]
        if a.objects:
            add_objects(sets[-1], a.objects)
        if a.objects_old:
            add_objects(sets[0], a.objects_old)
    except (OSError, ValueError) as error:
        print(f"lift_report: {error}", file=sys.stderr)
        return 2
    new = sets[-1]
    names = set.intersection(*(set(s) for s in sets))
    if not names:
        print("lift_report: none of the functions races run is there (--all: every function)", file=sys.stderr)
        return 2
    columns = COLUMNS + (("bytes",) if a.objects and (len(sets) == 1 or a.objects_old) else ())
    print(f"{len(names)} functions" + ("" if a.all else " that races run") + f"{'':12}" + "".join(f"{c:>14}" for c in columns))
    worse = []
    if len(sets) == 1:
        print(f"{'all':28}" + "".join(f"{total(new, names, c):14}" for c in columns))
        for name in sorted(names, key=lambda n: (-new[n][columns[-1] if "bytes" in columns else "statements"], n))[:a.top]:
            print(f"{name:28}" + "".join(f"{new[name][c]:14}" for c in columns))
        return 0
    old = sets[0]
    for label, values in (("before", old), ("after", new)):
        print(f"{label:28}" + "".join(f"{total(values, names, c):14}" for c in columns))
    changes = [100.0 * (total(new, names, c) / max(1, total(old, names, c)) - 1.0) for c in columns]
    print(f"{'change':28}" + "".join(f"{change:+13.2f}%" for change in changes))
    if a.fail_over is not None:
        worse = [c for c, change in zip(columns, changes) if change > a.fail_over]
    key = columns[-1] if "bytes" in columns else "statements"
    moved = sorted((n for n in names if any(new[n][c] != old[n][c] for c in columns)), key=lambda n: (-abs(new[n][key] - old[n][key]), n))
    print(f"{len(moved)} of them changed" + (f"; the {min(a.top, len(moved))} that changed most:" if moved else ""))
    for name in moved[:a.top]:
        print(f"{name:28}" + "".join(f"{new[name][c]:8}{new[name][c] - old[name][c]:+6}" for c in columns))
    if worse:
        print(f"worse by more than {a.fail_over:g}%: {', '.join(worse)}")
    return int(bool(worse))


if __name__ == "__main__":
    sys.exit(main())
