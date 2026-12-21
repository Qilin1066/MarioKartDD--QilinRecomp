#!/usr/bin/env python3
"""A static trace of the boot: which replaced functions and hardware registers the game
reaches, in roughly the order it reaches them.

The call graph is walked depth-first in call order from a list of stages:

  1. the static constructors (.ctors, in table order), which __init_user runs;
  2. System::init, the first call of main: everything before the first frame;
  3. System::run, the frame loop;
  4. then one stage per class named with --stage (all the class's functions as
     roots: an application or scene the loop enters through a virtual call),
     each on its own, whatever the earlier stages listed.

Edges are direct calls and function addresses a function builds (thread entry
points, callbacks: marked "ptr"). Virtual calls cannot be followed, so after
each stage's walk the vtables its functions reference (constructors do) give
a second wave, marked "virtual": the functions of those vtables and what they
reach. In stages 1 to 3 a function is listed once, in the first stage that
reaches it.

What is printed per stage: every replaced function (bound or MISSING if
--sources is given), every dropped one, and every lifted function that touches
a hardware register or low memory (from hardware_access.py's output), with
the chain of callers that led there.

Confidence: "direct" entries of stages 1 and 2 run unless a branch skips them
(error paths are walked too: OSPanic and friends appear without being reached
on a good boot); "ptr" and "virtual" entries are reachable, not certain, and
their place in the order is a guess.

  boot_path.py cfg.json --symbols symbols.txt --data symbols-data.txt --dol main.dol
               [--hardware hardware.txt] [--sources mkdd/src ...] [--stage LogoApp ...] [-o boot-path.txt]
"""
import argparse
import json
import os
import pathlib
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gcdol  # noqa: E402
import port_data  # noqa: E402
from analysis_output import check_output_paths, publish_outputs  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent


