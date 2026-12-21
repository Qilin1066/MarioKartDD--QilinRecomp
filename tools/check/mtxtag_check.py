#!/usr/bin/env python3
"""Check that the native matrix loaders write the bytes the game's own do.

    tools/check/mtxtag_check.py --dol <disc>/sys/main.dol --test <build>/mkdd_render_test

mkdd/src/mtxtag.cpp replaces J3DFifoLoadPosMtxImm (80067A64) and
GXLoadPosMtxImm (800C20D8) so that every position matrix carries a tag for
the pictures drawn between frames. The only thing the game can see of that
is the bytes in the FIFO, which must be the originals'. This runs the two
functions' own code from the DOL (a few instructions each: an interpreter
for just those is below, paired-single loads and stores among them, which
general PowerPC emulators lack) on a set of matrices and slots, asks the
test program for the bytes the replacements write for the same inputs
(`mkdd_render_test --mtxtag`), and compares. It needs the DOL, so it runs
where the game is built, not in CI.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "analysis"))
from gcdol import Dol, build_places  # noqa: E402

FUNCTIONS = [("J3DFifoLoadPosMtxImm", "J3DFifoLoadPosMtxImm__FPA4_fUl"),
             ("GXLoadPosMtxImm", "GXLoadPosMtxImm")]
SLOTS = [0, 3, 27, 30]
MATRIX_AT = 0x80600000
PIPE = 0xCC008000


def matrix_words(k):
    """The test's k-th matrix: twelve words, each a finite float's bits (render_test.cpp has the same)."""
    return [(0x3F800000 + 0x00010203 * (k * 12 + i + 1)) & 0xFFFFFFFF for i in range(12)]


def run(dol, entry, r3, r4):
    """Run the leaf at `entry` until its blr; the bytes it writes to the pipe."""
    r = [0] * 32
    r[3], r[4] = r3, r4
    f = [(0, 0)] * 32  # each paired-single register: two words, as loaded
    mem = {}
    for k in range(len(SLOTS)):
        for i, w in enumerate(matrix_words(k)):
            mem[MATRIX_AT + 64 * k + 4 * i] = w
    out = bytearray()

    def load(address):
        if address not in mem:
            raise ValueError(f"{pc:08X}: load at {address:08X} is outside the synthetic matrices")
        return mem[address]

    def store(address, value, size):
        if not PIPE <= address <= PIPE + 32 - size:
            raise ValueError(f"{pc:08X}: a store to {address:08X} is outside the pipe")
        if address % size:
            raise ValueError(f"{pc:08X}: an unaligned store to the pipe at {address:08X}")
        out.extend(value.to_bytes(4, "big")[4 - size:])

    def ea(insn):
        ra, d = (insn >> 16) & 31, insn & 0xFFFF
        return ((r[ra] if ra else 0) + (d - 0x10000 if d & 0x8000 else d)) & 0xFFFFFFFF

    pc = entry
    for _ in range(200):
        insn = dol.u32(pc)
        if insn is None or not dol.is_text(pc):
            raise ValueError(f"{pc:08X}: no complete instruction in the DOL's code sections")
        op, rt, ra = insn >> 26, (insn >> 21) & 31, (insn >> 16) & 31
        simm = (insn & 0xFFFF) - (0x10000 if insn & 0x8000 else 0)
        if insn == 0x4E800020:  # blr
            return bytes(out)
        if op == 14:  # addi
            r[rt] = ((r[ra] if ra else 0) + simm) & 0xFFFFFFFF
        elif op == 15:  # addis
            r[rt] = ((r[ra] if ra else 0) + (simm << 16)) & 0xFFFFFFFF
        elif op in (24, 25):  # ori or oris (rs is in the rt field)
            r[ra] = r[rt] | ((insn & 0xFFFF) << (16 if op == 25 else 0))
        elif op == 21:  # rlwinm
            sh, mb, me = (insn >> 11) & 31, (insn >> 6) & 31, (insn >> 1) & 31
            v = ((r[rt] << sh) | (r[rt] >> (32 - sh))) & 0xFFFFFFFF if sh else r[rt]
            bits = [1 if (mb <= b <= me if mb <= me else (b >= mb or b <= me)) else 0 for b in range(32)]
            mask = int("".join(map(str, bits)), 2)
            r[ra] = v & mask
        elif op == 32:  # lwz
            r[rt] = load(ea(insn))
        elif op == 36:  # stw
            store(ea(insn), r[rt], 4)
        elif op == 38:  # stb
            store(ea(insn), r[rt] & 0xFF, 1)
        elif op == 44:  # sth
            store(ea(insn), r[rt] & 0xFFFF, 2)
        elif op in (56, 60):  # psq_l, psq_st: a pair of floats through GQR0 (no scaling), 12-bit offset
            if (insn >> 15) & 1 or (insn >> 12) & 7:
                raise ValueError(f"{pc:08X}: a paired-single access that isn't a pair through GQR0")
            d = insn & 0xFFF
            a = ((r[ra] if ra else 0) + (d - 0x1000 if d & 0x800 else d)) & 0xFFFFFFFF
            if op == 56:
                f[rt] = (load(a), load(a + 4))
            else:
                store(a, f[rt][0], 4)
                store(a + 4, f[rt][1], 4)
        else:
            raise ValueError(f"{pc:08X}: instruction {insn:08X} isn't one this check knows; has the function changed?")
        pc += 4
    raise ValueError(f"{entry:08X}: no return within 200 instructions")


def replacement_bytes(test):
    program = os.path.abspath(test)
    if Path(test).name == test and not Path(test).is_file():
        program = shutil.which(test) or program
    try:
        result = subprocess.run([program, "--mtxtag"], capture_output=True,
                                encoding="utf-8", errors="replace", timeout=5)
    except subprocess.TimeoutExpired as error:
        raise ValueError("the matrix-tag test program timed out after 5 seconds") from error
    if result.returncode:
        detail = f": {result.stderr.strip()}" if result.stderr.strip() else ""
        raise ValueError(f"the test program stopped with exit {result.returncode}{detail}")
    lines = [line.partition(":")[2].strip() for line in result.stdout.splitlines() if line.startswith("mtxtag:")]
    if len(lines) != 1 or not lines[0]:
        raise ValueError("the test program must print exactly one nonempty 'mtxtag:' line")
    try:
        return bytes.fromhex(lines[0])
    except ValueError as error:
        raise ValueError("the test program printed invalid 'mtxtag:' hex") from error


def compare_calls(calls, got):
    offset = 0
    for name, slot, wanted in calls:
        actual = got[offset:offset + len(wanted)]
        if actual != wanted:
            at = next(i for i, value in enumerate(wanted) if i >= len(actual) or value != actual[i])
            print(f"DIFFERENT at byte {offset + at} ({name}, slot {slot}): the game writes "
                  f"{wanted[at:at + 8].hex()}, the replacement {actual[at:at + 8].hex()}", file=sys.stderr)
            return False
        offset += len(wanted)
    if offset < len(got):
        print(f"DIFFERENT at byte {offset}: the replacement wrote {len(got) - offset} extra bytes", file=sys.stderr)
        return False
    return True


def reference_calls(dol, build):
    table = "kGm4p01Places" if build == "GM4P01" else "kGm4e01Places"
    places = build_places(table)
    calls = []
    for name, symbol in FUNCTIONS:
        if symbol not in places:
            raise ValueError(f"{build}: missing matrix loader address for {name}")
        for matrix, slot in enumerate(SLOTS):
            data = run(dol, places[symbol], MATRIX_AT + 64 * matrix, slot)
            if len(data) != 53:
                raise ValueError(f"{name}, slot {slot}: expected 53 FIFO bytes but the reference wrote {len(data)}")
            header = bytes.fromhex("10000b") + (slot * 4).to_bytes(2, "big")
            if data[:5] != header:
                raise ValueError(f"{name}, slot {slot}: expected XF packet {header.hex()}, got {data[:5].hex()}")
            calls.append((name, slot, data))
    return calls


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dol", required=True)
    ap.add_argument("--test", required=True, help="the mkdd_render_test executable")
    ap.add_argument("--build", choices=("GM4E01", "GM4P01"), default="GM4E01", help="region of the reference DOL")
    args = ap.parse_args()
    try:
        dol = Dol(args.dol)
        calls = reference_calls(dol, args.build)
        got = replacement_bytes(args.test)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"mtxtag: {error}", file=sys.stderr)
        return 2
    if not compare_calls(calls, got):
        return 1
    print(f"mtxtag: {len(got)} bytes from {len(calls)} calls, the same from the game's code and the replacements")
    return 0


if __name__ == "__main__":
    sys.exit(main())
