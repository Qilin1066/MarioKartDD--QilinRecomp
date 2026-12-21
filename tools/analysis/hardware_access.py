#!/usr/bin/env python3
"""Where Mario Kart: Double Dash!!'s code touches the hardware directly, library by library.

For every load and store (and `dcbz`, `dcbz_l`), the base register's value is
traced back on the straight line through the function: `lis`, `addi`, `ori`,
register copies, and loads of a pointer variable (small data via r2/r13, or
an absolute `lis`/`lwz`) whose initial value is in the DOL. If the address
is known, it's classified (GameCube memory map):

  cp       0xCC000000: command processor      pe    0xCC001000: pixel engine
  vi       0xCC002000: video interface        pi    0xCC003000: processor interface (interrupts, FIFO)
  mi       0xCC004000: memory interface       dsp   0xCC005000: DSP mailboxes, ARAM, audio DMA
  dvd      0xCC006000: disc interface         si    0xCC006400: serial interface (controllers)
  exi      0xCC006800: EXI (cards, RTC, BBA)  ai    0xCC006C00: audio streaming interface
  wgpipe   0xCC008000: the GX write-gather pipe (the command FIFO)
  mem-unc  0xC0000000-0xC17FFFFF: main memory through its uncached mirror
  locked   0xE0000000-0xE0003FFF: the locked cache (a scratchpad in L1)
  lowmem   0x80000000-0x800030FF: the OS globals and boot information in low memory

The trace doesn't follow branches back into loops or values passed in from a
caller, so it finds addresses a function builds itself. A pointer the game
gets at run time (OSPhysicalToUncached, a FIFO base from GXInit) isn't seen
here: the runtime catches those, as every mirror and register access traps
during bring-up (docs/roadmap-and-design-targets.md).

Usage:
  hardware_access.py --qilin build/qilin --dol main.dol [--plan data/GM4E01/plan.tsv]
                     [--symbols work/symbols.txt] [--cfg cfg.json] [--list]
"""
import argparse
import collections
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gcdol  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CLASSES = [
    ("wgpipe", 0xCC008000, 0xCC008040),
    ("cp", 0xCC000000, 0xCC001000),
    ("pe", 0xCC001000, 0xCC002000),
    ("vi", 0xCC002000, 0xCC003000),
    ("pi", 0xCC003000, 0xCC004000),
    ("mi", 0xCC004000, 0xCC005000),
    ("dsp", 0xCC005000, 0xCC006000),
    ("dvd", 0xCC006000, 0xCC006400),
    ("si", 0xCC006400, 0xCC006800),
    ("exi", 0xCC006800, 0xCC006C00),
    ("ai", 0xCC006C00, 0xCC007000),
    ("mem-unc", 0xC0000000, 0xC1800000),
    ("locked", 0xE0000000, 0xE0004000),
    ("lowmem", 0x80000000, 0x80003100),
]
REGISTERS = ("wgpipe", "cp", "pe", "vi", "pi", "mi", "dsp", "dvd", "si", "exi", "ai")
MEMOP = re.compile(r"^(?:(?:l|st)(?:b|h|w|f|mw|sw)\w*\.?|psq_(?:l|st)\w*)$")
DISP = re.compile(r"([+-]?(?:0[xX][0-9A-Fa-f]+|\d+))\((r\d+|0)\)")
CACHE = {"dcbz", "dcbz_l", "dcbf", "dcbst", "dcbi", "icbi"}
VOLATILE = {0} | set(range(3, 13))


def classify(a):
    for name, lo, hi in CLASSES:
        if lo <= a < hi:
            return name
    return None


def reg(t):
    if 2 <= len(t) <= 3 and t[0] == "r" and t[1:].isascii() and t[1:].isdigit():
        register = int(t[1:])
        if register < 32:
            return register
    return None


def integer(t):
    return int(t, 16 if t.lstrip("+-").lower().startswith("0x") else 10)