class Shim:
    pass


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("cfg")
    ap.add_argument("--symbols", required=True)
    ap.add_argument("--data", required=True, help="symbols-data.txt: the vtables")
    ap.add_argument("--dol", required=True)
    ap.add_argument("--plan", default=str(ROOT / "data/GM4E01/plan.tsv"))
    ap.add_argument("--build", choices=("GM4E01", "GM4P01"), help="native table build when the plan is outside its normal directory")
    ap.add_argument("--hardware", help="output of hardware_access.py --symbols")
    ap.add_argument("--sources", action="append", default=[])
    ap.add_argument("--stage", action="append", default=[], help="a class whose functions start a further stage")
    ap.add_argument("-o", "--output")
    args = ap.parse_args()
    check_output_paths((args.output,),
                       (args.cfg, args.symbols, args.data, args.dol, args.plan, args.hardware,
                        *(path for folder in args.sources for path in pathlib.Path(folder).glob("*.cpp"))))

    dol = gcdol.Dol(args.dol)
    plan = gcdol.Plan(args.plan)
    with open(args.cfg, encoding="utf-8-sig") as cfg:
        functions = gcdol.cfg_functions(json.load(cfg))
    if not functions:
        raise ValueError("the CFG contains no retail functions")
    index = {f[0]: n for n, f in enumerate(functions)}
    names, by_name = {}, {}
    for a, _, n, _, _, _ in gcdol.read_symbols(args.symbols):
        names.setdefault(a, n)
        by_name.setdefault(n, a)

    bound = {a: fname for a, _, fname, _ in gcdol.native_tables(args.sources, plan=args.plan, build=args.build)}

    hardware = {}
    if args.hardware:
        with open(args.hardware, encoding="utf-8-sig") as listing:
            for line in listing:
                m = re.match(r"^  ([0-9A-F]{8}) \S+ \[.*?\]: (.*)$", line)
                if m:
                    hardware[int(m.group(1), 16)] = m.group(2)

    # edges
    shim = Shim()
    shim.dol, shim.R = dol, functions
    _, r2, r13 = gcdol.small_data_bases(dol)
    refs = port_data.data_references(shim, r2, r13)
    vtables = {}
    for address, size, name, _, _, _ in gcdol.read_symbols(args.data):
        if not name.startswith("__vt__"):
            continue
        span = dol.span(address)
        if span is None or size < 8 or size % 4 or size > span[1]:
            raise ValueError(f"{args.data}: invalid bounds for vtable {name} at {address:08X}")
        vtables[address] = [word for offset in range(8, size, 4) if (word := dol.u32(address + offset)) in index]
    pointers = [list(dict.fromkeys(value for _, value in gcdol.built_addresses(dol, start, end) if value in index))
                for start, end, _ in functions]

    ctors = []
    last_text = max(a + size for a, size, _, text, _ in dol.sections if text)
    for a, size, _, text, _ in dol.sections:
        if not text and a >= last_text:
            for offset in range(0, size - 3, 4):
                entry = dol.u32(a + offset)
                if entry == 0:
                    break
                if entry in index:
                    ctors.append(entry)
            break

    seen = {}
    out = []

    def walk(roots, how, origins=None):
        """Depth-first in call order. Returns the functions visited."""
        visited = []
        stack = [(r, origins.get(r) if origins else None, how) for r in reversed(roots)]
        while stack:
            f, via, kind = stack.pop()
            if f in seen:
                continue
            seen[f] = (via, kind)
            visited.append(f)
            if f not in index or plan.decide(f)[0] not in gcdol.LIFTED_KINDS:
                continue  # a fully replaced function's original body cannot run
            n = index[f]
            nxt = [(c, f, kind) for c in functions[n][2]]
            nxt += [(c, f, "ptr" if kind == "direct" else kind) for c in pointers[n]]
            stack.extend(reversed(nxt))
        return visited

    def chain(f):
        parts = []
        while f is not None and len(parts) < 7:
            parts.append(names.get(f, f"{f:08X}"))
            f = seen[f][0]
        return " <- ".join(parts[1:])

    def report(title, visited):
        rows = []
        for f in visited:
            kind, lib = plan.decide(f)
            how = seen[f][1]
            if kind in gcdol.NATIVE_KINDS:
                state = "" if not args.sources else (f"bound in {bound[f]}" if f in bound else "MISSING")
                if kind == "wrap":
                    state = ("WRAPPED " + state).rstrip()
                rows.append(f"  {how:7s} {f:08X} {names.get(f, '?')} [{lib}] {state}\n            via {chain(f)}")
            elif kind == "drop":
                rows.append(f"  {how:7s} {f:08X} {names.get(f, '?')} DROPPED [{lib}]\n            via {chain(f)}")
            elif f in hardware:
                rows.append(f"  {how:7s} {f:08X} {names.get(f, '?')} touches {hardware[f]}\n            via {chain(f)}")
            elif f not in index:
                rows.append(f"  {how:7s} {f:08X} {names.get(f, '?')} has no CFG body\n            via {chain(f)}")
        out.append(f"== {title}: {len(visited)} functions reached, {len(rows)} to note")
        out.extend(rows)
        out.append("")

    def stage(title, roots):
        visited = walk(roots, "direct")
        report(title, visited)
        wave = visited
        for n in (1, 2):
            origins = {}
            for f in wave:
                if f not in index or plan.decide(f)[0] not in gcdol.LIFTED_KINDS:
                    continue
                for a in sorted(refs[index[f]]):
                    for target in vtables.get(a, ()):
                        if target not in seen:
                            origins.setdefault(target, f)
            if not origins:
                break
            wave = walk(origins, "virtual", origins)
            report(f"{title}: virtual functions of the classes built there (wave {n})", wave)

    out.append("# Boot path, static (tools/analysis/boot_path.py). direct = by direct calls from the stage's roots;")
    out.append("# ptr = through a function address built on the way (thread entries, callbacks); virtual = through")
    out.append("# the vtables of classes constructed on the way. Each function is listed once, where first reached.")
    out.append("")
    stage("1. static constructors (__init_user)", ctors)
    for title, name in (("2. System::init (main's first call: before the first frame)", "init__6SystemFv"),
                        ("3. System::run (the frame loop)", "run__6SystemFv")):
        if name not in by_name:
            raise SystemExit(f"{name} is not in the symbols")
        if by_name[name] not in index:
            raise SystemExit(f"{name} is not in the control-flow graph")
        stage(title, [by_name[name]])
    for n, cls in enumerate(args.stage, 4):
        tag = f"__{len(cls)}{cls}F"
        roots = sorted(a for a, nm in names.items() if a in index and (tag in nm or nm.endswith(f"__{len(cls)}{cls}")))
        if not roots:
            raise SystemExit(f"class {cls} has no functions in the control-flow graph")
        # on its own: these were reached above through some vtable, but this is the class's share
        seen.clear()
        stage(f"{n}. class {cls}, from its own functions (listed again if listed above)", roots)
    text = "\n".join(out) + "\n"
    if args.output:
        publish_outputs([(pathlib.Path(args.output), text)])
        print("\n".join(line for line in out if line.startswith("==")))
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f"boot_path: {error}")
