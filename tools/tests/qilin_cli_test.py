import json
import os
import shutil
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from time import monotonic, sleep
import unittest


QILIN = Path(sys.argv.pop(1)).resolve()


class QilinCliTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.words = struct.pack(">II", 0x38600001, 0x4E800020)
        self.input = self.root / "-words.bin"
        self.input.write_bytes(self.words)

    def run_cli(self, *args):
        return subprocess.run([QILIN, *args], cwd=self.root, capture_output=True, text=True, encoding="utf-8",
                              errors="replace", timeout=60)

    def test_cmd_flags_and_dash_prefixed_input(self):
        compiled = self.run_cli("disasm", "--base", "0x80000000", "--", self.input.name)
        self.assertEqual(compiled.returncode, 0, compiled.stderr)
        self.assertIn("80000000 38600001", compiled.stdout)
        for options, diagnostic in ((("--json", "unused.json"), "does not take --json"),
                                    (("--out", "one", "-o", "two"), "given more than once"),
                                    (("--base", "0x"), "not a number: 0x")):
            with self.subTest(options=options):
                run = self.run_cli("disasm", self.input, *options)
                self.assertNotEqual(run.returncode, 0)
                self.assertIn(diagnostic, run.stderr)

    def test_identify_reports_malformed_options_in_json(self):
        run = self.run_cli("identify", "--json", "--build", "--")
        self.assertEqual(run.returncode, 2)
        self.assertIn("--build needs the title", json.loads(run.stdout)["message"])
        run = self.run_cli("identify", "--json", "--", self.input.name)
        self.assertEqual(run.returncode, 2)
        self.assertNotIn("unexpected argument", json.loads(run.stdout)["message"])
        run = self.run_cli("identify", self.input, "--json", "--json")
        self.assertEqual(run.returncode, 2)
        self.assertIn("--json was given more than once", json.loads(run.stdout)["message"])

    def test_lift_keeps_its_dol_and_plan_when_they_match_generated_names(self):
        header = bytearray(256)
        for at, value in ((0, 256), (0x48, 0x80003100), (0x90, len(self.words)), (0xE0, 0x80003100)):
            struct.pack_into(">I", header, at, value)
        original = header + self.words
        dol = self.root / "table.cpp"
        dol.write_bytes(original)
        run = self.run_cli("lift", dol, "-o", self.root, "--files", "1")
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("would replace a source file", run.stderr)
        self.assertEqual(dol.read_bytes(), original)
        self.assertFalse((self.root / "functions.hpp").exists())
        target = self.root / "output"
        target.mkdir()
        plan = target / "lifted_000.cpp"
        original_plan = "80003100\t80003108\tlift\tfixture\n"
        plan.write_text(original_plan, encoding="utf-8")
        run = self.run_cli("lift", dol, "--plan", plan, "-o", target, "--files", "1")
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("would replace a source file", run.stderr)
        self.assertEqual(plan.read_text(encoding="utf-8"), original_plan)
        self.assertEqual(list(target.iterdir()), [plan])
        supplied = self.root / "separate.tsv"
        supplied.write_text(original_plan, encoding="utf-8-sig")
        run = self.run_cli("lift", dol, "--plan", supplied, "-o", self.root / "valid")
        self.assertEqual(run.returncode, 0, run.stderr)
        supplied.write_text("080003100\t80003108\tlift\tfixture\n", encoding="utf-8")
        run = self.run_cli("lift", dol, "--plan", supplied, "-o", self.root / "invalid")
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("up to 8 hex digits", run.stderr)
        self.assertFalse((self.root / "invalid").exists())

    def test_input_cut_short_during_disassembly_preserves_complete_listing(self):
        source = self.root / "large.bin"
        with source.open("wb") as stream:
            stream.truncate(8 * 1024 * 1024)
        listing = self.root / "existing.txt"
        listing.write_text("previous listing", encoding="utf-8")
        with (self.root / "console.log").open("wb") as console:
            run = subprocess.Popen([QILIN, "disasm", source, "-o", listing], cwd=self.root,
                                   stdout=console, stderr=subprocess.STDOUT)
            try:
                deadline = monotonic() + 2
                while not list(self.root.glob(".qilin.tmp.write.*")) and run.poll() is None and monotonic() < deadline:
                    sleep(.002)
                self.assertTrue(list(self.root.glob(".qilin.tmp.write.*")))
                with source.open("r+b") as stream:
                    stream.truncate(32 * 1024 + 2)
                self.assertNotEqual(run.wait(timeout=60), 0)
            finally:
                if run.poll() is None:
                    run.terminate()
                    run.wait(timeout=1)
        self.assertEqual(listing.read_text(encoding="utf-8"), "previous listing")
        self.assertFalse(list(self.root.glob(".qilin.tmp.write.*")))

    @unittest.skipUnless(os.name == "nt", "Windows extended-length paths")
    def test_long_dol_listing_and_lift_paths(self):
        deep = self.root / ("a" * 125) / ("b" * 120)
        extended = Path("\\\\?\\" + str(deep))
        extended.mkdir(parents=True)
        self.addCleanup(shutil.rmtree, extended)
        header = bytearray(256)
        for at, value in ((0, 256), (0x48, 0x80003100), (0x90, len(self.words)), (0xE0, 0x80003100)):
            struct.pack_into(">I", header, at, value)
        (extended / "input.dol").write_bytes(header + self.words)
        (extended / "bytes.bin").write_bytes(self.words)
        (extended / "plan.tsv").write_text("80003100\t80003108\tlift\tfixture\n", encoding="utf-8")
        commands = (
            ("info", deep / "input.dol", "--json", deep / "info.json"),
            ("disasm", deep / "bytes.bin", "-o", deep / "listing.txt"),
            ("lift", deep / "input.dol", "--plan", deep / "plan.tsv", "-o", deep / "generated"),
        )
        for command in commands:
            with self.subTest(command=command[0]):
                run = self.run_cli(*command)
                self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn("38600001", (extended / "listing.txt").read_text(encoding="utf-8"))
        self.assertTrue((extended / "generated" / "functions.hpp").is_file())


if __name__ == "__main__":
    unittest.main()
