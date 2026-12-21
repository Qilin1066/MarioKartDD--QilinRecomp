"""Shared helpers for the analysis tools: the DOL, the disc's linker map, qilin's output.

The map (files/debugInfoS.MAP) is the debug build's: names, sizes, objects and
link order, not this DOL's addresses. port_symbols.py carries the names over.
"""
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


LIFTED_KINDS = {"lift", "wrap"}
NATIVE_KINDS = {"replace", "wrap"}


class Dol:
    def __init__(self, path):
        self.data = Path(path).read_bytes()
        d = self.data
        if len(d) < 0x100:
            raise ValueError(f"{path}: incomplete DOL header")
        self.sections = []  # (address, size, file offset, is_text, index)
        for i in range(18):
            off, addr, size = (struct.unpack_from(">I", d, base + 4 * i)[0] for base in (0, 0x48, 0x90))
            if size:
                if off < 0x100 or off + size > len(d) or addr + size > 1 << 32:
                    raise ValueError(f"{path}: DOL section {i} is outside the image or address space")
                self.sections.append((addr, size, off, i < 7, i))
        self.sections.sort()
        if not self.sections:
            raise ValueError(f"{path}: no mapped DOL sections")
        for space, coordinate in (("guest memory", 0), ("the file", 2)):
            by_start = sorted(self.sections, key=lambda section: section[coordinate])
            for left, right in zip(by_start, by_start[1:]):
                if left[coordinate] + left[1] > right[coordinate]:
                    raise ValueError(f"{path}: DOL sections {left[4]} and {right[4]} overlap in {space}")
        self.bss, self.bss_size, self.entry = struct.unpack_from(">III", d, 0xD8)
        if self.bss + self.bss_size > 1 << 32:
            raise ValueError(f"{path}: DOL BSS extends outside the address space")

    def span(self, a):
        """File offset and remaining bytes in a single mapped section."""
        for addr, size, off, _, _ in self.sections:
            if addr <= a < addr + size:
                return off + a - addr, addr + size - a
        return None

    def offset(self, a):
        span = self.span(a)
        return span[0] if span is not None else None

    def u32(self, a):
        span = self.span(a)
        return struct.unpack_from(">I", self.data, span[0])[0] if span is not None and span[1] >= 4 else None

    def bytes(self, a, n):
        span = self.span(a)
        if span is None or not 0 <= n <= span[1]:
            return None
        offset, _ = span
        return self.data[offset:offset + n]

    def cstr(self, a, limit=256):
        span = self.span(a)
        if span is None:
            return None
        offset, size = span
        end = self.data.find(b"\0", offset, offset + min(limit, size))
        return self.data[offset:end] if end >= 0 else None

    def is_text(self, a):
        return any(t and addr <= a < addr + size for addr, size, _, t, _ in self.sections)

    def data_words(self):
        for addr, size, off, text, _ in self.sections:
            if not text:
                for o in range(0, size - 3, 4):
                    yield addr + o, struct.unpack_from(">I", self.data, off + o)[0]


MAP_LINE = re.compile(r"^\s+([0-9a-fA-F]{8})\s+([0-9a-fA-F]{6})\s+([0-9a-fA-F]{8})\s+(\d+)\s+(\S+)\s+(.*)$")
TREE_LINE = re.compile(r"^\s*(\d+)\] (\S+) \((\w+),(\w+)\) found in (.*)$")
HEX_WORD = re.compile(r"(?:0[xX])?[0-9a-fA-F]{1,8}")


class Symbol:
    __slots__ = ("addr", "size", "name", "lib", "obj", "section", "binding", "index")

    def __init__(self, addr, size, name, lib, obj, section):
        self.addr, self.size, self.name, self.lib, self.obj, self.section = addr, size, name, lib, obj, section
        self.binding = None
        self.index = -1

    def __repr__(self):
        return f"<{self.name} {self.addr:08X}+{self.size:X} {self.lib} {self.obj}>"


