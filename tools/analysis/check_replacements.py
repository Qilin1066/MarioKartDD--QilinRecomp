#!/usr/bin/env python3
"""Find calls from lifted code that would stop the game: into replaced
functions with no replacement, and into dropped code.

A function in a "replace" range of the library plan runs only if mkdd/src
provides it (a replacement-table entry, by its place in builds.cpp); otherwise the call stops the
game with an error naming it. This lists every such function that lifted code
calls directly, with its callers, so they can be written before the game gets
there. Calls through function pointers aren't in the call graph; with --dol,
the pointers themselves are checked: every function whose address lifted code
builds (lis with addi or ori), and every function a data word points at, in
libraries other than those given with --internal (libraries whose tables only
their own replaced code reads). Lifted code calling dropped code (which isn't translated at all) is
reported too: such a function needs a replace range in the plan
(make_plan.py's tables) and a replacement.

  qilin cfg <main.dol> --json cfg.json
  tools/analysis/check_replacements.py cfg.json [--plan data/GM4E01/plan.tsv] [--symbols work/symbols.txt]

With --symbols (port_symbols.py's list) every address is printed with its name.

The narrowest plan range holding an address decides it, as in qilin lift.
Exit status 1 if any are missing.
"""
import argparse
import json
import os
import pathlib
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gcdol  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cfg", help="qilin cfg --json output")
    ap.add_argument("--plan", default=str(ROOT / "data/GM4E01/plan.tsv"))
    ap.add_argument("--build", choices=("GM4E01", "GM4P01"), help="native table build when the plan is outside its normal directory")
    ap.add_argument("--sources", default=str(ROOT / "mkdd/src"))
    ap.add_argument("--dol", help="main.dol: also check function pointers (addresses built by lifted code, data words)")
    ap.add_argument("--internal", action="append",
                    default=["dolphin/os", "dolphin/vi", "dolphin/dvd", "dolphin/card", "dolphin/exi", "dolphin/si",
                             "dolphin/pad", "dolphin/ar", "dolphin/eth", "dolphin/db", "dolphin/base", ".init"],
                    help="a library (prefix) whose data tables only its own replaced code reads")
    ap.add_argument("--symbols", help="symbols.txt: print names with the addresses")
    args = ap.parse_args()

    names = {address: symbol for address, _, symbol, _, _, _ in gcdol.read_symbols(args.symbols)} if args.symbols else {}

    def name(a):
        return f"{a:08X} {names[a]}" if a in names else f"{a:08X}"

    plan = gcdol.Plan(args.plan)
    provided = {a for a, _, _, _ in gcdol.native_tables([args.sources], plan=args.plan, build=args.build)}
    with open(args.cfg, encoding="utf-8-sig") as cfg:
        functions = gcdol.cfg_functions(json.load(cfg))
    missing = {}
    for start, _, calls in functions:
        if plan.decide(start)[0] not in gcdol.LIFTED_KINDS:
            continue
        for callee in calls:
            kind, library = plan.decide(callee)
            if (kind in gcdol.NATIVE_KINDS and callee not in provided) or kind == "drop":
                missing.setdefault(callee, (f"{kind}: {library}", set()))[1].add(start)

    print(f"{len(provided)} replacements provided; {len(missing)} functions called by lifted code are dropped or have none")
    for callee, (library, callers) in sorted(missing.items()):
        print(f"  {name(callee)}  {library}: called from {', '.join(name(c) for c in sorted(callers))}")
    pointed = check_pointers(gcdol.Dol(args.dol), functions, plan, provided, args.internal, name) if args.dol else {}
    return 1 if missing or pointed else 0


def check_pointers(dol, functions, plan, provided, internal, name):
    unanswered = {}
    for address, _, _ in functions:
        kind, library = plan.decide(address)
        if (kind in gcdol.NATIVE_KINDS and address not in provided) or kind == "drop":
            unanswered[address] = kind, library

    found = {}
    for address, word in dol.data_words():
        if word in unanswered:
            _, library = unanswered[word]
            if not library.startswith(tuple(internal)) and "debugger stub" not in library:
                found.setdefault(word, []).append(f"data {address:08X}")

    for start, end, _ in functions:
        if plan.decide(start)[0] not in gcdol.LIFTED_KINDS:
            continue
        for address, value in gcdol.built_addresses(dol, start, end):
            if value in unanswered:
                found.setdefault(value, []).append(f"code {address:08X}")
    print(f"{len(found)} functions lifted code or data points at are dropped or have no replacement")
    for v, where in sorted(found.items()):
        kind, library = unanswered[v]
        print(f"  {name(v)}  {kind}: {library}: {' '.join(where[:6])}")
    return found


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f"check_replacements: {error}")
