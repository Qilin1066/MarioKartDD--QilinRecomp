#!/usr/bin/env python3
"""What GM4P01's (Europe) SDK has in the ranges the runtime replaces, and what answers each function.

A function there has a native, or its first call from lifted code ends the game. No European
main.dol is at hand to look for such calls, so every function that symbols.yml (third_party/mkdd)
names in a replaced or dropped range and that no native answers is in data/GM4P01/no-native.tsv,
with the same function of GM4E01's. With GM4E01's main.dol this checks that none of those is
called, jumped to or pointed at from lifted code there; what only the European game's own code
calls can't be seen from here.

  region_natives.py --us-dol main.dol           check the list and write nothing
  region_natives.py --us-dol main.dol --write   write the list once every entry holds

tools/tests/build_places_test.py checks, without a disc, that the list and the natives together
name every such function, and that the two SDKs differ by the known functions only.
"""
import argparse
import pathlib
import re
import sys

import derive_build
import gcdol

ROOT = pathlib.Path(__file__).resolve().parents[2]
SYMBOLS = ROOT / "third_party" / "mkdd" / "Release_eu" / "symbols.yml"
LIST = ROOT / "data" / "GM4P01" / "no-native.tsv"
SOURCES = [str(ROOT / "mkdd" / "src")]
NOT_LIFTED = {"replace", "drop"}
# The SDK functions only one of the two builds has, and their sizes.
NTSC_SIZES = {"VIGetDTVStatus": 0x3C}
PAL_SIZES = {"OSGetLanguage": 0x6C}


def plans():
    return tuple(gcdol.Plan(ROOT / "data" / build / "plan.tsv") for build in ("GM4E01", "GM4P01"))


def replaced_functions(plan):
    """{address: name} of what symbols.yml names in the ranges that aren't lifted."""
    return {a: n for n, a in derive_build.read_eu(SYMBOLS).items() if a < 0x802D8000 and plan.decide(a)[0] in NOT_LIFTED}


def unanswered(plan):
    """{address: name} of those no native answers."""
    bound = {a for a, *_ in gcdol.native_tables(SOURCES, build="GM4P01")}
    return {a: n for a, n in replaced_functions(plan).items() if a not in bound}


def read_list():
    """{address: (name, GM4E01's address)}"""
    out = {}
    for number, line in enumerate(LIST.read_text(encoding="utf-8").splitlines(), 1):
        if not line or line.startswith("#"):
            continue
        m = re.fullmatch(r"([0-9A-F]{8})\t(\S+)\t([0-9A-F]{8})", line)
        if not m or int(m[1], 16) in out:
            raise ValueError(f"{LIST}:{number}: expected a GM4P01 address of its own, a name and a GM4E01 address")
        out[int(m[1], 16)] = m[2], int(m[3], 16)
    return out


def anchors(us_plan, eu_plan):
    """[(GM4P01 address, shift from GM4E01)] of the functions both descriptions place in the ranges that aren't lifted."""
    us, eu = gcdol.build_places("kGm4e01Places"), gcdol.build_places("kGm4p01Places")
    out = []
    for name, a in us.items():
        b = eu.get(derive_build.PAL_RENAMES.get(name, name))
        if b and us_plan.decide(a)[0] in NOT_LIFTED and eu_plan.decide(b)[0] in NOT_LIFTED:
            out.append((b, b - a))
    return sorted(out)


def shift_changes(rows, eu_plan):
    """The changes of shift from one of the SDK's functions to the next: what one region's SDK has more."""
    sdk = [s for a, s in rows if eu_plan.decide(a)[1].startswith("dolphin/")]
    return [b - a for a, b in zip(sdk, sdk[1:]) if a != b]


def usa_address(a, rows):
    """Where GM4E01 has GM4P01's function at `a`: by the function before it, and past what only GM4E01 has."""
    below = [r for r in rows if r[0] <= a]
    shift = below[-1][1] if below else rows[0][1]
    for name, size in NTSC_SIZES.items():
        only = gcdol.build_places("kGm4e01Places")[name]
        if a - shift >= only and (not below or below[-1][0] - shift < only):
            shift -= size
    return a - shift


def lifted_references(dol, plan):
    """{target: where from} of the calls, jumps and addresses in lifted code, and of the words in data."""
    out = {}
    for start, size, _, text, _ in dol.sections:
        if not text:
            continue
        for pc in range(start, start + size - 3, 4):
            word = dol.u32(pc)
            if word >> 26 == 18 and plan.decide(pc)[0] not in NOT_LIFTED:
                offset = (word & 0x03FFFFFC) - ((word & 0x02000000) << 1)
                out.setdefault((0 if word & 2 else pc) + offset, pc)
        for pc, value in gcdol.built_addresses(dol, start, start + size):
            if plan.decide(pc)[0] not in NOT_LIFTED:
                out.setdefault(value, pc)
    for a, value in dol.data_words():
        out.setdefault(value, a)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--us-dol", required=True, help="GM4E01's main.dol")
    ap.add_argument("--write", action="store_true", help="write data/GM4P01/no-native.tsv")
    args = ap.parse_args()
    us_plan, eu_plan = plans()
    rows, references = anchors(us_plan, eu_plan), lifted_references(gcdol.Dol(args.us_dol), us_plan)
    problems, lines = [], []
    for a, name in sorted(unanswered(eu_plan).items()):
        if name in PAL_SIZES:
            problems.append(f"{a:08X} {name}: only the European SDK has it, and it has no native")
            continue
        u = usa_address(a, rows)
        if us_plan.decide(u)[0] != eu_plan.decide(a)[0]:
            problems.append(f"{a:08X} {name}: GM4E01's plan differs at {u:08X}")
        if u in references:
            problems.append(f"{a:08X} {name}: GM4E01's lifted code or data at {references[u]:08X} refers to it ({u:08X})")
        lines.append(f"{a:08X}\t{name}\t{u:08X}\n")
    for p in problems:
        print("region_natives:", p, file=sys.stderr)
    text = ("# GM4P01's functions in replaced and dropped ranges that no native answers (tools/analysis/region_natives.py).\n"
            "# GM4E01 has each at the address given, where no lifted code or data refers to it: the SDK's own, for its own.\n"
            "# GM4P01\tname\tGM4E01\n" + "".join(lines))
    if args.write and not problems:
        LIST.write_text(text, encoding="utf-8", newline="\n")
    differs = not LIST.exists() or LIST.read_text(encoding="utf-8") != text
    print(f"region_natives: {len(lines)} functions without a native, {len(problems)} of them a problem{'; the list differs' if differs else ''}")
    return 1 if problems or differs else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError) as error:
        sys.exit(f"region_natives: {error}")
