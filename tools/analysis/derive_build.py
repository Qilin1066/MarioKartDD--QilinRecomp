#!/usr/bin/env python3
"""Derive GM4P01's (Europe) build description from GM4E01's and the decomp.

GM4E01's places (recomp/src/builds.cpp) are by name; doldecomp/mkdd's
config/Release_eu/symbols.yml (CC0; marked "doesn't work yet" there: written
by hand) gives the PAL build's address for many of the same names. For each
place:

  - named in symbols.yml: that address, and whether it agrees with the shift
    of the nearest named neighbours on both sides (USA address -> PAL address,
    from every name both lists have);
  - not named there: the USA address moved by the neighbours' shift, when the
    neighbours on both sides agree; otherwise it is left out and reported.

A place's comment says which. Nothing here has been checked against a PAL
main.dol: verify_build (builds.hpp) does that before a PAL lift or run.

The plan (data/GM4P01/plan.tsv) is GM4E01's with each boundary moved the same
way, by the name of the function that starts there (the ported symbols), and
the SDK's NTSC-only functions renamed (OSGet/SetProgressiveMode are
OSGet/SetEuRgb60Mode in the PAL build).

  derive_build.py --us-symbols work/symbols.txt --us-data work/symbols-data.txt \\
      --eu-symbols <decomp>/config/Release_eu/symbols.yml \\
      --eu-dol <decomp>/config/Release_eu/dol.yml --commit <decomp commit>

writes recomp/src/builds_gm4p01.inc and data/GM4P01/plan.tsv (--check: only
compares them with what is there).
"""
import argparse
import bisect
import os
from pathlib import Path
import re
import sys

from analysis_output import publish_outputs
import gcdol

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# The PAL SDK's names for NTSC-only functions at the same place.
PAL_RENAMES = {"OSGetProgressiveMode": "OSGetEuRgb60Mode", "OSSetProgressiveMode": "OSSetEuRgb60Mode"}
# NTSC-only functions the PAL build hasn't: VIGetDTVStatus (0x3C bytes, exactly what VI is
# shorter by: every VI function after it is 0x3C lower).
# The USA progressive-scan shortcut also reads gGamePad1P from its LogoApp::calc.
# The PAL calculation does not reference that object and keeps its own 50/60 Hz dialog.
NTSC_ONLY = {"VIGetDTVStatus", "gGamePad1P"}
# PAL-only functions of the SDK, which GM4E01 has no place for (region_natives.py looks for more).
PAL_ONLY = ("OSGetLanguage",)


def linker_places(dol_yml):
    """The linker's values: r13 and r2 from the decomp's dol.yml; the stack and the arena from
    the end of .sbss2, assumed moved as r2 is (the small data ends the image in both builds)."""
    text = Path(dol_yml).read_text(encoding="utf-8-sig")
    values = []
    for name in ("r13", "r2"):
        rows = re.findall(rf"^{name}:[ \t]*([^\n]*)", text, re.M)
        if len(rows) != 1:
            raise ValueError(f"{dol_yml}: expected one {name} entry")
        value = re.fullmatch(r"0x([0-9a-fA-F]{1,8})[ \t]*(?:#.*)?", rows[0])
        if not value:
            raise ValueError(f"{dol_yml}: expected a 32-bit hexadecimal value for {name}")
        values.append(int(value[1], 16))
    return tuple(values)