def where(text):
    parts = text.split(None, 1)
    return tuple(parts) if len(parts) == 2 else ("", parts[0] if parts else "")


class LinkMap:
    """The CodeWarrior map: the link tree (who first referenced what), the section layouts, the memory map."""

    def __init__(self, path):
        self.sections = {}   # name -> [Symbol] in address order, section-header lines excluded
        self.objects = {}    # section -> [(addr, size, lib, obj)]
        self.memory = {}     # section -> (address, size)
        self.linker = {}     # linker-generated symbol -> address
        self.tree = {}       # (name, lib, obj) -> [(name, lib, obj)] children, in the map's order
        self.kind = {}       # (name, lib, obj) -> (type, binding)
        with open(path, encoding="latin-1") as source:
            self._read(source)
        for syms in self.sections.values():
            for s in syms:
                k = self.kind.get((s.name, s.lib, s.obj))
                s.binding = k[1] if k else None

    def _read(self, source):
        cur = None
        stack = []
        mode = "tree"
        for raw in source:
            line = raw.rstrip("\r\n")
            m = re.match(r"^(\S+) section layout", line)
            if m:
                mode = "layout"
                cur = m.group(1)
                self.sections.setdefault(cur, [])  # extabindex appears twice (the second is empty)
                self.objects.setdefault(cur, [])
                continue
            if line.startswith("Memory map"):
                mode = "memory"
                continue
            if line.startswith("Linker generated symbols"):
                mode = "linker"
                continue
            if mode == "tree":
                m = TREE_LINE.match(line)
                if not m:
                    continue
                depth, name, typ, binding = int(m.group(1)), m.group(2), m.group(3), m.group(4)
                key = (name,) + where(m.group(5))
                self.kind[key] = (typ, binding)
                del stack[depth - 1:]
                if stack:
                    self.tree.setdefault(stack[-1], []).append(key)
                stack.append(key)
            elif mode == "layout":
                m = MAP_LINE.match(line)
                if not m:
                    continue
                _, size, addr, align, name, w = m.groups()
                lib, obj = where(w)
                if name == cur or (name.startswith(".") and align == "1"):
                    self.objects[cur].append((int(addr, 16), int(size, 16), lib, obj))
                else:
                    self.sections[cur].append(Symbol(int(addr, 16), int(size, 16), name, lib, obj, cur))
            elif mode == "memory":
                p = line.split()
                if len(p) == 4 and re.fullmatch(r"[0-9a-fA-F]{8}", p[1]) and HEX_WORD.fullmatch(p[2]):
                    self.memory[p[0]] = (int(p[1], 16), int(p[2], 16))
            elif mode == "linker":
                p = line.split()
                if len(p) == 2 and HEX_WORD.fullmatch(p[1]):
                    self.linker[p[0]] = int(p[1], 16)
    def functions(self):
        """Functions of .init and .text in link order (zero-sized entry labels left out)."""
        out = [s for sec in (".init", ".text") for s in self.sections.get(sec, []) if s.size]
        for i, s in enumerate(out):
            s.index = i
        return out


