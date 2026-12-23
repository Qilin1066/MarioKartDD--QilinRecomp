import io
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "analysis"))
import dspdis


class DspDisassemblerTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.home = Path(work.name)
        self.input = self.home / "input"

    def invoke(self, *options):
        return subprocess.run([sys.executable, "-B", dspdis.__file__, str(self.input), *options],
                              capture_output=True, text=True, timeout=60)

    def test_word_listing_labels_and_hardware_stats(self):
        data = struct.pack(">15H", 0x029F, 6, 0x02BF, 6, 0x1101, 6, 0x7400,
                           0x16FB, 0x1234, 0x02BF, 0x8000, 0x02BF, 0x9000, 0x1101, 0x8001)
        out = io.StringIO()
        dspdis.write_listing(data, 0, True, out)
        text = out.getvalue()
        self.assertIn("sub_0006:\n", text)
        self.assertIn("incm $ac0.m  ; loop end", text)
        self.assertIn("FFFB DIRQ", text)
        self.assertIn("; ROM references: 1\n", text)
        self.assertIn(";   0009 call 0x8000", text)
        self.assertNotIn(";   000b call 0x9000", text)
        self.assertNotIn(";   000d bloopi", text)

    def test_binary_input_checks_and_path_alias(self):
        for data in (b"", b"\x00", b"\x00\x21\xff"):
            self.input.write_bytes(data)
            result = self.invoke()
            self.assertEqual(result.returncode, 1)
            self.assertIn("nonempty sequence of whole 16-bit words", result.stderr)
        self.input.write_bytes(b"\0\0\0\x21")
        beyond = self.invoke("--base", "ffff")
        self.assertIn("available DSP word address space", beyond.stderr)
        invalid = self.invoke("--base", "10000")
        self.assertIn("--base: hexadecimal value exceeds", invalid.stderr)
        result = self.invoke("-o", str(self.input))
        self.assertIn("output overlaps", result.stderr)
        self.assertEqual(self.input.read_bytes(), b"\0\0\0\x21")

    def test_text_input_diagnostics_and_output(self):
        self.input.write_text("\ufeff0x0021 ; halt\n0000\n", encoding="utf-8")
        output = self.home / "nested" / "listing.txt"
        result = self.invoke("--words", "--base", "0xFFFE", "-o", str(output))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("fffe  0021", output.read_text(encoding="utf-8"))
        self.assertIn("ffff  0000", output.read_text(encoding="utf-8"))
        for bad in ("bogus", "10000", "-1"):
            self.input.write_text(f"0000\n{bad}\n", encoding="utf-8")
            result = self.invoke("--words", "-o", str(output))
            self.assertEqual(result.returncode, 1)
            self.assertIn(f"{self.input}:2", result.stderr)
            self.assertIn("fffe  0021", output.read_text(encoding="utf-8"))
        mixed = self.invoke("--words", "--dol", "80000000", "2")
        self.assertEqual(mixed.returncode, 2)

    def test_dol_reads_require_a_complete_mapped_section(self):
        data = bytearray(0x104)
        for offset, value in ((0, 0x100), (0x48, 0x80000000), (0x90, 4)):
            struct.pack_into(">I", data, offset, value)
        data[0x100:] = b"\0\x21\0\0"
        self.input.write_bytes(data)
        valid = self.invoke("--dol", "80000000", "2")
        self.assertEqual(valid.returncode, 0, valid.stderr)
        self.assertIn("0021       halt", valid.stdout)
        outside = self.invoke("--dol", "80000002", "4")
        self.assertIn("not inside one section", outside.stderr)
        self.input.write_bytes(data[:-1])
        truncated = self.invoke("--dol", "80000000", "4")
        self.assertIn("DOL section 0 is outside the image", truncated.stderr)
        self.input.write_bytes(data[:32])
        header = self.invoke("--dol", "80000000", "2")
        self.assertIn("incomplete DOL header", header.stderr)


if __name__ == "__main__":
    unittest.main()
