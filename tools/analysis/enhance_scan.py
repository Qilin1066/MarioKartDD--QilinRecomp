#!/usr/bin/env python3
"""Questions docs/enhancements.md asks of the game's code, answered from a listing.

Inputs (none of them belong in the repository):
  --dol      the game's main.dol (for its data sections)
  --insns    `qilin insns main.dol -o listing.txt` (one "address word mnemonic operands" per line)
  --symbols  "ADDRESS SIZE NAME ..." per line (work/symbols.txt), optional

Commands:
  fn NAME|ADDR ...         a function's listing, calls named, small-data operands resolved
  callers NAME|ADDR ...    every bl to it and the function it's in
  refs ADDR[-END] ...      instructions that address the range: r2/r13-relative, or through an
                           addis/addi pair followed within the function (displacements included)
  floats VALUE[~TOL] ...   float and double constants in the data sections near VALUE, with refs
  words ADDR N             N data words as hex, float and integer
  field OFFSET BASE        loads and stores at OFFSET(rX) where rX was loaded from the small-data
                           word BASE (a singleton's pointer) at most 12 instructions before

The register tracking is linear and per function (a register keeps what addis/addi/ori gave it
until it's written again or a call clobbers r0, r3-r12): enough for compiler-made address pairs,
not a data-flow analysis. A reference it reports is real; it can miss ones made through pointers.
"""
import argparse
import ast
import bisect
from functools import cached_property
import math
import operator
import re
import struct
import sys

import gcdol

LINE = re.compile(r'^([0-9a-fA-F]{8})\s+([0-9a-fA-F]{8})\s+(\S+)\s*(.*)$')
MEM = re.compile(r'^(?:[rf]?\d+),\s*(-?\d+)\(r?(\d+)\)$')
CALLS = {'bl', 'bla', 'bcl', 'bcla', 'bctrl', 'bcctrl', 'blrl', 'bclrl'}
VOLATILE = (0, *range(3, 13))
MEM_UPDATE = {'lwzu', 'lbzu', 'lhzu', 'lhau', 'stwu', 'stbu', 'sthu', 'lfsu', 'lfdu', 'stfsu', 'stfdu', 'psq_lu', 'psq_stu'}
INTEGER_LOAD = {'lwz', 'lwzu', 'lbz', 'lbzu', 'lhz', 'lhzu', 'lha', 'lhau'}


class Dol(gcdol.Dol):
    def read(self, addr, n=4):
        return self.bytes(addr, n)

    @cached_property
    def bases(self):
        _, r2, r13 = gcdol.small_data_bases(self)
        return {2: r2, 13: r13}


class Symbols:
    def __init__(self, path):
        self.list = []
        if path:
            with open(path, encoding='utf-8-sig') as file:
                for number, line in enumerate(file, 1):
                    if not line.strip() or line.lstrip().startswith('#'):
                        continue
                    p = line.split()
                    if len(p) < 3 or any(not gcdol.HEX_WORD.fullmatch(value) for value in p[:2]):
                        raise ValueError(f"{path}:{number}: expected a symbol address, size and name")
                    self.list.append((int(p[0], 16), int(p[1], 16), p[2]))
        self.list.sort()
        self.starts = [s[0] for s in self.list]
        self.by_name = {}
        for s in self.list:
            self.by_name.setdefault(s[2], s)

    def at(self, addr):
        i = bisect.bisect_right(self.starts, addr) - 1
        if i >= 0 and addr < self.list[i][0] + max(self.list[i][1], 4):
            return self.list[i]
        return None

    def name(self, addr):
        s = self.at(addr)
        if not s:
            return '%08X' % addr
        return s[2] if addr == s[0] else '%s+0x%X' % (s[2], addr - s[0])

    def resolve(self, text):
        if text in self.by_name:
            return self.by_name[text][0]
        return int(text, 16)


