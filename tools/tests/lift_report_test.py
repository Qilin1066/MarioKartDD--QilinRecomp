"""tools/analysis/lift_report.py: what it counts, the sizes it reads from object files, and its verdict."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/analysis"))
import lift_report  # noqa: E402

CODE = """#include "qilin/rt/cpu.hpp"
namespace qilin::gen {
void fn_80003100(Cpu& c);
void fn_80003200(Cpu& c);

void fn_80003100(Cpu& c) {
    uint32_t r3 = c.r[3];
    const Mem m{c.mem, c};
    r3 = read32(m, r3 + 4u);
    c.r[3] = r3; fn_80003200(c); r3 = c.r[3];
}

static void fn_80003200_d(Cpu& c) {
    c.ps0[1] = fp::add(c.ps0[1], c.ps0[2]);
}

void fn_80003200(Cpu& c) { c.hooks->replaced(c, 0x80003200u); }
}
"""


def elf(functions):
    """An ELF64 object with these {name: size} functions: a symbol table (section 1) and its names (2)."""
    names, table = b"\0", bytes(24)
    for name, size in functions.items():
        table += struct.pack("<IBBHQQ", len(names), 0x12, 0, 1, 0, size)
        names += name.encode() + b"\0"
    table += struct.pack("<IBBHQQ", 0, 0x11, 0, 1, 0, 999)  # an object, not a function
    head = 64
    sections = bytes(64)
    sections += struct.pack("<IIQQQQIIQQ", 0, 2, 0, 0, head, len(table), 2, 0, 8, 24)
    sections += struct.pack("<IIQQQQIIQQ", 0, 3, 0, 0, head + len(table), len(names), 0, 0, 1, 0)
    header = b"\x7fELF\x02\x01\x01" + bytes(9) + struct.pack("<HHIQQQIHHHHHH", 1, 62, 1, 0, 0, head + len(table) + len(names), 0, 64, 0, 0, 64, 3, 2)
    return header + table + names + sections


def coff(functions, length, big=False):
    """A COFF object with one section of `length` bytes and functions at these {name: offset}."""
    entry = "<8sIiHBB" if big else "<8sIhHBB"
    names, symbols = b"", b""
    for name, at in functions.items():
        raw = name.encode()
        if len(raw) > 8:
            raw = struct.pack("<II", 0, 4 + len(names))
            names += name.encode() + b"\0"
        symbols += struct.pack(entry, raw, at, 1, 0x20, 2, 1) + bytes(struct.calcsize(entry))  # and one auxiliary record
    section = b".text\0\0\0" + struct.pack("<IIIIIIHHI", 0, 0, length, 0, 0, 0, 0, 0, 0)
    if big:
        header = struct.pack("<HHHHI16sIIIIIII", 0, 0xFFFF, 2, 0x8664, 0, bytes(16), 0, 0, 0, 0, 1, 56 + 40, 2 * len(functions))
    else:
        header = struct.pack("<HHIIIHH", 0x8664, 1, 0, 20 + 40, 2 * len(functions), 0, 0)
    return header + section + symbols + struct.pack("<I", 4 + len(names)) + names


class LiftReportTest(unittest.TestCase):
    def test_counts(self):
        found = lift_report.measure(CODE)
        self.assertEqual(set(found), {"fn_80003100", "fn_80003200"})
        first, second = found["fn_80003100"], found["fn_80003200"]
        self.assertEqual({c: first[c] for c in lift_report.COLUMNS}, {"statements": 6, "state": 3, "memory": 1, "calls": 1})
        # The rare half and the entry are one function; a hook isn't the guest's state.
        self.assertEqual({c: second[c] for c in lift_report.COLUMNS}, {"statements": 2, "state": 3, "memory": 0, "calls": 0})

    def test_object_files(self):
        sizes = {"_ZN5qilin3gen11fn_80003100ERNS_2rt3CpuE": 64, "_ZN5qilin3gen11fn_80003200ERNS_2rt3CpuE": 16}
        self.assertEqual(dict(lift_report.object_sizes(elf(sizes))), sizes)
        for big in (False, True):
            with self.subTest(big=big):
                found = lift_report.object_sizes(coff({"a_long_name_1": 0, "short": 0x40, "a_long_name_2": 0x50}, 0x100, big))
                self.assertEqual(dict(found), {"a_long_name_1": 0x40, "short": 0x10, "a_long_name_2": 0xB0})
        with self.assertRaises(ValueError):
            lift_report.object_sizes(b"MZ" + bytes(100))

    def test_a_worse_lift_fails(self):
        with tempfile.TemporaryDirectory() as folder:
            old, new = Path(folder, "old"), Path(folder, "new")
            for path, text in ((old, CODE), (new, CODE.replace("    r3 = read32", "    r3 = read32(m, r3 + 8u);\n    r3 = read32"))):
                path.mkdir()
                (path / "lifted_000.cpp").write_text(text, encoding="utf-8")

            def run(*arguments):
                return subprocess.run([sys.executable, str(ROOT / "tools/analysis/lift_report.py"), *map(str, arguments)],
                                      capture_output=True, text=True, timeout=60)
            worse = run(old, new, "--all", "--fail-over", "5")
            self.assertEqual(worse.returncode, 1, worse.stdout + worse.stderr)
            self.assertIn("worse by more than 5%: statements, memory", worse.stdout)
            self.assertEqual(run(new, old, "--all", "--fail-over", "5").returncode, 0)
            self.assertEqual(run(old, old, "--all", "--fail-over", "0").returncode, 0)
            self.assertEqual(run(Path(folder), "--all").returncode, 2)


if __name__ == "__main__":
    unittest.main()