def run_qilin(qilin, dol_path, what, cache=None):
    """`qilin cfg --json` (parsed) or `qilin insns` (text). cache: a file to keep it in."""
    if what not in ("cfg", "insns"):
        raise ValueError(f"unsupported DOL analysis: {what}")

    def read(path):
        text = path.read_text(encoding="utf-8-sig")
        if what == "cfg":
            result = json.loads(text)
            if not isinstance(result, dict) or not isinstance(result.get("functions"), list):
                raise ValueError(f"{path}: CFG output needs a functions list")
            cfg_functions(result)
            return result
        if not text.strip():
            raise ValueError(f"{path}: analyzer produced no instructions")
        return text

    sources = (Path(dol_path), Path(qilin))

    def source_versions():
        versions = []
        for source in sources:
            try:
                info = source.stat()
            except FileNotFoundError:
                continue
            versions.append((source, info.st_mtime_ns, info.st_size, info.st_dev, info.st_ino))
        return versions

    before = source_versions()
    target = Path(cache) if cache else None
    if target is not None:
        for source in sources:
            if source.resolve() == target.resolve() or (source.exists() and target.exists() and source.samefile(target)):
                raise ValueError(f"{target}: analysis cache must be separate from its inputs")
        if target.is_file():
            newest = max((version[1] for version in before), default=0)
            if target.stat().st_mtime_ns >= newest:
                try:
                    return read(target)
                except ValueError:
                    pass
    fd, scratch = tempfile.mkstemp(dir=target.parent if target is not None else None,
                                   suffix=".json" if what == "cfg" else ".txt")
    os.close(fd)
    tmp = Path(scratch)
    try:
        args = [qilin, what, dol_path, "--json" if what == "cfg" else "-o", tmp]
        subprocess.run(args, check=True, stdout=subprocess.DEVNULL, timeout=120)
        result = read(tmp)
        if source_versions() != before:
            raise ValueError("the DOL or analyzer changed while analysis was running")
        if target is not None:
            tmp.replace(target)
        return result
    finally:
        tmp.unlink(missing_ok=True)


def cfg_functions(cfg):
    """[(start, end, [call targets in order])] sorted by address."""
    if not isinstance(cfg, dict) or not isinstance(cfg.get("functions"), list):
        raise ValueError("CFG must contain a list of functions")
    functions = []
    starts = set()
    for index, function in enumerate(cfg["functions"], 1):
        try:
            start, end = int(function["start"], 16), int(function["end"], 16)
            call_entries = function.get("calls", [])
            if not isinstance(call_entries, list):
                raise ValueError("calls must be a list")
            calls = [int(target, 16) for target in call_entries]
            if not 0 <= start < end <= 1 << 32 or any(not 0 <= address < 1 << 32 for address in calls):
                raise ValueError("addresses outside the range or end not after start")
            if start % 4 or end % 4 or any(address % 4 for address in calls):
                raise ValueError("instruction addresses are not word-aligned")
            if start in starts:
                raise ValueError(f"duplicate function entry {start:08X}")
        except (KeyError, TypeError, ValueError) as error:
            raise ValueError(f"invalid CFG function {index}: {error}") from error
        functions.append((start, end, calls))
        starts.add(start)
    return sorted(functions)


def parse_insns(text):
    """address -> (word, mnemonic, text) from `qilin insns`."""
    out = {}
    for number, line in enumerate(text.splitlines(), 1):
        p = line.split(None, 2)
        if not p:
            continue
        if len(p) != 3 or any(not HEX_WORD.fullmatch(word) for word in p[:2]):
            raise ValueError(f"invalid instruction on line {number}: expected address, word and mnemonic")
        out[int(p[0], 16)] = (int(p[1], 16), p[2].split(None, 1)[0], p[2])
    return out


def small_data_bases(dol):
    """(r1, r2, r13) set by __init_registers: the lis/ori pairs before its blr, found from the entry."""
    a = dol.entry
    w = dol.u32(a)
    if w is None or w >> 26 != 18 or not w & 1:
        raise SystemExit("__start does not begin with bl __init_registers")
    off = w & 0x03FFFFFC
    base = 0 if w & 2 else a
    a = (base + (off - 0x4000000 if off & 0x2000000 else off)) & 0xFFFFFFFF
    regs = {}
    while True:
        w = dol.u32(a)
        if w is None or not dol.is_text(a):
            raise SystemExit("__init_registers ends outside mapped code without a return")
        if w == 0x4E800020:
            break
        op, rd, ra, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
        if op == 15 and ra == 0:
            regs[rd] = imm << 16
        elif op == 14 and (ra == 0 or ra in regs):
            regs[rd] = ((regs[ra] if ra else 0) + (imm - 0x10000 if imm & 0x8000 else imm)) & 0xFFFFFFFF
        elif op == 24 and rd in regs:  # ori rA,rS,imm: rS is in the rd field
            regs[ra] = regs[rd] | imm
        a += 4
    if any(register not in regs for register in (1, 2, 13)):
        raise SystemExit("__init_registers does not initialise r1, r2 and r13")
    return regs[1], regs[2], regs[13]