def linker_rows(places, r13, r2):
    us = {n: a for n, a, _, _ in places}
    required = ("_SDA_BASE_", "_SDA2_BASE_", "_stack_end", "_stack_addr", "__ArenaLo")
    missing = ", ".join(name for name in required if name not in us)
    if missing:
        raise ValueError(f"the source build is missing linker places: {missing}")
    shift = r2 - us["_SDA2_BASE_"]
    stack_end = us["_stack_end"] + shift
    stack_addr = (stack_end + 0x10000 + 7) & ~7  # the linker script: 64 KB above, 8-aligned
    arena_lo = (stack_addr + 0x2000 + 31) & ~31  # the debugger's 8 KB stack above, 32-aligned
    # (GM4E01's values follow the same rules: 803D22F4 -> 803E22F8 -> 803E4300.)
    if ((us["_stack_end"] + 0x10000 + 7) & ~7) != us["_stack_addr"]:
        raise ValueError("the source stack bounds do not match the linker layout")
    if ((us["_stack_addr"] + 0x2000 + 31) & ~31) != us["__ArenaLo"]:
        raise ValueError("the source arena does not match the linker layout")
    if not 0 <= stack_end <= stack_addr <= arena_lo <= 0xFFFFFFFF:
        raise ValueError("the derived stack or arena exceeds the 32-bit address space")
    return {
        "_SDA_BASE_": (r13, "dol.yml's r13"),
        "_SDA2_BASE_": (r2, "dol.yml's r2"),
        "_stack_end": (stack_end, f"GM4E01 {sign(shift)}, as r2 (the end of .sbss2)"),
        "_stack_addr": (stack_addr, "_stack_end + 64 KB, 8-aligned, as the linker places it"),
        "__ArenaLo": (arena_lo, "_stack_addr + the debugger's 8 KB, 32-aligned"),
    }


def read_us(paths):
    out = {}
    for path in paths:
        for address, _, name, _, _, _ in gcdol.read_symbols(path):
            out.setdefault(name, address)
    return out


def read_eu(path):
    out = {}
    with open(path, encoding="utf-8-sig") as f:
        for number, line in enumerate(f, 1):
            m = re.match(r"\s*0x([0-9a-fA-F]{1,8}):[ \t]*([^\s#]+)", line)
            if m:
                out.setdefault(m.group(2), int(m.group(1), 16))
            elif line.lstrip().startswith("0x"):
                raise ValueError(f"{path}:{number}: expected a PAL symbol and a 32-bit hexadecimal address")
    return out


def read_places(path):
    """GM4E01's places from builds.cpp: (name, address, code, witness, line)."""
    text = Path(path).read_text(encoding="utf-8-sig")
    body = re.search(r"constexpr Place kGm4e01Places\[\]\s*=\s*\{(.*?)\n\};", text, re.S)
    if not body:
        raise ValueError(f"{path}: could not find the GM4E01 place table")
    places = []
    row = re.compile(r'\{"([^"]+)",\s*0x([0-9a-fA-F]{8})u,\s*(true|false)(?:,\s*"([^"]*)")?\},?(?:\s*//.*)?')
    for number, line in enumerate(body[1].splitlines(), text.count("\n", 0, body.start(1)) + 1):
        line = line.strip()
        if not line or line.startswith("//"):
            continue
        if not (m := row.fullmatch(line)):
            raise ValueError(f"{path}:{number}: invalid GM4E01 place row")
        places.append((m[1], int(m[2], 16), m[3] == "true", m[4]))
    if not places:
        raise ValueError(f"{path}: the GM4E01 place table is empty")
    return places


class Shifts:
    """USA -> PAL shifts from the names both builds have, code and data apart."""

    def __init__(self, us, eu):
        pairs = sorted((us[n], eu[n] - us[n]) for n in eu if n in us)
        # A named pair counts only in a run of at least two with the same shift: symbols.yml is
        # written by hand, and a lone shift is more likely a misnamed symbol than a change in the
        # code. (Its JKRAssertHeap names at 8001738C still make short runs: the plan's boundary
        # there, 800173DC, lies between two lifted ranges, so either way the code is lifted.)
        keep, i = [], 0
        while i < len(pairs):
            j = i
            while j < len(pairs) and pairs[j][1] == pairs[i][1]:
                j += 1
            if j - i >= 2:
                keep += pairs[i:j]
            i = j
        self.addr = [a for a, _ in keep]
        self.shift = [s for _, s in keep]

    def around(self, a):
        i = bisect.bisect_left(self.addr, a)
        below = self.shift[i - 1] if i > 0 else None
        if i < len(self.addr) and self.addr[i] == a:
            return self.shift[i], self.shift[i]
        above = self.shift[i] if i < len(self.addr) else None
        return below, above


def sign(s):
    return f"+0x{s:X}" if s >= 0 else f"-0x{-s:X}"


