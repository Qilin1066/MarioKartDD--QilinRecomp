#!/usr/bin/env python3
"""Check the native replacement tables against the plan and the ported symbols.

Every replacement-table entry in the sources (gcdol.native_tables: GM4E01's places) is checked: the address
must be the start of a function, in a replaced range of the plan (rt::provide
is fatal otherwise), and the function there should be the one the entry names
(symbols.txt). Then every replaced function that lifted code calls, or that
lifted code or data points at, is listed as bound (with its file) or missing.

  audit_natives.py cfg.json --symbols symbols.txt --dol main.dol --sources mkdd/src [--sources other/mkdd/src]
                   [--notes notes.tsv] [-o missing-natives.txt]

With several --sources the later directory's file wins where both have a file
of the same name (a work in progress over the merged tree). notes.tsv
(`NAME<tab>what the function does`) adds a line to each missing function.
"""
import argparse
import bisect
import json
import os
import pathlib
import re
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gcdol  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
NEEDS_REPLACEMENT = gcdol.NATIVE_KINDS | {"drop"}


def base_name(mangled):
    """`alloc__7JKRHeapFUli` -> `alloc`; C names unchanged."""
    name = mangled.split(" (")[0].split("::")[-1]  # table entries: "System::getPerspAspect", "x (no debugger)"
    m = re.match(r"^(.+?)__[0-9A-Z]", name)
    return m.group(1) if m and not name.startswith("__") else name


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("cfg")
    ap.add_argument("--symbols", required=True)
    ap.add_argument("--dol", required=True)
    ap.add_argument("--plan", default=str(ROOT / "data/GM4E01/plan.tsv"))
    ap.add_argument("--build", choices=("GM4E01", "GM4P01"), help="native table build when the plan is outside its normal directory")
    ap.add_argument("--sources", action="append", required=True)
    ap.add_argument("--notes")
    ap.add_argument("-o", "--output")
    args = ap.parse_args()

    target = pathlib.Path(args.output) if args.output else None
    if target is not None:
        for item in (args.cfg, args.symbols, args.dol, args.plan, args.notes):
            if not item:
                continue
            source = pathlib.Path(item)
            if target.resolve() == source.resolve() or (target.exists() and source.exists() and target.samefile(source)):
                raise ValueError("the native audit output must be separate from its inputs")
    plan = gcdol.Plan(args.plan)
    symbols = {a: (n, lib, obj, c) for a, _, n, lib, obj, c in gcdol.read_symbols(args.symbols)}
    with open(args.cfg, encoding="utf-8-sig") as cfg:
        functions = gcdol.cfg_functions(json.load(cfg))
    starts = [f[0] for f in functions]
    start_set = set(starts)
    notes = {}
    if args.notes:
        with open(args.notes, encoding="utf-8-sig") as source:
            for line in source:
                if "\t" in line and not line.startswith("#"):
                    k, v = line.rstrip("\n").split("\t", 1)
                    notes[k] = v

    bound = {}
    problems = []
    for a, entry, fname, tree in gcdol.native_tables(args.sources, plan=args.plan, build=args.build):
        where = f"{tree}/{fname}"
        kind, lib = plan.decide(a)
        sym = symbols.get(a)
        if a in bound:
            problems.append(f"{a:08X} {entry} ({where}): also bound in {bound[a][1]} as {bound[a][0]}")
        bound[a] = (entry, where)
        if a not in start_set:
            i = bisect.bisect_right(starts, a) - 1
            inside = symbols.get(starts[i], ("?",))[0] if i >= 0 and a < functions[i][1] else "no function"
            problems.append(f"{a:08X} {entry} ({where}): not a function start (inside {inside})")
        elif kind not in gcdol.NATIVE_KINDS:
            problems.append(f"{a:08X} {entry} ({where}): in a {kind} range ({lib}): rt::provide is fatal")
        elif sym is None:
            problems.append(f"{a:08X} {entry} ({where}): no name in symbols.txt to compare")
        elif base_name(sym[0]) != base_name(entry) and sym[0] != entry:
            problems.append(f"{a:08X} {entry} ({where}): symbols.txt says {sym[0]} (confidence {sym[3]})")

    # replaced functions lifted code calls or points at
    needed = {}
    for start, _, calls in functions:
        if plan.decide(start)[0] not in gcdol.LIFTED_KINDS:
            continue
        for c in calls:
            if plan.decide(c)[0] in NEEDS_REPLACEMENT:
                needed.setdefault(c, set()).add(start)
    dol = gcdol.Dol(args.dol)
    pointed = {}
    internal = ("dolphin/os", "dolphin/vi", "dolphin/dvd", "dolphin/card", "dolphin/exi", "dolphin/si", "dolphin/pad",
                "dolphin/ar", "dolphin/eth", "dolphin/db", "dolphin/base", ".init")
    for a, w in dol.data_words():
        if w in start_set:
            kind, library = plan.decide(w)
            if kind in NEEDS_REPLACEMENT and not library.startswith(internal):
                pointed.setdefault(w, []).append(a)
    for start, end, _ in functions:
        if plan.decide(start)[0] not in gcdol.LIFTED_KINDS:
            continue
        for address, value in gcdol.built_addresses(dol, start, end):
            if value in start_set and plan.decide(value)[0] in NEEDS_REPLACEMENT:
                pointed.setdefault(value, []).append(address)

    def name(a):
        return symbols.get(a, ("?",))[0]

    out = []
    out.append(f"# Native replacements: {len(bound)} table entries in {', '.join(args.sources)}")
    out.append(f"# Table entries with a problem: {len(problems)}")
    out += ["#   " + p for p in problems]
    def usable(address):
        return address in bound and plan.decide(address)[0] in gcdol.NATIVE_KINDS

    have = [a for a in needed if usable(a)]
    miss = sorted(a for a in needed if not usable(a))
    out.append(f"# Replaced or dropped functions lifted code calls: {len(needed)}; bound {len(have)}, missing {len(miss)}")
    ptr_miss = sorted(a for a in pointed if not usable(a) and a not in needed)
    out.append(f"# Replaced or dropped functions only pointed at (data or address loads in lifted code): "
               f"{len([a for a in pointed if a not in needed])}; missing {len(ptr_miss)}")
    out.append("#")
    out.append("# MISSING (address name [library]; what it does; callers)")
    for a in miss + ptr_miss:
        callers = sorted(needed.get(a, ()))
        out.append(f"{a:08X} {name(a)} [{plan.decide(a)[1]}]")
        if name(a) in notes:
            out.append(f"    does: {notes[name(a)]}")
        if callers:
            out.append("    called from: " + ", ".join(f"{c:08X} {name(c)}" for c in callers[:8])
                       + (f" and {len(callers) - 8} more" if len(callers) > 8 else ""))
        if a in pointed:
            out.append("    pointed at from: " + " ".join(f"{p:08X}" for p in pointed[a][:6]))
    out.append("#")
    out.append("# BOUND (address name: file)")
    for a in sorted(have + [a for a in pointed if usable(a) and a not in needed]):
        out.append(f"{a:08X} {name(a)}: {bound[a][1]}" + ("" if base_name(name(a)) == base_name(bound[a][0]) else f" as {bound[a][0]}"))
    out.append("#")
    out.append("# BOUND BUT NOT CALLED by lifted code directly (internal, by pointer, or unused)")
    for a in sorted(a for a in bound if a not in needed and a not in pointed):
        out.append(f"{a:08X} {bound[a][0]}: {bound[a][1]}")
    text = "\n".join(out) + "\n"
    if target is not None:
        with tempfile.TemporaryDirectory(prefix=".native-audit-", dir=target.parent) as stage:
            tmp = pathlib.Path(stage) / "audit.txt"
            tmp.write_text(text, encoding="utf-8", newline="\n")
            tmp.replace(target)
        print("\n".join(out[:4 + len(problems)]))
    else:
        sys.stdout.write(text)
    return 1 if problems or miss or ptr_miss else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f"audit_natives: {error}")
