#!/usr/bin/env python3
"""Resolve a MKDD_PROFILE sample file against the executable and print the hottest functions.

    profile_report.py <executable> <samples> [top] [top a thread] [--callers <text> [--depth <n>]]

--callers (a run with MKDD_PROFILE_STACK=<n>, Windows): for each function whose name holds <text>,
the chains of callers it was found under, hottest first, the frames inside the same library left out.

The file (mkdd/src/profile.cpp) starts with "base <hex>", the
executable's load address; "thread <n> <tid> <name>" lines name the threads
sampled, "map <start> <end> <offset> <path>" lines the executable mappings
(for samples in libraries), and the rest are "<n>:<hexaddress> <count>".

On Linux `nm -CS` gives function symbols and their sizes, and `readelf`
translates library file offsets. On Windows DbgHelp (SymFromAddr) uses
the executable's PDB: build with -DQILIN_PROFILE_SYMBOLS=ON for one (system
DLLs: their exports). Without a PDB the lifted guest functions are still named,
from the executable's own table of them (guest address, host function) and its
.pdata function extents; the runtime's own functions are then "[the executable,
no symbol]" (a release build folds identical functions together, so a tiny
lifted function can stand for runtime code the same as it). A thread Windows has no name for is named by the
function it started in ("start@<address>" in the file).

Lifted guest functions are reported by name; a summary groups them as "lifted
guest code", and each thread gets its own total and top functions."""
import argparse
import bisect
from itertools import accumulate
import os
from pathlib import Path
import re
import subprocess
import sys


def address_word(text):
    address = int(text, 16)
    if not 0 <= address <= 0xffffffffffffffff:
        raise ValueError("address is outside the unsigned 64-bit range")
    return address


def load_samples(path):
    base, threads, maps, raw, stacks = None, {}, [], [], []
    mapping_lines = []
    with path.open(encoding='utf-8-sig', errors='replace') as source:
        for line_number, line in enumerate(source, 1):
            parts = line.split(None, 4)
            if not parts:
                continue
            try:
                if parts[0] == 'base':
                    if len(parts) != 2:
                        raise ValueError("expected one base address")
                    if base is not None:
                        raise ValueError("duplicate base address")
                    base = address_word(parts[1])
                elif parts[0] == 'thread':
                    index, tid = int(parts[1]), parts[2]
                    if index < 0:
                        raise ValueError("thread index is negative")
                    if index in threads:
                        raise ValueError("duplicate thread index")
                    if not tid.isascii() or not tid.isdecimal():
                        raise ValueError("thread identifier must be a decimal integer")
                    threads[index] = (tid, ' '.join(parts[3:]).rstrip() or '?')
                elif parts[0] == 'map':
                    lo, hi, offset = map(address_word, parts[1:4])
                    if hi <= lo:
                        raise ValueError("mapping end must be above its start")
                    if offset + hi - lo > 1 << 64:
                        raise ValueError("mapping file range exceeds the unsigned 64-bit range")
                    if len(parts) < 5 or not parts[4].strip():
                        raise ValueError("mapping needs a file path")
                    maps.append((lo, hi, offset, parts[4].rstrip('\n')))
                    mapping_lines.append(line_number)
                elif parts[0] == 'stack':
                    words = line.split()
                    count, (thread, address) = int(words[1]), words[2].split(':')
                    stacks.append((int(thread), count, [address_word(address), *map(address_word, words[3:])]))
                else:
                    if len(parts) != 2:
                        raise ValueError("expected an address and sample count")
                    thread, address = parts[0].split(':') if ':' in parts[0] else ('0', parts[0])
                    count = int(parts[1])
                    if count < 0:
                        raise ValueError("sample count is negative")
                    index, address = int(thread), address_word(address)
                    if index < 0:
                        raise ValueError("thread index is negative")
                    if count:
                        raw.append((index, address, count))
            except (IndexError, ValueError) as error:
                raise ValueError(f"{path}:{line_number}: malformed profile record ({error})") from error
    ordered = sorted(zip(maps, mapping_lines))
    for (previous, previous_line), (current, line) in zip(ordered, ordered[1:]):
        if current[0] < previous[1]:
            raise ValueError(f"{path}:{line}: mapping overlaps the one on line {previous_line}")
    return base or 0, threads, maps, raw, stacks


def nonnegative(text):
    try:
        result = int(text)
    except ValueError as error:
        raise argparse.ArgumentTypeError("expected a nonnegative integer") from error
    if result < 0:
        raise argparse.ArgumentTypeError("expected a nonnegative integer")
    return result


parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
parser.add_argument("executable", type=Path)
parser.add_argument("samples", type=Path)
parser.add_argument("top", nargs="?", type=nonnegative, default=40)
parser.add_argument("per_thread_top", nargs="?", type=nonnegative, default=8)
parser.add_argument("--callers", action="append", default=[])
parser.add_argument("--depth", type=nonnegative, default=5)
args = parser.parse_args()
if not args.executable.is_file():
    parser.error(f"executable not found: {args.executable}")
exe = str(args.executable)
top, per_thread_top = args.top, args.per_thread_top
windows = sys.platform == 'win32'
try:
    base, threads, maps, raw, stacks = load_samples(args.samples)
except (OSError, ValueError) as error:
    parser.error(str(error))
if not raw:
    parser.error("the profile contains no samples")


def binutils_lines(cmd, path):
    try:
        result = subprocess.run([*cmd, '--', path], capture_output=True, encoding='utf-8', errors='replace', timeout=30)
    except subprocess.TimeoutExpired as error:
        raise ValueError(f"{cmd[0]} timed out reading {path}") from error
    except OSError as error:
        raise ValueError(f"cannot run {cmd[0]} for {path}: {error}") from error
    if result.returncode:
        detail = result.stderr.strip() or f'exit code {result.returncode}'
        raise ValueError(f"{cmd[0]} could not read {path}: {detail}")
    return result.stdout.splitlines()


def symbols(path, dynamic):
    out = []
    cmd = ['nm', '-CS', '--defined-only'] + (['-D'] if dynamic else [])
    for line in binutils_lines(cmd, path):
        match = re.fullmatch(r'\s*([0-9a-fA-F]+)\s+(?:([0-9a-fA-F]+)\s+)?[tTwWiI]\s+(.+)', line)
        if match:
            address, size, name = match.groups()
            out.append((int(address, 16), int(size or '0', 16), name))
    out.sort()
    max_ends = list(accumulate((start + max(size, 1) for start, size, _ in out), max))
    return out, [address for address, _, _ in out], max_ends


def symbol_at(table, address):
    syms, starts, max_ends = table
    i = bisect.bisect_right(starts, address) - 1
    while i >= 0 and max_ends[i] > address:
        start, size, name = syms[i]
        if address - start < max(size, 1):
            return name
        i -= 1


def executable_segments(path):
    segments = []
    for line in binutils_lines(['readelf', '-W', '-l'], path):
        parts = line.split()
        if len(parts) >= 8 and parts[0] == 'LOAD' and 'E' in ''.join(parts[6:-1]):
            offset, address, size = (int(parts[i], 16) for i in (1, 2, 4))
            segments.append((offset, address, size))
    return segments


def same_image(path, exe):
    try:
        return os.path.samefile(path, exe)
    except OSError:
        return False


def nm_resolver():
    main = symbols(exe, False)
    if not main[0]:
        main = symbols(exe, True)
    mappings = []
    is_exe = {}
    main_segments = None
    libraries = {}
    for lo, hi, offset, recorded_path in sorted(maps):
        # The kernel appends this marker when a mapped file is unlinked.
        path = recorded_path
        if not os.path.isfile(path):
            path = path.removesuffix(' (deleted)')
        if path not in is_exe:
            is_exe[path] = same_image(path, exe)
        main_image = is_exe[path]
        if not main_image and not os.path.isfile(path) and os.path.basename(path) == os.path.basename(exe):
            if main_segments is None:
                main_segments = executable_segments(exe)
            # The provided executable may be a copy on the reporting machine. Match
            # its executable segment and the load address recorded by the sampler.
            main_image = any(offset < file_at + size and file_at < offset + hi - lo
                             and lo - (address + offset - file_at) == base
                             for file_at, address, size in main_segments)
        mappings.append((lo, hi, offset, path, main_image))
    mapping_starts = [lo for lo, _, _, _, _ in mappings]

    def name_of(a):
        if not mappings:
            return symbol_at(main, a - base) or '[the executable, no symbol]'
        i = bisect.bisect_right(mapping_starts, a) - 1
        if i < 0 or a >= mappings[i][1]:
            return '[outside every mapping: the kernel, generated code]'
        lo, _, offset, path, main_image = mappings[i]
        if main_image:
            return symbol_at(main, a - base) or '[the executable, no symbol]'
        label = os.path.basename(path)
        if path not in libraries:
            if not os.path.isfile(path):
                libraries[path] = None
            else:
                try:
                    libraries[path] = executable_segments(path), symbols(path, True)
                except ValueError as error:
                    print(error, file=sys.stderr)
                    libraries[path] = None
        library = libraries[path]
        if library is None:
            return f'[{label}, symbols unavailable]'
        segments, table = library
        file_address = a - lo + offset
        for file_at, address, size in segments:
            if file_at <= file_address < file_at + size:
                name = symbol_at(table, address + file_address - file_at)
                if name:
                    return f'[{label}] {name}'
                break
        return f'[{label}, no symbol]'
    return name_of