def listing(path):
    out = []
    seen = set()
    with open(path, encoding='utf-8-sig') as file:
        for number, line in enumerate(file, 1):
            if not line.strip():
                continue
            if not (m := LINE.fullmatch(line.rstrip())):
                raise ValueError(f"{path}:{number}: malformed instruction")
            address = int(m[1], 16)
            if address % 4 or address in seen:
                raise ValueError(f"{path}:{number}: unaligned or duplicate instruction address {address:08X}")
            out.append((address, m[3], m[4]))
            seen.add(address)
    if not out:
        raise ValueError(f"{path}: no instructions")
    return sorted(out)


def fresh_register_scope(address, previous, symbols):
    symbol = symbols.at(address)
    return previous is None or address != previous + 4 or (symbol is not None and symbol[0] == address)


def effective(insns, syms, bases):
    """Yields (index, address the instruction forms or accesses, kind) by linear tracking."""
    reg = {}
    previous = None
    for i, (addr, op, args) in enumerate(insns):
        if fresh_register_scope(addr, previous, syms):
            reg = dict(bases)
        previous = addr
        a = [x.strip() for x in args.split(',')] if args else []
        if op in CALLS:
            for r in VOLATILE:
                reg.pop(r, None)
            continue
        if op in ('b', 'ba', 'blr', 'bctr'):
            reg = dict(bases)
            continue
        m = MEM.match(args)
        if m:  # load or store with a displacement
            d, base = int(m.group(1)), int(m.group(2))
            pointer = 0 if base == 0 else reg.get(base)
            if pointer is not None:
                ea = (pointer + d) & 0xFFFFFFFF
                yield i, ea, op
                if op in MEM_UPDATE:
                    reg[base] = ea
            elif op in MEM_UPDATE:
                reg.pop(base, None)
            if op in INTEGER_LOAD:
                reg.pop(int(a[0].lstrip('r')), None)
            elif op == 'lmw':
                for r in range(int(a[0].lstrip('r')), 32):
                    reg.pop(r, None)
            continue
        try:
            if op == 'addis' and len(a) == 3:
                t, b, imm = int(a[0].lstrip('r')), int(a[1].lstrip('r')), int(a[2], 0)
                pointer = 0 if b == 0 else reg.get(b)
                if pointer is not None:
                    reg[t] = (pointer + (imm << 16)) & 0xFFFFFFFF
                else:
                    reg.pop(t, None)
            elif op == 'addi' and len(a) == 3:
                t, b, imm = int(a[0].lstrip('r')), int(a[1].lstrip('r')), int(a[2], 0)
                pointer = 0 if b == 0 else reg.get(b)
                if pointer is not None:
                    reg[t] = (pointer + imm) & 0xFFFFFFFF
                else:
                    reg.pop(t, None)
                if t in reg and reg[t] >= 0x80000000:
                    yield i, reg[t], 'addr'
            elif op == 'ori' and len(a) == 3:
                t, b, imm = int(a[0].lstrip('r')), int(a[1].lstrip('r')), int(a[2], 0)
                if b in reg:
                    reg[t] = reg[b] | imm
                    if reg[t] >= 0x80000000:
                        yield i, reg[t], 'addr'
                else:
                    reg.pop(t, None)
            elif op == 'or' and len(a) == 3 and a[1] == a[2]:  # mr
                t, b = int(a[0].lstrip('r')), int(a[1].lstrip('r'))
                if b in reg:
                    reg[t] = reg[b]
                else:
                    reg.pop(t, None)
            elif a and re.fullmatch(r'r\d+', a[0]) and not op.startswith(('st', 'cmp', 'b', 'mt')):
                reg.pop(int(a[0][1:]), None)
        except ValueError:
            pass


def show(insns, syms, i, note=''):
    addr, op, args = insns[i]
    print('%08X  %-7s %-28s %s%s' % (addr, op, args, syms.name(addr), note))