NO_DEST = ("cmp", "cmpi", "cmpl", "cmpli", "tw", "twi", "mtspr", "mtcrf", "mtmsr", "mtsr", "mtsrin", "mtfsf",
           "mtfsfi", "mtfsb0", "mtfsb1", "sync", "isync", "eieio", "rfi", "sc", "fcmpo", "fcmpu", "ps_cmpo0",
           "ps_cmpo1", "ps_cmpu0", "ps_cmpu1", "mcrf", "mcrfs", "mcrxr", "tlbie", "tlbsync")


def operands(text):
    parts = text.split(None, 1)
    return [word.strip() for word in parts[1].split(",")] if len(parts) == 2 else []


def updated_base(m, ops):
    if not m.endswith(("u", "ux")) or len(ops) < 2 or not MEMOP.fullmatch(m):
        return None
    operand = DISP.fullmatch(ops[1])
    return reg(operand[2] if operand else ops[1])


def gpr_writes(m, text, ops=None):
    """GPRs an instruction may write, from its text (objdump prints the destination first)."""
    if ops is None:
        ops = operands(text)
    if m.startswith(("b", "dcb", "icb")) or m in NO_DEST or not ops:
        return set()
    base = updated_base(m, ops)
    out = {base} if base is not None else set()
    if m.startswith(("st", "psq_st")):  # stores write only the base of the update forms
        return out
    if m == "lmw":
        first = reg(ops[0])
        return set(range(first, 32)) if first is not None else out
    if m in ("lswi", "lswx"):
        return set(range(32))
    if reg(ops[0]) is not None:
        out.add(reg(ops[0]))
    return out