def lifted_functions(path):
    """A Windows executable's lifted functions without its PDB: [(start, end, guest address, others)] by RVA.

    The lifted code's table of functions is a run of 16-byte entries {guest address, 0, host
    function's address}, the guest addresses rising; each host function's extent comes from
    .pdata, and so do the parts the compiler split off it: those whose unwind information is
    chained (UNW_FLAG_CHAININFO), followed back to the function they belong to. An extent that
    is not chained to a lifted function is another function (a runtime one placed after a lifted
    function that identical-code folding put among the runtime's), so it is left unnamed. A leaf
    function has no .pdata entry: it runs to the next function start that is known. Where
    identical-code folding left several lifted functions one host function, the lowest guest
    address names it and "others" counts the rest."""
    import struct
    with open(path, 'rb') as image:
        data = image.read()
    if data[:2] != b'MZ':
        return []
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    sections, optional = struct.unpack_from('<H', data, pe + 6)[0], struct.unpack_from('<H', data, pe + 20)[0]
    image_base = struct.unpack_from('<Q', data, pe + 24 + 24)[0]
    table = {}
    for i in range(sections):
        h = pe + 24 + optional + 40 * i
        table[data[h:h + 8].rstrip(b'\0')] = struct.unpack_from('<IIII', data, h + 8)  # size, rva, raw size, raw offset
    if b'.pdata' not in table or b'.rdata' not in table:
        return []
    size, _, _, raw = table[b'.rdata']
    best, run, last = [], [], 0
    for at in range(raw, raw + size - 16, 8):
        guest, zero, host = struct.unpack_from('<IIQ', data, at)
        ok = 0x80000000 <= guest < 0x81800000 and zero == 0 and image_base < host < image_base + (1 << 31)
        if ok and run and guest > last and at == run[-1][0] + 16:
            run.append((at, guest, host - image_base))
        elif ok and not (run and at < run[-1][0] + 16):
            if len(run) > len(best):
                best = run
            run = [(at, guest, host - image_base)]
        elif not ok and run and at >= run[-1][0] + 16:
            if len(run) > len(best):
                best = run
            run = []
        if ok:
            last = guest
    if len(run) > len(best):
        best = run
    if len(best) < 16:
        return []
    starts = sorted((rva, guest) for _, guest, rva in best)
    sections = sorted((rva, rva + max(virtual, raw_size), raw_offset) for virtual, rva, raw_size, raw_offset in table.values())

    def file_offset(rva, length):
        for low, high, raw_offset in sections:
            if low <= rva and rva + length <= high and raw_offset + (rva - low) + length <= len(data):
                return raw_offset + (rva - low)
        return None

    def owner(begin, unwind):
        # The start of the function an extent belongs to: its own, or that of the entry its
        # chained unwind information names, followed to the end of the chain.
        for _ in range(32):
            at = file_offset(unwind, 4)
            if at is None or not data[at] >> 3 & 0x4:
                return begin
            chained = file_offset(unwind + 4 + 2 * ((data[at + 2] + 1) & ~1), 12)
            if chained is None:
                return None
            begin, _, unwind = struct.unpack_from('<III', data, chained)
        return None

    size, _, _, raw = table[b'.pdata']
    extents = sorted(struct.unpack_from('<III', data, o) for o in range(raw, raw + size - 11, 12) if struct.unpack_from('<I', data, o)[0])
    guests = {}
    for rva, guest in starts:
        guests.setdefault(rva, []).append(guest)
    out = []
    for begin, end, unwind in extents:
        start = owner(begin, unwind)
        if start in guests:
            out.append((begin, end, guests[start][0], len(guests[start]) - 1))
    known = sorted({begin for begin, _, _ in extents} | set(guests))
    named = {begin for begin, _, _, _ in out}
    for rva, folded in guests.items():
        i = bisect.bisect_right(known, rva)
        if rva not in named and i < len(known):
            out.append((rva, known[i], folded[0], len(folded) - 1))
    out.sort()
    return out


