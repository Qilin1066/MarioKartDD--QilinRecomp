#!/usr/bin/env python3
"""Cut a Dolphin FIFO log (from MKDD_DFF) right after one primitive, so
Dolphin's FIFO player renders the frame only up to that draw: the EFB as it
stands then, copied to the frame buffer. Comparing that with MKDD_PROBE's
value after the same draw finds the first draw where our renderer and Dolphin
part ways.

  dff_cut.py <frame.dff> <primitive serial> <out.dff> [writes]

<frame.dff>.prims (written beside it) says where each primitive is: in the
command stream (cut there), or inside a display list (the call is replaced by
the list's commands up to the primitive, inlined, with the log's memory
updates up to the call applied). Then the frame's own XFB copy registers end
it. `writes` ("E0=8FF0FF,xf100E=0000060B", hex) are BP (or, with "xf", XF)
register writes put just before the primitive's call, to test what a register
does to the picture.
"""
import argparse
from pathlib import Path
import struct
import sys
from tempfile import TemporaryDirectory


XFB_REGISTERS = (0x49, 0x4A, 0x4B, 0x4D, 0x4E, 0x52)
UPDATE = struct.Struct("<IIQIB3x")


def bp_write(register, value):
    return b"\x61" + struct.pack(">I", (register << 24) | value)


def parse_writes(text):
    result = bytearray()
    for assignment in text.split(",") if text else ():
        try:
            address, value = assignment.strip().split("=")
            xf = address.lower().startswith("xf")
            register = int(address[2:] if xf else address, 16)
            value = int(value, 16)
            if not (0 <= register <= (0xFFFF if xf else 0xFF) and 0 <= value <= (0xFFFFFFFF if xf else 0xFFFFFF)):
                raise ValueError("register or value exceeds its field")
        except ValueError as error:
            raise ValueError(f"invalid register write {assignment!r}: {error}") from error
        result += b"\x10" + struct.pack(">HHI", 0, register, value) if xf else bp_write(register, value)
    return result


def read_sidecar(path):
    prims, calls, xfb = {}, {}, None
    with path.open(encoding="utf-8-sig") as source:
        for line_number, line in enumerate(source, 1):
            fields = line.split()
            if not fields or fields[0].startswith("#"):
                continue
            try:
                if xfb is not None:
                    raise ValueError("unexpected record after the final XFB copy")
                if fields[0] == "xfb":
                    values = [int(value, 16) for value in fields[1:]]
                    if len(values) != len(XFB_REGISTERS) or not all(0 <= value <= 0xFFFFFF for value in values):
                        raise ValueError("expected six XFB register values")
                    xfb = values
                elif fields[0] == "call" and len(fields) == 5 and fields[1] == "fifo":
                    offset, address, size = int(fields[2]), int(fields[3], 16), int(fields[4])
                    if min(offset, address) < 0 or size <= 0 or offset in calls:
                        raise ValueError("invalid or duplicate display-list call")
                    calls[offset] = (address, size)
                elif (len(fields) == 4 and fields[1] == "fifo") or (len(fields) == 5 and fields[1] == "dl"):
                    serial, kind = int(fields[0]), fields[1]
                    location = int(fields[2], 16 if kind == "dl" else 10)
                    size, call = int(fields[3]), int(fields[4]) if kind == "dl" else 0
                    if min(serial, location, call) < 0 or size <= 0 or serial in prims:
                        raise ValueError("invalid or duplicate primitive")
                    prims[serial] = (kind, location, size, call)
                else:
                    raise ValueError("unknown primitive record")
            except ValueError as error:
                raise ValueError(f"{path}:{line_number}: {error}") from error
    if xfb is None:
        raise ValueError(f"{path}: missing XFB copy registers")
    return prims, calls, xfb