def built_addresses(dol, start, end):
    """Yield address constants built locally by pairs of PowerPC instructions."""
    values = {}
    volatile = (0, *range(3, 13))
    for pc in range(start, end, 4):
        word = dol.u32(pc)
        if word is None:
            values.clear()
            continue
        op, rd, ra, rb = word >> 26, word >> 21 & 31, word >> 16 & 31, word >> 11 & 31
        imm, extended = word & 0xFFFF, word >> 1 & 0x3FF
        signed = imm - 0x10000 if imm & 0x8000 else imm
        if op in (16, 18) or (op == 19 and extended in (16, 528)):
            if word & 1:
                for register in volatile:
                    values.pop(register, None)
            elif op == 18 or rd & 20 == 20:
                values.clear()
            continue
        if op in (14, 15, 24, 25):
            arithmetic = op in (14, 15)
            source, destination = (ra, rd) if arithmetic else (rd, ra)
            previous = (0, pc) if arithmetic and source == 0 else values.get(source)
            if previous is None or pc - previous[1] > 64:
                values.pop(destination, None)
                continue
            base, origin = previous
            if arithmetic:
                value = (base + (signed << 16 if op == 15 else signed)) & 0xFFFFFFFF
            else:
                value = base | (imm << 16 if op == 25 else imm)
            values[destination] = (value, origin)
            if not arithmetic or source != 0:
                yield pc, value
            continue
        if op == 31 and extended == 444 and rd == rb:  # mr
            if rd in values:
                values[ra] = values[rd]
            else:
                values.pop(ra, None)
        elif op == 46:  # lmw overwrites every register from rD onward.
            for register in range(rd, 32):
                values.pop(register, None)
        elif op in (7, 8, 12, 13, 32, 33, 34, 35, 40, 41, 42, 43):
            values.pop(rd, None)
        elif op in (20, 21, 23, 26, 27, 28, 29):
            values.pop(ra, None)
        elif op == 31:
            dest = ra if extended in (24, 26, 28, 60, 124, 284, 316, 412, 444, 476, 536, 792, 824, 922, 954) else rd
            values.pop(dest, None)
        if op in (33, 35, 37, 39, 41, 43, 45, 49, 51, 53, 55):
            values.pop(ra, None)


class Plan:
    def __init__(self, path):
        with open(path, encoding="utf-8-sig") as plan:
            self.rows = self.parse_rows(plan, path)

    @staticmethod
    def parse_rows(lines, path):
        rows = []
        for number, line in enumerate(lines, 1):
            line = line.rstrip("\n")
            location = f"{path}:{number}"
            if "\0" in line:
                raise ValueError(f"{location}: embedded NUL in plan")
            if line.startswith("#") or not line:
                continue
            parts = line.split("\t")
            if len(parts) != 4 or parts[2] not in LIFTED_KINDS | NATIVE_KINDS | {"drop"}:
                raise ValueError(f"{location}: expected start, end, lift|replace|drop|wrap, library")
            if any(not re.fullmatch(r"[0-9A-Fa-f]{1,8}", value) for value in parts[:2]):
                raise ValueError(f"{location}: invalid range address")
            start, end = (int(value, 16) for value in parts[:2])
            kind, library = parts[2:]
            if end <= start:
                raise ValueError(f"{location}: empty range")
            for a, b, action, label in rows:
                if (start, end) == (a, b) and (kind, library) != (action, label):
                    raise ValueError(f"{location}: range has conflicting plan rows")
                if start < b and a < end and not (a <= start <= end <= b or start <= a <= b <= end):
                    raise ValueError(f"{location}: range overlaps without nesting")
            rows.append((start, end, kind, library))
        return rows

    def decide(self, address):
        """(kind, library) of the narrowest range holding the address, as qilin lift does."""
        best = None
        for start, end, kind, library in self.rows:
            if start <= address < end and (best is None or end - start < best[1] - best[0]):
                best = (start, end, kind, library)
        return (best[2], best[3]) if best else ("lift", "")


