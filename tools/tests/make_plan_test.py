from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "analysis"))
import make_plan


class PlanGenerationTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.dol_path = self.root / "main.dol"
        self.symbols_path = self.root / "symbols.txt"
        self.sections = [(0x80003100, 0x20), (0x80003200, 0x20)]
        image = bytearray(0x140)
        for slot, (address, size) in enumerate(self.sections):
            offset = 0x100 + slot * 0x20
            for field, value in ((0, offset), (0x48, address), (0x90, size)):
                struct.pack_into(">I", image, field + 4 * slot, value)
            for position in range(offset, offset + size, 4):
                struct.pack_into(">I", image, position, 0x60000000)
        self.dol_path.write_bytes(image)
        self.dol = make_plan.gcdol.Dol(self.dol_path)

    def symbol(self, offset=0, size=4, name="main", lib="OsakoS.a", obj="sample.cpp"):
        return (self.sections[0][0] + offset, size, name, lib, obj, "A")

    def cli(self, *options):
        return subprocess.run([sys.executable, "-B", make_plan.__file__, "--symbols", str(self.symbols_path),
                               "--dol", str(self.dol_path), *options], capture_output=True, text=True, timeout=60)

    def test_wrap_at_section_end_restores_the_surrounding_library(self):
        wrap = self.symbol(offset=4, size=8, name="calc__7LogoAppFv")
        other_section = self.symbol(offset=0x100, name="next")
        for symbols in ([wrap], [wrap, other_section]):
            with self.subTest(symbols=symbols):
                rows = make_plan.build(symbols, self.dol)
                self.assertEqual(rows[0][:3], (0x80003104, 0x8000310C, "wrap"))
                self.assertEqual(rows[1][:3], (0x8000310C, 0x80003120, "lift"))

    def test_wrap_after_locale_padding_starts_at_its_symbol(self):
        special = self.symbol(name="localize", lib="-", obj="kartLocale.o")
        wrap = self.symbol(offset=0x10, size=8, name="calc__7LogoAppFv")
        rows = make_plan.build([special, wrap], self.dol)
        self.assertEqual([row[:3] for row in rows],
                         [(0x80003100, 0x80003104, "lift"), (0x80003104, 0x80003110, "lift"),
                          (0x80003110, 0x80003118, "wrap"), (0x80003118, 0x80003120, "lift")])

    def test_validation(self):
        for rows, reason in (([], "no functions"),
                             ([self.symbol(size=0)], "nonempty"),
                             ([self.symbol(offset=1)], "word-aligned"),
                             ([self.symbol(size=8), self.symbol(offset=4)], "symbols overlap"),
                             ([self.symbol(offset=0x1C, size=8)], "outside the DOL"),
                             ([self.symbol(offset=0x40)], "outside the DOL"),
                             ([self.symbol(lib="missing.a")], "no decision for library"),
                             ([self.symbol(lib="Dolphin.a")], "no .init decision"),
                             ([self.symbol(lib="JSystemV.a")], "no JSystem sub-library")):
            with self.subTest(reason=reason, rows=rows), self.assertRaisesRegex(ValueError, reason):
                make_plan.build(rows, self.dol)

    def test_output_preserves_sources_and_previous_result(self):
        self.symbols_path.write_text("80003100 000004 main OsakoS.a sample.cpp A\n", encoding="utf-8")
        before = self.dol_path.read_bytes()
        for path in (self.dol_path, self.symbols_path):
            result = self.cli("-o", str(path))
            self.assertEqual(result.returncode, 1)
            self.assertIn("output overlaps", result.stderr)
        self.assertEqual(self.dol_path.read_bytes(), before)
        output = self.root / "result" / "plan.tsv"
        result = self.cli("-o", str(output))
        self.assertEqual(result.returncode, 0, result.stderr)
        previous = output.read_bytes()
        self.assertIn(b"80003100\t80003120\tlift\t", previous)
        self.symbols_path.write_text("80003100 000000 main OsakoS.a sample.cpp A\n", encoding="utf-8")
        result = self.cli("-o", str(output))
        self.assertEqual(result.returncode, 1)
        self.assertEqual(output.read_bytes(), previous)
        self.assertEqual(list(output.parent.iterdir()), [output])


if __name__ == "__main__":
    unittest.main()