def cmd_fn(dol, insns, syms, targets):
    starts = [x[0] for x in insns]
    notes = {i: (ea, kind) for i, ea, kind in effective(insns, syms, dol.bases)}
    for t in targets:
        if '-' in t and t not in syms.by_name:
            lo, hi = (int(x, 16) for x in t.split('-'))
        else:
            lo = syms.resolve(t)
            s = syms.at(lo)
            hi = s[0] + s[1] if s else lo + 0x100
        for i in range(bisect.bisect_left(starts, lo), bisect.bisect_left(starts, hi)):
            addr, op, args = insns[i]
            s = syms.at(addr)
            if s and s[0] == addr:
                print('; %s' % s[2])
            note = ''
            if (target := direct_call(op, args)) is not None:
                note = '  ; ' + syms.name(target)
            elif i in notes:
                ea, kind = notes[i]
                note = '  ; %08X' % ea
                raw = dol.read(ea, 8 if kind == 'lfd' else 4)
                if raw and kind == 'lfs':
                    note += ' = %.9g' % struct.unpack('>f', raw)[0]
                elif raw and kind == 'lfd':
                    note += ' = %.17g' % struct.unpack('>d', raw)[0]
            print('%08X  %-7s %s%s' % (addr, op, args, note))


def direct_call(op, operands):
    if op in {'bl', 'bla', 'bcl', 'bcla'}:
        target = operands.rsplit(',', 1)[-1].strip()
        if target.lower().startswith('0x'):
            return int(target, 16)
    return None


def cmd_callers(dol, insns, syms, targets):
    for t in targets:
        want = syms.resolve(t)
        print('; calls to %s (%08X)' % (syms.name(want), want))
        n = 0
        for i, (addr, op, args) in enumerate(insns):
            target = direct_call(op, args)
            if op in ('b', 'ba') and args.lower().startswith('0x'):
                symbol = syms.at(addr)
                target = int(args, 16)
                if symbol and symbol[0] <= target < symbol[0] + symbol[1]:
                    continue
            if target == want:
                show(insns, syms, i)
                n += 1
        print('; %d' % n)


def cmd_refs(dol, insns, syms, targets):
    ranges = []
    for t in targets:
        lo, _, hi = t.partition('-')
        lo = int(lo, 16)
        end = int(hi, 16) if hi else min(lo + 4, 1 << 32)
        if not 0 <= lo < end <= 1 << 32:
            raise ValueError(f"invalid reference range: {t}")
        ranges.append((lo, end))
    for i, ea, kind in effective(insns, syms, dol.bases):
        if any(lo <= ea < hi for lo, hi in ranges):
            show(insns, syms, i, '  ; %s %08X' % (kind, ea))


def finite_number(text):
    arithmetic = {ast.Add: operator.add, ast.Sub: operator.sub, ast.Mult: operator.mul, ast.Div: operator.truediv,
                  ast.UAdd: operator.pos, ast.USub: operator.neg}

    def number(node):
        if isinstance(node, ast.Constant) and type(node.value) in (int, float):
            value = float(node.value)
        elif isinstance(node, ast.UnaryOp) and type(node.op) in arithmetic:
            value = arithmetic[type(node.op)](number(node.operand))
        elif isinstance(node, ast.BinOp) and type(node.op) in arithmetic:
            value = arithmetic[type(node.op)](number(node.left), number(node.right))
        else:
            raise ValueError("expected a finite number or numeric arithmetic")
        if not math.isfinite(value):
            raise ValueError("expected a finite number")
        return value

    if len(text) > 128:
        raise ValueError("numeric expression is too long")
    try:
        return number(ast.parse(text.strip(), mode='eval').body)
    except (SyntaxError, ArithmeticError) as error:
        raise ValueError(f"invalid numeric expression {text!r}") from error