def read_symbols(path):
    """work/symbols.txt -> [(address, size, name, library, object, confidence)]."""
    out = []
    with open(path, encoding="utf-8-sig") as symbols:
        for number, line in enumerate(symbols, 1):
            if line.lstrip().startswith("#") or not line.strip():
                continue
            p = line.split()
            if len(p) < 5:
                raise ValueError(f"{path}:{number}: incomplete symbol row")
            if not HEX_WORD.fullmatch(p[0]) or not HEX_WORD.fullmatch(p[1]):
                raise ValueError(f"{path}:{number}: expected a hexadecimal address and size")
            address, size = int(p[0], 16), int(p[1], 16)
            if address + size > 1 << 32:
                raise ValueError(f"{path}:{number}: symbol range wraps past the address space")
            out.append((address, size, p[2], p[3], p[4], p[5] if len(p) > 5 else "A"))
    return out


def build_places(table="kGm4e01Places"):
    """{name: address} of a build's places in recomp/src/builds.cpp (GM4E01's by default; GM4P01's
    are in builds_gm4p01.inc as kGm4p01Places)."""
    import pathlib
    src = pathlib.Path(__file__).resolve().parent.parent.parent / "recomp" / "src"
    text = (src / "builds.cpp").read_text(encoding="utf-8") + (src / "builds_gm4p01.inc").read_text(encoding="utf-8")
    body = text[text.index(f"constexpr Place {table}[]"):]
    body = body[:body.index("};")]
    return {m.group(1): int(m.group(2), 16) for m in re.finditer(r'\{"([^"]+)", 0x([0-9A-Fa-f]{8})u', body)}


CPP_TOKEN = re.compile(r"""//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'""")


def native_tables(directories, table=None, *, plan=None, build=None):
    """[(address, name, file name, directory)] of every replacement-table entry in the .cpp files:
    `{"place", fn[, "label"]}` (build::Native: the place's address in the build, builds.cpp; the
    label, else the place, as its name), or the older `{address, "name", fn}`. A later
    directory's file replaces an earlier one's of the same name."""
    import pathlib
    region = build or (Path(plan).parent.name.upper() if plan is not None else "")
    places = build_places(table or ("kGm4p01Places" if region == "GM4P01" else "kGm4e01Places"))
    files = {}
    for d in directories:
        folder = pathlib.Path(d)
        if not folder.is_dir():
            raise ValueError(f"{folder}: native source directory not found")
        for f in sorted(folder.glob("*.cpp")):
            files[f.name] = f
    out = []
    for n, file in sorted(files.items()):
        text = file.read_text(encoding="utf-8-sig", errors="replace")
        text = CPP_TOKEN.sub(lambda match: " " if match[0].startswith("/") else match[0], text)
        for m in re.finditer(r"\{\s*0x(8[0-9A-Fa-f]{7})u?\s*,\s*\"([^\"]+)\"", text):
            out.append((int(m.group(1), 16), m.group(2), n, files[n].parent.parent.parent.name))
        for m in re.finditer(r'\{\s*"([^"]+)",\s*[\w:<>]+(?:,\s*(?:"([^"]+)"|nullptr))?(?:,\s*(?:true|false))?\s*\}', text):
            if m.group(1) in places:
                out.append((places[m.group(1)], m.group(2) or m.group(1), n, files[n].parent.parent.parent.name))
    return out
