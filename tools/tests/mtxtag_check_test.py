from contextlib import redirect_stderr
import importlib.util
import io
from pathlib import Path
from subprocess import CompletedProcess, TimeoutExpired
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location(
    "mtxtag_check", Path(__file__).resolve().parents[1] / "check" / "mtxtag_check.py"
)
mtxtag = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mtxtag)


class MatrixTagCheckTest(unittest.TestCase):
    def test_renderer_must_exit_successfully_and_print_one_valid_record(self):
        cases = [
            (CompletedProcess([], 1, "mtxtag: 1002\n", "renderer failed"), "exit 1: renderer failed"),
            (CompletedProcess([], 0, "mtxtag: 1002\nmtxtag: 1002\n", ""), "exactly one"),
            (CompletedProcess([], 0, "mtxtag: invalid\n", ""), "invalid 'mtxtag:' hex"),
        ]
        for completed, expected in cases:
            with self.subTest(expected=expected), patch.object(mtxtag.subprocess, "run", return_value=completed):
                with self.assertRaisesRegex(ValueError, expected):
                    mtxtag.replacement_bytes("unused")
        completed = CompletedProcess([], 0, "mtxtag: 1002\n", "")
        with patch.object(mtxtag.subprocess, "run", return_value=completed):
            self.assertEqual(mtxtag.replacement_bytes("unused"), bytes.fromhex("1002"))

    def test_report_uses_actual_call_sizes_and_rejects_trailing_bytes(self):
        calls = [("first", 0, b"abc"), ("second", 3, b"defg")]
        self.assertTrue(mtxtag.compare_calls(calls, b"abcdefg"))
        stderr = io.StringIO()
        with redirect_stderr(stderr):
            self.assertFalse(mtxtag.compare_calls(calls, b"abcdef"))
            self.assertFalse(mtxtag.compare_calls(calls, b"abcdefgh"))
        self.assertIn("byte 6 (second, slot 3)", stderr.getvalue())
        self.assertIn("byte 7: the replacement wrote 1 extra bytes", stderr.getvalue())

    def test_runner_refuses_an_instruction_that_crosses_a_dol_section(self):
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / "fixture.dol"
            data = bytearray(0x106)
            for slot, offset, address, size in ((0, 0x100, 0x80000100, 2), (1, 0x102, 0x80000102, 4)):
                for field, value in ((0, offset), (0x48, address), (0x90, size)):
                    struct.pack_into(">I", data, field + 4 * slot, value)
            struct.pack_into(">I", data, 0x100, 0x4E800020)
            target.write_bytes(data)
            with self.assertRaisesRegex(ValueError, "no complete instruction"):
                mtxtag.run(mtxtag.Dol(target), 0x80000100, mtxtag.MATRIX_AT, 0)

    def test_out_of_range_matrix_read_names_the_instruction_and_address(self):
        dol = SimpleNamespace(u32=lambda _: 0x80A3FFFC, is_text=lambda _: True)
        with self.assertRaisesRegex(ValueError, "80000100: load at 805FFFFC"):
            mtxtag.run(dol, 0x80000100, mtxtag.MATRIX_AT, 0)

    def test_ori_zero_extends_the_low_immediate(self):
        words = [0x3C80CC01, 0x6005AB12, 0xB0A48000, 0x4E800020]
        dol = SimpleNamespace(u32=lambda address: words[(address - 0x80000100) // 4], is_text=lambda _: True)
        self.assertEqual(mtxtag.run(dol, 0x80000100, mtxtag.MATRIX_AT, 0), bytes.fromhex("AB12"))

    def test_pipe_stores_cannot_cross_or_misalign_the_port(self):
        for store, message in ((0x9085001F, "outside the pipe"), (0x90850001, "unaligned store")):
            words = [0x3CA0CC00, 0x60A58000, store, 0x4E800020]
            dol = SimpleNamespace(u32=lambda address: words[(address - 0x80000100) // 4], is_text=lambda _: True)
            with self.subTest(store=store), self.assertRaisesRegex(ValueError, message):
                mtxtag.run(dol, 0x80000100, mtxtag.MATRIX_AT, 0)
        words = [0x3CA0CC00, 0x60A58000, 0xE0030000, 0xF005001C, 0x4E800020]
        dol = SimpleNamespace(u32=lambda address: words[(address - 0x80000100) // 4], is_text=lambda _: True)
        with self.assertRaisesRegex(ValueError, "store to CC008020 is outside the pipe"):
            mtxtag.run(dol, 0x80000100, mtxtag.MATRIX_AT, 0)

    def test_reference_requires_complete_matrix_packets(self):
        with patch.object(mtxtag, "run", return_value=b""):
            with self.assertRaisesRegex(ValueError, "expected 53 FIFO bytes but the reference wrote 0"):
                mtxtag.reference_calls(None, "GM4E01")
        with patch.object(mtxtag, "run", return_value=bytes(53)):
            with self.assertRaisesRegex(ValueError, "expected XF packet"):
                mtxtag.reference_calls(None, "GM4E01")

    def test_reference_uses_the_selected_regional_loader_addresses(self):
        def packets(_dol, _entry, _matrix, slot):
            return bytes.fromhex("10000b") + (slot * 4).to_bytes(2, "big") + bytes(48)

        for build, gx in (("GM4E01", 0x800C20D8), ("GM4P01", 0x800C209C)):
            with self.subTest(build=build), patch.object(mtxtag, "run", side_effect=packets) as run:
                self.assertEqual(len(mtxtag.reference_calls(None, build)), 8)
                self.assertEqual([call.args[1] for call in run.call_args_list[:4]], [0x80067A64] * 4)
                self.assertEqual([call.args[1] for call in run.call_args_list[4:]], [gx] * 4)

    def test_render_test_lookup_and_timeout(self):
        result = CompletedProcess([], 0, "mtxtag: 1002\n", "")
        with patch.object(mtxtag.shutil, "which", return_value="fixture/path/renderer"):
            with patch.object(mtxtag.subprocess, "run", return_value=result) as call:
                mtxtag.replacement_bytes("renderer")
                self.assertEqual(call.call_args.args[0], ["fixture/path/renderer", "--mtxtag"])
        with patch.object(mtxtag.subprocess, "run", side_effect=TimeoutExpired("fixture", 5)):
            with self.assertRaisesRegex(ValueError, "matrix-tag test program timed out"):
                mtxtag.replacement_bytes("renderer")


if __name__ == "__main__":
    unittest.main()