def cut_frame(data, primitive, calls, xfb, before):
    def inside(offset, size):
        return 0 <= offset <= len(data) and 0 <= size <= len(data) - offset

    if len(data) < 128 or struct.unpack_from("<I", data)[0] != 0x0D01F1F0:
        raise ValueError("not a Dolphin FIFO log")
    frame_at, frame_count = struct.unpack_from("<QI", data, 60)
    if frame_count != 1:
        raise ValueError("the cutter requires a single-frame FIFO log")
    if frame_at < 128 or not inside(frame_at, 64):
        raise ValueError("the FIFO frame header is incomplete")
    fifo_at, fifo_size = struct.unpack_from("<QI", data, frame_at)
    upd_at, upd_n = struct.unpack_from("<QI", data, frame_at + 20)
    if fifo_at < 128 or (upd_n and upd_at < 128) or not inside(fifo_at, fifo_size) or not inside(upd_at, UPDATE.size * upd_n):
        raise ValueError("the FIFO commands or memory update table are incomplete")
    fifo = data[fifo_at:fifo_at + fifo_size]
    # MEM1 as the frame starts (a Wii's log has MEM2 too), then what the GPU read as the frame went
    # on. Keep the initial snapshots as well as the recorded changes in the new log.
    base, records = {}, []
    for i in range(upd_n):
        record = UPDATE.unpack_from(data, upd_at + UPDATE.size * i)
        at, addr, off, size, _ = record
        if at > fifo_size or (size and off < 128) or not inside(off, size):
            raise ValueError(f"memory update {i + 1} is outside the FIFO log")
        if at == 0 and addr in (0, 0x10000000) and size >= 0x01800000:
            base.setdefault(addr, (off, size))
        records.append(record)
    records.sort(key=lambda record: record[0])

    def ram(addr, n, upto):
        addr &= 0x1FFFFFFF
        b = 0x10000000 if addr >= 0x10000000 else 0
        if b not in base or addr - b + n > base[b][1]:
            raise ValueError("the selected display list is outside captured RAM")
        offset = base[b][0] + addr - b
        out = bytearray(data[offset:offset + n])
        for at, a, off, size, _ in records:  # in order, so later ones win
            if at > upto or a + size <= addr or a >= addr + n:
                continue
            lo, hi = max(a, addr), min(a + size, addr + n)
            out[lo - addr:hi - addr] = data[off + lo - a: off + hi - a]
        return bytes(out)

    kind, where, size, call_at = primitive
    if kind == "fifo":
        end = where + size
        if end > fifo_size:
            raise ValueError("the selected primitive is outside the FIFO commands")
        cut = fifo[:where] + before + fifo[where:end]
        kept = []
        for at, addr, off, length, update_type in records:
            if at >= end:
                continue
            initial_snapshot = at == 0 and base.get(addr) == (off, length)
            if at >= where and not initial_snapshot:
                at += len(before)
            kept.append((at, addr, off, length, update_type))
    else:
        if call_at not in calls or call_at + 9 > fifo_size:
            raise ValueError("the selected primitive has no complete display-list call in the FIFO")
        address, length = calls[call_at]
        opcode, target, declared = struct.unpack_from(">BII", fifo, call_at)
        if opcode != 0x40 or (target & 0x1FFFFFE0) != address or (declared & ~31) != length:
            raise ValueError("the recorded display-list call does not match the FIFO commands")
        if where < address or where + size > address + length:
            raise ValueError("the selected primitive is outside the recorded display list")
        cut = fifo[:call_at] + before + ram(address, where + size - address, call_at)
        kept = [record for record in records if record[0] <= call_at]
    tail = b"".join(bp_write(register, value) for register, value in zip(XFB_REGISTERS, xfb))
    cut += tail + b"\x00" * ((-len(cut) - len(tail)) % 32 + 32)

    # The new log: the same, with the commands replaced (put at the end, so the other offsets hold).
    new_at = len(data)
    data += cut
    struct.pack_into("<QI", data, frame_at, new_at, len(cut))
    struct.pack_into("<QI", data, frame_at + 20, len(data), len(kept))
    for record in kept:
        data += UPDATE.pack(*record)
    return len(cut)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", type=Path)
    parser.add_argument("serial", type=int)
    parser.add_argument("output", type=Path)
    parser.add_argument("writes", nargs="?", default="")
    args = parser.parse_args()
    try:
        before = parse_writes(args.writes)
        sidecar = args.source.with_name(args.source.name + ".prims")
        if args.output.resolve() in (args.source.resolve(), sidecar.resolve()):
            raise ValueError("the output must be separate from the original capture and its primitive index")
        prims, calls, xfb = read_sidecar(sidecar)
        if args.serial not in prims:
            raise ValueError(f"no primitive {args.serial} in the capture")
        data = bytearray(args.source.read_bytes())
        size = cut_frame(data, prims[args.serial], calls, xfb, before)
        with TemporaryDirectory(prefix=".dff-cut-", dir=args.output.parent) as temporary:
            staged = Path(temporary) / args.output.name
            staged.write_bytes(data)
            staged.replace(args.output)
    except (OSError, ValueError, struct.error) as error:
        print(f"dff_cut: {error}", file=sys.stderr)
        return 2
    print(f"{args.output}: primitive {args.serial} ({prims[args.serial][0]}), {size} bytes of commands")
    return 0


if __name__ == "__main__":
    sys.exit(main())