def dbghelp_resolver():
    # Each module the run had is loaded at its address in the run, so the samples' addresses
    # are looked up as they are.
    import ctypes
    from ctypes import wintypes as w

    if any(hi - lo > 0xFFFFFFFF for lo, hi, _, _ in maps):
        raise ValueError("a Windows module is larger than the DbgHelp size field")

    class SymbolInfo(ctypes.Structure):
        _fields_ = [('SizeOfStruct', w.ULONG), ('TypeIndex', w.ULONG), ('Reserved', ctypes.c_uint64 * 2), ('Index', w.ULONG),
                    ('Size', w.ULONG), ('ModBase', ctypes.c_uint64), ('Flags', w.ULONG), ('Value', ctypes.c_uint64),
                    ('Address', ctypes.c_uint64), ('Register', w.ULONG), ('Scope', w.ULONG), ('Tag', w.ULONG),
                    ('NameLen', w.ULONG), ('MaxNameLen', w.ULONG), ('Name', ctypes.c_wchar * 1)]

    dbghelp = ctypes.WinDLL('dbghelp')
    dbghelp.SymInitializeW.argtypes = [w.HANDLE, w.LPCWSTR, w.BOOL]
    dbghelp.SymLoadModuleExW.argtypes = [w.HANDLE, w.HANDLE, w.LPCWSTR, w.LPCWSTR, ctypes.c_uint64, w.DWORD, ctypes.c_void_p, w.DWORD]
    dbghelp.SymLoadModuleExW.restype = ctypes.c_uint64
    dbghelp.SymFromAddrW.argtypes = [w.HANDLE, ctypes.c_uint64, ctypes.POINTER(ctypes.c_uint64), ctypes.c_void_p]
    dbghelp.SymSetOptions(0x2 | 0x200 | 0x80000)  # SYMOPT_UNDNAME, FAIL_CRITICAL_ERRORS, NO_PROMPTS
    process = w.HANDLE(0x51F0)  # any value: no process is read
    if not dbghelp.SymInitializeW(process, os.path.dirname(os.path.abspath(exe)), False):
        raise ValueError(f"DbgHelp initialization failed for {exe}")
    exe_path = os.path.normcase(os.path.abspath(exe))
    exe_name = os.path.basename(exe_path)
    modules = []
    has_executable = False
    for lo, hi, offset, path in maps:
        normalized = os.path.normcase(os.path.abspath(path))
        if (normalized == exe_path or same_image(path, exe)
                or (lo == base and not os.path.isfile(path) and os.path.basename(normalized) == exe_name)):
            path = exe
            has_executable = True
        modules.append((lo, hi, offset, path))
    if not has_executable:
        end = min((lo for lo, _, _, _ in modules if lo > base), default=base + (1 << 30))
        modules.append((base, min(end, base + (1 << 30)), 0, exe))
    starts = sorted((lo, hi, path) for lo, hi, _, path in modules)
    addresses = [lo for lo, _, _ in starts]
    for lo, hi, _, path in modules:
        dbghelp.SymLoadModuleExW(process, None, path, None, lo, hi - lo, None, 0)
    lifted, lifted_starts = [], []
    if not os.path.exists(os.path.splitext(exe)[0] + '.pdb'):
        lifted = lifted_functions(exe)
        lifted_starts = [b for b, _, _, _ in lifted]
        print(f'(no {os.path.splitext(os.path.basename(exe))[0]}.pdb beside the executable: {len(lifted)} lifted functions named from its own table,'
              ' the rest from exports only; build with -DQILIN_PROFILE_SYMBOLS=ON for all)', file=sys.stderr)
    buffer = ctypes.create_string_buffer(ctypes.sizeof(SymbolInfo) + 2 * 2048)
    info = ctypes.cast(buffer, ctypes.POINTER(SymbolInfo)).contents
    cache = {}

    def name_of(a):
        if a in cache:
            return cache[a]
        i = bisect.bisect_right(addresses, a) - 1
        module = starts[i][2] if i >= 0 and a < starts[i][1] else None
        ctypes.memset(buffer, 0, ctypes.sizeof(SymbolInfo))
        info.SizeOfStruct = ctypes.sizeof(SymbolInfo)
        info.MaxNameLen = 2048
        displacement = ctypes.c_uint64(0)
        name = None
        if module and dbghelp.SymFromAddrW(process, a, ctypes.byref(displacement), buffer):
            name = ctypes.wstring_at(ctypes.addressof(info) + SymbolInfo.Name.offset, min(info.NameLen, 2047))
        if lifted and module and same_image(module, exe):
            j = bisect.bisect_right(lifted_starts, a - base) - 1
            if j >= 0 and a - base < lifted[j][1]:
                _, _, guest, others = lifted[j]
                name = f'qilin::gen::fn_{guest:08X}' + (f' (and {others} identical, folded together)' if others else '')
        if module is None:
            name = '[outside every module: generated code]'
        elif not same_image(module, exe):
            name = f'[{os.path.basename(module)}] {name or "?"}'
        elif name is None:
            name = '[the executable, no symbol]'
        cache[a] = name
        return name

    class Line(ctypes.Structure):
        _fields_ = [('SizeOfStruct', w.DWORD), ('Key', ctypes.c_void_p), ('LineNumber', w.DWORD), ('FileName', ctypes.c_wchar_p), ('Address', ctypes.c_uint64)]
    dbghelp.SymGetLineFromAddrW64.argtypes = [w.HANDLE, ctypes.c_uint64, ctypes.POINTER(w.DWORD), ctypes.POINTER(Line)]

    def line_of(a):
        line = Line()
        line.SizeOfStruct = ctypes.sizeof(Line)
        if dbghelp.SymGetLineFromAddrW64(process, a, ctypes.byref(w.DWORD(0)), ctypes.byref(line)) and line.FileName:
            return f'{os.path.basename(line.FileName)}:{line.LineNumber}'
        return ''
    global source_line
    source_line = line_of
    return name_of


