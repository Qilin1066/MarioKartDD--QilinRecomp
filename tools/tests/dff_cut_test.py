from contextlib import redirect_stderr
import importlib.util
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location(
    "dff_cut", Path(__file__).resolve().parents[1] / "analysis" / "dff_cut.py"
)
cutter = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cutter)


def capture():
    frame, fifo, updates = 128, 192, 208
    positions = (0, 2, 4, 5, 9)
    data = bytearray(updates + len(positions) * cutter.UPDATE.size + 1)
    struct.pack_into("<I", data, 0, 0x0D01F1F0)
    struct.pack_into("<QI", data, 60, frame, 1)
    struct.pack_into("<QI", data, frame, fifo, 10)
    struct.pack_into("<QI", data, frame + 20, updates, len(positions))
    data[fifo:fifo + 10] = bytes(range(10))
    for i, position in enumerate(positions):
        cutter.UPDATE.pack_into(data, updates + i * cutter.UPDATE.size, position, i, len(data) - 1, 1, 4)
    return data


class FifoCutTest(unittest.TestCase):
    def test_cut_repositions_updates_and_drops_updates_for_later_draws(self):
        data = capture()
        before = cutter.parse_writes("E0=8FF0FF")
        cutter.cut_frame(data, ("fifo", 2, 3, 0), {}, [0] * 6, before)
        fifo, _ = struct.unpack_from("<QI", data, 128)
        self.assertEqual(data[fifo:fifo + 10], b"\0\1" + before + b"\2\3\4")
        table, count = struct.unpack_from("<QI", data, 148)
        records = [cutter.UPDATE.unpack_from(data, table + i * cutter.UPDATE.size) for i in range(count)]
        self.assertEqual([(position, addr, kind) for position, addr, _, _, kind in records],
                         [(0, 0, 4), (7, 1, 4), (9, 2, 4)])

    def test_register_widths_cannot_overflow_into_adjacent_fields(self):
        self.assertEqual(cutter.parse_writes("E0=8FF0FF,xf100E=0000060B"),
                         bytes.fromhex("61 e0 8f f0 ff 10 00 00 10 0e 00 00 06 0b"))
        for bad in ("E0=1000000", "100=1", "xf10000=1", "xf1=100000000", "23=-1", "23"):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "invalid register write"):
                cutter.parse_writes(bad)

    def test_fifo_offsets_cannot_alias_the_header(self):
        for offset, header_value in ((128, 64), (148, 8)):
            data = capture()
            struct.pack_into("<Q", data, offset, header_value)
            with self.subTest(offset=offset), self.assertRaisesRegex(ValueError, "commands or memory update table"):
                cutter.cut_frame(data, ("fifo", 2, 3, 0), {}, [0] * 6, b"")
        data = capture()
        struct.pack_into("<Q", data, 208 + 8, 4)
        with self.assertRaisesRegex(ValueError, "memory update 1 is outside"):
            cutter.cut_frame(data, ("fifo", 2, 3, 0), {}, [0] * 6, b"")

    def test_cut_orders_updates_by_fifo_offset_and_preserves_ties(self):
        data = capture()
        for index, offset in enumerate((4, 2, 0, 2, 9)):
            struct.pack_into("<I", data, 208 + index * cutter.UPDATE.size, offset)
        cutter.cut_frame(data, ("fifo", 0, 5, 0), {}, [0] * 6, b"")
        table, count = struct.unpack_from("<QI", data, 148)
        records = [cutter.UPDATE.unpack_from(data, table + i * cutter.UPDATE.size) for i in range(count)]
        self.assertEqual([(position, address) for position, address, *_ in records], [(0, 2), (2, 1), (2, 3), (4, 0)])

    def test_cut_checks_actual_call_instruction_against_the_primitive_index(self):
        for command in (bytes(9), struct.pack(">BII", 0x40, 0x3000, 32), struct.pack(">BII", 0x40, 0x2000, 64)):
            data = capture()
            data[192:201] = command
            with self.subTest(command=command), self.assertRaisesRegex(ValueError, "call does not match"):
                cutter.cut_frame(data, ("dl", 0x2000, 3, 0), {0: (0x2000, 32)}, [0] * 6, b"")

    def test_bad_inputs_fail_without_replacing_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source, output = root / "frame.dff", root / "cut.dff"
            source.write_bytes(capture())
            output.write_bytes(b"previous output")
            sidecar = source.with_suffix(".dff.prims")
            sidecar.write_text("#header\n1 fifo 2 3\nxfb 0 0 0 0 0\n", encoding="utf-8-sig")
            stderr = io.StringIO()
            with patch.object(sys, "argv", ["dff_cut", str(source), "1", str(output)]), redirect_stderr(stderr):
                self.assertEqual(cutter.main(), 2)
                sidecar.write_text("1 fifo 2 3\nxfb 0 0 0 0 0 0\n", encoding="utf-8")
                damaged = capture()
                struct.pack_into("<Q", damaged, 128, len(damaged) - 2)
                source.write_bytes(damaged)
                self.assertEqual(cutter.main(), 2)
            self.assertIn(f"{sidecar}:3:", stderr.getvalue())
            self.assertIn("commands or memory update table are incomplete", stderr.getvalue())
            self.assertEqual(output.read_bytes(), b"previous output")

    def test_cli_preserves_original_inputs_and_existing_output_on_publish_error(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source, output = root / "frame.dff", root / "cut.dff"
            original = capture()
            source.write_bytes(original)
            output.write_bytes(b"previous output")
            sidecar = source.with_suffix(".dff.prims")
            sidecar.write_text("1 fifo 2 3\nxfb 0 0 0 0 0 0\n", encoding="utf-8")
            stderr = io.StringIO()
            with redirect_stderr(stderr):
                for conflict in (source, sidecar):
                    with patch.object(sys, "argv", ["dff_cut", str(source), "1", str(conflict)]):
                        self.assertEqual(cutter.main(), 2)
                with patch.object(sys, "argv", ["dff_cut", str(source), "1", str(output)]), \
                        patch.object(Path, "replace", side_effect=PermissionError("locked image")):
                    self.assertEqual(cutter.main(), 2)
            self.assertIn("output must be separate", stderr.getvalue())
            self.assertIn("locked image", stderr.getvalue())
            self.assertEqual(source.read_bytes(), original)
            self.assertEqual(output.read_bytes(), b"previous output")
            self.assertFalse(list(root.glob(".dff-cut-*")))
            self.assertIn("1 fifo", sidecar.read_text(encoding="utf-8"))

    def test_primitive_index_requires_the_copy_to_be_its_final_record(self):
        with tempfile.TemporaryDirectory() as temporary:
            index = Path(temporary) / "frame.dff.prims"
            index.write_text("xfb 0 0 0 0 0 0\n1 fifo 1 3\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "record after the final XFB copy"):
                cutter.read_sidecar(index)


if __name__ == "__main__":
    unittest.main()