def cmd_floats(dol, insns, syms, targets):
    wanted = []
    for t in targets:
        v, separator, tol = t.partition('~')
        value = finite_number(v)
        tolerance = finite_number(tol) if separator else abs(value) * 2e-7
        if tolerance < 0:
            raise ValueError("float tolerance must be nonnegative")
        wanted.append((value, tolerance))
    found = {}
    for addr, word in dol.data_words():
        f = struct.unpack('>f', word.to_bytes(4, 'big'))[0]
        if any(abs(f - value) <= tolerance for value, tolerance in wanted):
            found.setdefault(addr, []).append(('float', f))
        if addr % 8 == 0:
            raw8 = dol.read(addr, 8)
            if raw8:
                d = struct.unpack('>d', raw8)[0]
                if any(abs(d - value) <= tolerance for value, tolerance in wanted):
                    found.setdefault(addr, []).append(('double', d))
    refs = {}
    for i, ea, kind in effective(insns, syms, dol.bases):
        if ea in found:
            refs.setdefault(ea, []).append(i)
    for addr in sorted(found):
        for kind, value in found[addr]:
            print('; %08X %s %.9g: %d reference(s)' % (addr, kind, value, len(refs.get(addr, []))))
        for i in refs.get(addr, []):
            show(insns, syms, i)


def cmd_words(dol, insns, syms, targets):
    addr, n = int(targets[0], 16), int(targets[1])
    if not 0 <= addr < addr + 4 * n <= 1 << 32:
        raise ValueError("word range is empty or outside the 32-bit address space")
    for a in range(addr, addr + 4 * n, 4):
        raw = dol.read(a)
        if raw is None:
            in_bss = dol.bss <= a and a + 4 <= dol.bss + dol.bss_size
            print('%08X  (%s)' % (a, 'not in the file: BSS' if in_bss else 'not mapped'))
        else:
            print('%08X  %s  %-14.8g %d' % (a, raw.hex(), struct.unpack('>f', raw)[0], struct.unpack('>i', raw)[0]))


def cmd_field(dol, insns, syms, targets):
    offset, base = int(targets[0], 0), int(targets[1], 16)
    holders = {}  # register -> index it was loaded at
    previous = None
    for i, (addr, op, args) in enumerate(insns):
        if fresh_register_scope(addr, previous, syms) or op in ('b', 'ba', 'blr', 'bctr'):
            holders.clear()
        previous = addr
        if op in CALLS:
            for volatile in VOLATILE:
                holders.pop(volatile, None)
            continue
        first = args.split(',', 1)[0].strip()
        register = int(first[1:]) if re.fullmatch(r'r\d+', first) else None
        m = MEM.match(args)
        if not m:
            if register is not None and not op.startswith(('st', 'cmp', 'b', 'mt')):
                holders.pop(register, None)
            continue
        d, b = int(m.group(1)), int(m.group(2))
        pointer = dol.bases.get(b)
        if op == 'lwz' and register is not None and pointer is not None and pointer + d == base:
            holders[register] = i
            continue
        if b in holders and i - holders[b] <= 12 and d == offset:
            show(insns, syms, i)
        if register is not None and op in INTEGER_LOAD:
            holders.pop(register, None)
        elif register is not None and op == 'lmw':
            for r in range(register, 32):
                holders.pop(r, None)
        if op in MEM_UPDATE:
            holders.pop(b, None)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--dol', required=True)
    p.add_argument('--insns')
    p.add_argument('--symbols')
    p.add_argument('command', choices=['fn', 'callers', 'refs', 'floats', 'words', 'field'])
    p.add_argument('targets', nargs='+')
    a = p.parse_args()
    if a.command != 'words' and not a.insns:
        p.error("--insns is required for this command")
    if a.command in ('field', 'words') and len(a.targets) != 2:
        p.error(f"{a.command} requires exactly two arguments")
    dol, syms = Dol(a.dol), Symbols(a.symbols)
    insns = listing(a.insns) if a.command != 'words' else []
    globals()['cmd_' + a.command](dol, insns, syms, a.targets)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError) as error:
        sys.exit(f"enhance_scan: {error}")