def source_line(_):  # (where the resolver knows no lines)
    return ''


try:
    name_of = dbghelp_resolver() if windows else nm_resolver()
except (OSError, ValueError) as error:
    parser.error(str(error))


def thread_name(t):
    if t not in threads:
        return '?'
    tid, name = threads[t]
    if re.fullmatch(r'start@(?:0x)?[0-9a-fA-F]+', name):
        name = f'started in {name_of(int(name[6:], 16))}'
    return f'{name} (tid {tid})'


counts, per_thread, total = {}, {}, 0
for t, a, n in raw:
    name = name_of(a)
    total += n
    counts[name] = counts.get(name, 0) + n
    d = per_thread.setdefault(t, {})
    d[name] = d.get(name, 0) + n
def hottest(entries):
    return sorted(entries.items(), key=lambda entry: (-entry[1], entry[0]))


print(f'{total} samples')
for name, n in hottest(counts)[:top]:
    print(f'{100 * n / total:6.2f}%  {name[:150]}')
groups = {}
for name, n in counts.items():
    g = 'lifted guest code' if name.startswith('qilin::gen::fn_') else name
    groups[g] = groups.get(g, 0) + n
print('--- grouped')
for name, n in hottest(groups)[:10]:
    print(f'{100 * n / total:6.2f}%  {name[:150]}')
print('--- by thread')
for t, d in sorted(per_thread.items(), key=lambda x: (-sum(x[1].values()), x[0])):
    n = sum(d.values())
    if n * 200 < total:
        continue
    lifted = sum(v for k, v in d.items() if k.startswith('qilin::gen::fn_'))
    print(f'{100 * n / total:6.2f}%  thread {t}: {thread_name(t)}; lifted guest code {100 * lifted / n:.0f}% of it')
    for name, v in hottest(d)[:per_thread_top]:
        print(f'          {100 * v / n:6.2f}%  {name[:130]}')


def callers_of(text):
    # (A return address is just past its call: one byte back is still in the caller, and in the call's own line.)
    chains, lines, found = {}, {}, 0
    for t, n, addresses in stacks:
        names = [name_of(a - 1 if i else a) for i, a in enumerate(addresses)]
        if text not in names[0]:
            continue
        found += n
        library = re.match(r'\[[^\]]*\]', names[0])
        rest = [name for name in names[1:] if not (library and name.startswith(library.group()))]
        key = (threads.get(t, ('', '?'))[1][:24], names[0], tuple(name[:70] for name in rest[:args.depth]))
        chains[key] = chains.get(key, 0) + n
        own = next((a - 1 if i else a for i, a in enumerate(addresses) if not names[i].startswith('[')), None)
        line = source_line(own) if own is not None else ''
        if line:
            lines[line] = lines.get(line, 0) + n
    print(f'--- callers of "{text}": {found} samples, {100 * found / total:.2f}%')
    for (thread, name, chain), n in hottest(chains)[:top]:
        print(f'{100 * n / total:6.2f}%  {name[:60]} [{thread}] < ' + ' < '.join(chain))
    for line, n in hottest(lines)[:top]:  # the first frame of the executable's own
        print(f'{100 * n / total:6.2f}%  at {line}')


for text in args.callers:
    callers_of(text)
