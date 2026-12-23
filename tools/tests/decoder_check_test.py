import os
import pathlib
import subprocess
import sys
import types
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "check"))
import verify_decoder as decoder


class DecoderCheckTest(unittest.TestCase):
    def tool_output(self, output):
        return mock.patch.object(decoder, "run_tool", return_value=types.SimpleNamespace(stdout=output))

    def test_qilin_listing(self):
        valid = "80004000\t60000000\tori r0,\tr0, 0\n"
        self.assertEqual(decoder.parse_qilin_rows(valid), [(decoder.BASE, 0x60000000, "ori r0,r0,0")])
        for row in ("80004001 60000000 nop", "80004000 100000000 nop", "100000000 60000000 nop",
                    "80004000 60000000"):
            with self.subTest(row=row), self.assertRaisesRegex(SystemExit, "malformed.*line 1"):
                decoder.parse_qilin_rows(row)
        with self.assertRaisesRegex(SystemExit, "repeated instruction address"):
            decoder.parse_qilin_rows(valid * 2)

    def test_qilin_sweep_validates_the_address_and_word(self):
        with self.tool_output("80004000 60000000 nop\n"):
            self.assertEqual(decoder.run_qilin("qilin", [0x60000000], decoder.BASE), ["nop"])
        for output in ("80004004 60000000 nop\n", "80004000 60000001 nop\n"):
            with self.subTest(output=output), self.tool_output(output):
                with self.assertRaisesRegex(SystemExit, "does not match the input"):
                    decoder.run_qilin("qilin", [0x60000000], decoder.BASE)
        with self.tool_output(""):
            with self.assertRaisesRegex(SystemExit, "disassembled 0 of 1"):
                decoder.run_qilin("qilin", [0x60000000], decoder.BASE)

    def test_objdump_requires_one_decoding_per_address(self):
        row = "80004000:\t60 00 00 00\tori\tr0, r0, 0\n"
        with self.tool_output(row):
            self.assertEqual(decoder.run_objdump("objdump", [0x60000000], decoder.BASE), ["ori r0,r0,0"])
        for output, message in (("", "omitted address"), (row * 2, "repeated address"),
                                (row.replace("80004000", "80004008"), "unexpected address"),
                                (row.replace("60 00", "61 00"), "different word"),
                                (row.replace("ori\tr0, r0, 0", ""), "omitted disassembly")):
            with self.subTest(message=message), self.tool_output(output):
                with self.assertRaisesRegex(SystemExit, message):
                    decoder.run_objdump("objdump", [0x60000000], decoder.BASE)

    def test_tool_errors_report_the_failing_step(self):
        with self.assertRaisesRegex(SystemExit, "cannot start missing test"):
            decoder.run_tool(["mock-decoder-executable-does-not-exist-7b8495"], "missing test")
        with self.assertRaisesRegex(SystemExit, "exit fixture exited with status 4: fixture diagnostic"):
            decoder.run_tool([sys.executable, "-c", "import sys; print('fixture diagnostic'); sys.exit(4)"],
                             "exit fixture")
        with mock.patch.object(decoder, "TOOL_TIMEOUT", 0.1):
            with self.assertRaisesRegex(SystemExit, "sleep fixture timed out"):
                decoder.run_tool([sys.executable, "-c", "import time; time.sleep(2)"], "sleep fixture")

    def test_explicit_objdump_must_exist(self):
        with mock.patch.dict(os.environ, {"OBJDUMP": "chosen-objdump"}):
            with mock.patch.object(decoder.shutil, "which", side_effect=lambda name: None if name == "chosen-objdump" else name):
                with self.assertRaisesRegex(SystemExit, "OBJDUMP is not an executable"):
                    decoder.find_objdump()

    def test_assembler_does_not_reuse_a_refused_object(self):
        def fixture(command, _label, **_kwargs):
            output = pathlib.Path(command[-1])
            self.assertEqual(command[1], "cc", "objcopy requires a newly written object")
            source = pathlib.Path(command[-3]).read_text(encoding="utf-8")
            if "refused" in source:
                output.write_bytes(b"leftover from the failed command")
                return types.SimpleNamespace(returncode=1, stderr="words.s:3:1: error: refused")
            self.assertFalse(output.exists())
            return types.SimpleNamespace(returncode=0)

        with mock.patch.object(decoder, "run_tool", side_effect=fixture):
            with self.assertRaisesRegex(SystemExit, "without writing an object"):
                decoder.assemble(["fixture"], ["nop", "refused"])

    def test_empty_coverage_fails_the_round_trip(self):
        with mock.patch.object(decoder, "assemble") as assembler:
            with mock.patch.object(sys, "stderr"):
                self.assertEqual(decoder.roundtrip(["fixture"], [(decoder.BASE, 0, ".long 0")]), 1)
                self.assertEqual(decoder.roundtrip(["fixture"], [(decoder.BASE, 0, "ps_add f0,f1,f2")]), 1)
            assembler.assert_not_called()

    def test_invalid_options(self):
        script = decoder.__file__
        for flags, message in ((["--sweep", "--per-xo", "0", "--per-primary", "0"], "sweep counts"),
                               (["--sweep", "--per-primary", "-1"], "sweep counts"),
                               (["--sweep", "--show", "-1"], "must be nonnegative"),
                               (["--dol", "test.dol", "--assembler", "  "], "requires a command"),
                               (["--dol", "test.dol", "--assembler", '"'], "invalid --assembler command")):
            with self.subTest(flags=flags):
                result = subprocess.run([sys.executable, "-B", script, "--qilin", "fixture", *flags],
                                        capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn(message, result.stderr)


if __name__ == "__main__":
    unittest.main()