def derive(places, us, eu, shifts, linker):
    rows, problems = [], []
    for name, a, code, witness in places:
        if name in NTSC_ONLY:
            continue
        if name in linker:
            rows.append((name, linker[name][0], code, witness, linker[name][1]))
            continue
        pal_name = PAL_RENAMES.get(name, name)
        below, above = shifts.around(a)
        neighbours = below if below == above else None
        if pal_name in eu:
            pal = eu[pal_name]
            s = pal - a
            if neighbours is None:
                note = f"symbols.yml ({sign(s)}; neighbours {sign(below or 0)} / {sign(above or 0)})"
            elif s == neighbours:
                note = f"symbols.yml ({sign(s)}, as its neighbours)"
            else:
                note = f"symbols.yml ({sign(s)}; neighbours {sign(neighbours)})"
        elif neighbours is not None:
            pal = a + neighbours
            note = f"GM4E01 {sign(neighbours)}, its neighbours' shift"
        else:
            problems.append(f"{name}: not in symbols.yml, and its neighbours disagree ({below} / {above})")
            continue
        if not 0 <= pal <= 0xFFFFFFFF:
            problems.append(f"{name}: its derived PAL address falls outside the 32-bit address space")
            continue
        rows.append((pal_name, pal, code, witness, note))
    for name in PAL_ONLY:
        if name in eu:
            rows.append((name, eu[name], True, None, "symbols.yml (the PAL SDK's own)"))
        else:
            problems.append(f"{name}: not in symbols.yml")
    return rows, problems


def write_inc(rows, commit):
    out = [
        "// Generated by tools/analysis/derive_build.py: do not edit by hand.",
        "// GM4P01 rev 0 (Europe), unchecked: GM4E01's places (above), each moved to the PAL build by",
        "// doldecomp/mkdd's config/Release_eu/symbols.yml (CC0, \"doesn't work yet\" there) at",
        f"// {commit}, or by the shift of its named neighbours. Never",
        "// checked against a PAL main.dol: verify_build does that before a lift or a run.",
        "constexpr Place kGm4p01Places[] = {",
    ]
    for name, pal, code, witness, note in rows:
        w = f', "{witness}"' if witness else ""
        out.append(f'    {{"{name}", 0x{pal:08X}u, {"true" if code else "false"}{w}}},  // {note}')
    out += [
        "};",
        "// .init is the same in both builds (symbols.yml: memset, __fill_mem and memcpy where GM4E01",
        "// has them); the digests are GM4E01's, assumed: a routine whose bytes differ is lifted plainly.",
        "constexpr MemoryRoutine kGm4p01Memory[] = {",
        '    {0x80003540u, 0x50, "2ae30d938e412adf2364d7d2c9768f1b36c4b0bcefaf934345ec62b428b2a046", "try_native_memcpy_2007"},',
        '    {0x80003488u, 0xB8, "d1f1a1fe917b2c7bb44a8a2f9e7aaccd8c0cd1849e5fb616f027fb22bb86ae12", "try_native_fill_mem"},',
        '    // PSMTXConcat and J3DPSMtxArrayConcat: symbols.yml has the first, both lie where GM4E01 has them; their (0, 1) by',
        "    // dol_slices.yml's .sdata. The digests are GM4E01's bytes with that address in them, so one that agrees proves it.",
        '    {0x800A9774u, 0xCC, "ac063ef705ba1a5aa8843dda75ff5e807a305508795c233f3243f597c8674fc9", "try_native_mtx_concat<>(c, 0x803D3390u)", "qilin/rt/native_math.hpp"},',
        '    {0x8004F890u, 0xDC, "655355b5e1bb68733bbcf90c6f33113a04a696f2cdf12dc912fd7bcd888ed551", "try_native_mtx_array_concat<>(c, 0x803D32B0u)", "qilin/rt/native_math.hpp"},',
        "};",
        "",
    ]
    return "\n".join(out)