class Tracer:
    def __init__(self, insns, dol, r2, r13):
        self.insns = insns
        self.dol = dol
        self.r2, self.r13 = r2, r13

    def address(self, mnemonic, ops, pc, start, depth=0):
        def value(token):
            return 0 if token == "0" else self.value(reg(token), pc, start, depth)

        args = ops if mnemonic in CACHE else ops[1:]
        if not args:
            return None
        displacement = DISP.fullmatch(args[0])
        if displacement:
            offset, token = displacement.groups()
            base = value(token)
            return None if base is None else (base + integer(offset)) & 0xFFFFFFFF
        if mnemonic in ("lswi", "stswi"):
            return value(args[0])
        if len(args) >= 2:
            left = value(args[0])
            if left is not None:
                right = value(args[1])
                if right is not None:
                    return (left + right) & 0xFFFFFFFF
        return None

    def value(self, r, before, start, depth=0):
        """The constant in GPR r just before `before`, walking back on the straight line to `start`."""
        if depth > 8 or r is None:
            return None
        p = before
        while p > start:
            p -= 4
            instruction = self.insns.get(p)
            if instruction is None:
                return None
            _, m, text = instruction
            ops = operands(text)
            if m in ("rfi", "b", "ba") or (m in ("bclr", "bcctr", "bc", "bca") and ops and integer(ops[0]) & 20 == 20):
                return None  # code above can't fall through to here
            if m in ("bl", "bclrl", "bcctrl", "bla", "bcl", "bcla"):
                if r in VOLATILE:
                    return None  # a call may change it
                continue
            if r not in gpr_writes(m, text, ops):
                continue
            if r == updated_base(m, ops):
                return self.address(m, ops, p, start, depth + 1)
            if m == "addis":
                hi = (integer(ops[2]) & 0xFFFF) << 16
                if ops[1] == "0":
                    return hi
                base = self.value(reg(ops[1]), p, start, depth + 1)
                return None if base is None else (base + hi) & 0xFFFFFFFF
            if m == "addi":
                lo = integer(ops[2])
                if ops[1] == "0":
                    return lo & 0xFFFFFFFF
                rb = reg(ops[1])
                base = self.value(rb, p, start, depth + 1)
                return None if base is None else (base + lo) & 0xFFFFFFFF
            if m in ("ori", "oris"):
                base = self.value(reg(ops[1]), p, start, depth + 1)
                immediate = (integer(ops[2]) & 0xFFFF) << (16 if m == "oris" else 0)
                return None if base is None else base | immediate
            if m == "or" and len(ops) == 3 and ops[1] == ops[2]:  # mr
                return self.value(reg(ops[1]), p, start, depth + 1)
            if m in ("lwz", "lwzu", "lwzx", "lwzux"):  # a pointer variable with an initial value
                addr = self.address(m, ops, p, start, depth + 1)
                return None if addr is None else self.dol.u32(addr)
            return None
        return self.r2 if r == 2 else self.r13 if r == 13 else None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--qilin", required=True)
    ap.add_argument("--dol", required=True)
    ap.add_argument("--plan", default=os.path.join(ROOT, "data", "GM4E01", "plan.tsv"))
    ap.add_argument("--symbols", help="symbols.txt (port_symbols.py): name the functions")
    ap.add_argument("--cfg", help="an existing `qilin cfg --json` of the DOL")
    ap.add_argument("--list", action="store_true", help="list every access found in lifted code")
    args = ap.parse_args()

    dol = gcdol.Dol(args.dol)
    insns = gcdol.parse_insns(gcdol.run_qilin(args.qilin, args.dol, "insns"))
    funcs = gcdol.cfg_functions(gcdol.run_qilin(args.qilin, args.dol, "cfg", args.cfg))
    plan = gcdol.Plan(args.plan)
    names = {a: n for a, _, n, _, _, _ in gcdol.read_symbols(args.symbols)} if args.symbols else {}
    _, r2, r13 = gcdol.small_data_bases(dol)
    tracer = Tracer(insns, dol, r2, r13)

    per_lib = collections.defaultdict(collections.Counter)
    funcs_lib = collections.defaultdict(lambda: collections.defaultdict(set))
    order = []
    found = []
    for s, e, _ in funcs:
        kind, lib = plan.decide(s)
        group = (lib, kind)
        if group not in per_lib:
            order.append(group)
            per_lib[group] = collections.Counter()
        for a in range(s, e, 4):
            _, m, text = insns.get(a, (0, "", ""))
            if m not in CACHE and not MEMOP.fullmatch(m):
                continue
            addr = tracer.address(m, operands(text), a, s)
            if addr is None:
                continue
            cls = classify(addr)
            if not cls:
                continue
            per_lib[group][cls] += 1
            funcs_lib[group][cls].add(s)
            if kind in gcdol.LIFTED_KINDS:
                found.append((a, s, lib, cls, addr, text))

    used = [c[0] for c in CLASSES if any(per_lib[group][c[0]] for group in order)]
    print("| " + " | ".join(["Library", "Plan", *used]) + " |")
    print("|---|---|" + "---|" * len(used))
    for group in order:
        lib, kind = group
        if not per_lib[group]:
            continue
        cells = [f"{per_lib[group][c]} ({len(funcs_lib[group][c])})" if per_lib[group][c] else "" for c in used]
        print("| " + " | ".join([lib.replace("|", "\\|"), kind, *cells]) + " |")
    print()
    print("Cells: accesses (functions).")
    print(f"Accesses in lifted code: {len(found)} in {len({f[1] for f in found})} functions")
    by_func = collections.defaultdict(list)
    for f in found:
        by_func[f[1]].append(f)
    for s in sorted(by_func):
        hits = by_func[s]
        what = collections.Counter(h[3] for h in hits)
        span = sorted({h[4] for h in hits})
        print(f"  {s:08X} {names.get(s, '?')} [{hits[0][2]}]: "
              + ", ".join(f"{c} x{n}" for c, n in what.items())
              + f" ({span[0]:08X}" + (f"..{span[-1]:08X})" if len(span) > 1 else ")"))
        if args.list:
            for a, _, _, cls, addr, text in hits:
                print(f"      {a:08X} {cls} {addr:08X}: {text}")
    # Data words holding a hardware register address: pointer variables such as the SDK's
    # __VIRegs. (Mirror addresses aren't counted: floats like -2.0 fall in those ranges.)
    ptrs = [(a, v) for a, v in dol.data_words() if classify(v) in REGISTERS]
    print(f"Data words holding a hardware register address: {len(ptrs)}")
    for a, v in ptrs:
        print(f"  {a:08X} = {v:08X} ({classify(v)})")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f"hardware_access: {error}")
