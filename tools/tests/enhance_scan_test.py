import contextlib
import io
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "analysis"))
import enhance_scan as scan


class EnhancementScanTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.source = self.root / "main.dol"
        image = bytearray(0x128)
        for at, value in ((0, 0x100), (28, 0x120), (0x48, 0x80000100), (0x64, 0x80002000),
                          (0x90, 0x20), (0xAC, 8), (0xD8, 0x80003000), (0xDC, 8), (0xE0, 0x80000100)):
            struct.pack_into(">I", image, at, value)
        struct.pack_into(">5I", image, 0x100, 0x48000005, 0x3C208000, 0x3C408005, 0x3DA08004, 0x4E800020)
        struct.pack_into(">d", image, 0x120, 1.0)
        self.source.write_bytes(image)
        self.dol = scan.Dol(self.source)
        self.syms = scan.Symbols(None)

    def cli(self, *args):
        return subprocess.run([sys.executable, "-B", scan.__file__, "--dol", str(self.source), *args],
                              capture_output=True, text=True, timeout=60)

    def instructions(self, *items):
        return [(0x80000140 + index * 4, name, args) for index, (name, args) in enumerate(items)]

    def test_effective_addresses_follow_dol_register_bases_and_update_memory_ops(self):
        insns = self.instructions(("lwz", "r5, 16(r13)"), ("lwz", "r7, 20(r2)"),
                                  ("addis", "r3, r0, -32768"), ("stwu", "r9, 4(r3)"),
                                  ("lwz", "r4, 4(r3)"), ("addis", "r0, r0, -32768"),
                                  ("lwz", "r7, 4(r0)"), ("addis", "r21, r0, -32768"),
                                  ("lmw", "r20, 0(r3)"), ("lwz", "r7, 4(r21)"))
        self.assertEqual(list(scan.effective(insns, self.syms, self.dol.bases)),
                         [(0, 0x80040010, "lwz"), (1, 0x80050014, "lwz"), (3, 0x80000004, "stwu"),
                          (4, 0x80000008, "lwz"), (6, 4, "lwz"), (8, 0x80000004, "lmw")])
        first = [(0x80000000, "addis", "r4,r0,-32768"), (0x80000020, "lwz", "r3,4(r4)")]
        self.assertEqual(list(scan.effective(first, self.syms, self.dol.bases)), [])

    def test_field_holders_drop_overwritten_volatile_and_noncontiguous_values(self):
        first = self.instructions(("lwz", "r4, 8(r13)"), ("stw", "r3, 24(r4)"),
                                  ("addi", "r4,r0,0"), ("stw", "r3, 24(r4)"),
                                  ("lwz", "r4, 8(r13)"), ("bla", "0x80000300"), ("stw", "r3, 24(r4)"),
                                  ("lwz", "r4, 8(r13)"))
        first.append((0x80000400, "stw", "r3, 24(r4)"))
        with contextlib.redirect_stdout(io.StringIO()) as output:
            scan.cmd_field(self.dol, first, self.syms, ["24", "80040008"])
        self.assertEqual(len(output.getvalue().splitlines()), 1)
        self.assertTrue(output.getvalue().startswith("80000144"))

    def test_listing_validation_and_order(self):
        listing = self.root / "listing.txt"
        listing.write_text("\ufeff80002004\t60000000\tori r0,r0,0\n80002000 4E800020 bclr 20,lt,0\n",
                           encoding="utf-8")
        self.assertEqual(scan.listing(listing)[0], (0x80002000, "bclr", "20,lt,0"))
        listing.write_text("80002000 60000000 nop\n80002000 60000000 nop\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "listing.txt:2: unaligned or duplicate"):
            scan.listing(listing)
        listing.write_text("80002000 unknown\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "listing.txt:1: malformed"):
            scan.listing(listing)
        listing.write_text("\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "no instructions"):
            scan.listing(listing)

    def test_symbol_diagnostics_and_reference_deduplication(self):
        path = self.root / "symbols.txt"
        path.write_text("\ufeff  # comment\n80000140 000004 fixture\n", encoding="utf-8")
        self.assertEqual(scan.Symbols(path).name(0x80000140), "fixture")
        path.write_text("invalid 000004 fixture\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "symbols.txt:1: expected a symbol"):
            scan.Symbols(path)
        instructions = self.instructions(("lwz", "r5, 16(r13)"))
        with contextlib.redirect_stdout(io.StringIO()) as output:
            scan.cmd_refs(self.dol, instructions, self.syms, ["80040000-80040020", "80040010"])
        self.assertEqual(len(output.getvalue().splitlines()), 1)
        with self.assertRaisesRegex(ValueError, "invalid reference range"):
            scan.cmd_refs(self.dol, instructions, self.syms, ["80040020-80040000"])

    def test_word_command_and_dol_validation(self):
        result = self.cli("words", "80003000", "3")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("80003000  (not in the file: BSS)", result.stdout)
        self.assertIn("80003008  (not mapped)", result.stdout)
        self.assertEqual(self.cli("words", "80003000").returncode, 2)
        self.assertIn("--insns is required", self.cli("callers", "80003000").stderr)
        self.assertIn("word range is empty or outside", self.cli("words", "fffffffc", "2").stderr)
        data = self.source.read_bytes()
        self.source.write_bytes(data[:-1])
        self.assertIn("outside the image", self.cli("words", "80003000", "1").stderr)

    def test_finite_arithmetic_and_matching_float_and_double_at_the_same_address(self):
        self.assertAlmostEqual(scan.finite_number("608/448"), 608 / 448)
        self.assertAlmostEqual(scan.finite_number("-(2 + 3)/4"), -1.25)
        for value in ("1/0", "1e999", "sqrt(4)", "1" * 129):
            with self.subTest(value=value), self.assertRaises(ValueError):
                scan.finite_number(value)
        with contextlib.redirect_stdout(io.StringIO()) as output:
            scan.cmd_floats(self.dol, [], self.syms, ["1", "1.875", "0"])
        result = output.getvalue()
        self.assertIn("80002000 float 1.875", result)
        self.assertIn("80002000 double 1", result)
        with self.assertRaisesRegex(ValueError, "nonnegative"):
            scan.cmd_floats(self.dol, [], self.syms, ["1~-1"])

    def test_callers_report_absolute_and_conditional_linked_targets(self):
        instructions = self.instructions(("bcl", "20,lt,0x80001000"),
                                         ("bla", "0x80001000"),
                                         ("ba", "0x80001000"))
        with contextlib.redirect_stdout(io.StringIO()) as output:
            scan.cmd_callers(self.dol, instructions, self.syms, ["80001000"])
        self.assertIn("; 3", output.getvalue())


if __name__ == "__main__":
    unittest.main()