def derive_plan(plan_path, us_funcs, eu, shifts):
    by_addr = {}
    for n, a in us_funcs.items():
        by_addr.setdefault(a, n)
    out, problems = [], []
    source = Path(plan_path).read_text(encoding="utf-8-sig").splitlines(keepends=True)
    rows = gcdol.Plan.parse_rows(source, plan_path)
    if not rows:
        raise ValueError(f"{plan_path}: the source plan has no ranges")
    ranges = iter(rows)
    for line in source:
        if line.startswith("#") or line == "\n":
            out.append(line.replace("GM4E01", "GM4P01") if line.startswith("#") else line)
            continue
        start, end, kind, label = next(ranges)
        moved = []
        for a in (start, end):
            name = by_addr.get(a)
            name = PAL_RENAMES.get(name, name)
            below, above = shifts.around(a)
            if name in eu:
                moved.append(eu[name])
                if below is not None and below == above and eu[name] - a != below:
                    problems.append(f"plan boundary {a:08X} ({name}): symbols.yml {sign(eu[name] - a)}, neighbours {sign(below)}")
            elif below == above and below is not None:
                moved.append(a + below)
            else:
                # Use the nearest preceding shift at a gap, or the next known shift at the start.
                shift = below if below is not None else above
                if shift is None:
                    raise ValueError(f"{plan_path}: no PAL address or neighbour for plan boundary {a:08X}")
                moved.append(a + shift)
                problems.append(f"plan boundary {a:08X} ({name or 'unnamed'}): neighbours disagree, took {sign(shift)}")
        if label.startswith("game: LogoApp::calc"):
            label = "game: LogoApp::calc (original PAL 50/60 Hz prompt)"
        out.append(f"{moved[0]:08X}\t{moved[1]:08X}\t{kind}\t{label}\n")
    out.insert(1, "# GM4P01 (Europe), unchecked: GM4E01's plan moved by tools/analysis/derive_build.py.\n")
    gcdol.Plan.parse_rows(out, "derived GM4P01 plan")
    return "".join(out), problems


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--us-symbols", required=True, help="GM4E01's ported function symbols (port_symbols.py)")
    ap.add_argument("--us-data", required=True, help="GM4E01's ported data symbols (port_data.py)")
    ap.add_argument("--eu-symbols", required=True, help="doldecomp/mkdd config/Release_eu/symbols.yml")
    ap.add_argument("--eu-dol", required=True, help="doldecomp/mkdd config/Release_eu/dol.yml (r13, r2)")
    ap.add_argument("--commit", required=True, help="the decomp commit symbols.yml was read at")
    ap.add_argument("--check", action="store_true", help="compare with the files there, write nothing")
    a = ap.parse_args()
    if not re.fullmatch(r"[0-9a-fA-F]{7,64}", a.commit):
        ap.error("--commit must be a hexadecimal revision")

    us_funcs = read_us([a.us_symbols])
    us = read_us([a.us_symbols, a.us_data])
    eu = read_eu(a.eu_symbols)
    shifts = Shifts(us, eu)
    places = read_places(os.path.join(ROOT, "recomp", "src", "builds.cpp"))
    r13, r2 = linker_places(a.eu_dol)
    rows, problems = derive(places, us, eu, shifts, linker_rows(places, r13, r2))
    inc = write_inc(rows, a.commit)
    plan, plan_problems = derive_plan(os.path.join(ROOT, "data", "GM4E01", "plan.tsv"), us_funcs, eu, shifts)
    for p in problems + plan_problems:
        print("derive_build:", p, file=sys.stderr)
    targets = [(Path(ROOT, "recomp", "src", "builds_gm4p01.inc"), inc),
               (Path(ROOT, "data", "GM4P01", "plan.tsv"), plan)]
    differ = False
    if a.check:
        for path, text in targets:
            old = path.read_text(encoding="utf-8") if path.exists() else ""
            if old != text:
                print(f"derive_build: {os.path.relpath(path, ROOT)} differs", file=sys.stderr)
                differ = True
    elif not problems:
        publish_outputs(targets)
    print(f"derive_build: {len(rows)} of {len(places)} places ({len(NTSC_ONLY)} NTSC-only), {len(problems)} left out")
    return 1 if differ or problems else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError) as error:
        sys.exit(f"derive_build: {error}")
