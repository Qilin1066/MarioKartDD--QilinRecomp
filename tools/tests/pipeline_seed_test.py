from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch


sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from pipeline_seed_common import GX_KEY_FIELDS, main


HEADER = struct.pack("<8sII", b"POPKEYS1", 13, 70)


def run(*args):
    stdout, stderr = io.StringIO(), io.StringIO()
    argv = ["make_pipeline_seed.py", *map(str, args)]
    with patch.object(sys, "argv", argv), redirect_stdout(stdout), redirect_stderr(stderr):
        try:
            result = main(gx_shape=(13, 70))
        except SystemExit as error:
            result = error.code
    return result, stdout.getvalue(), stderr.getvalue()


class PipelineSeedTest(unittest.TestCase):
    def test_empty_seed_requires_an_explicit_request(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            target = folder / "seed.inc"
            target.write_text("existing seed\n", encoding="utf-8")

            code, _, error = run(target)
            self.assertNotEqual(code, 0)
            self.assertIn("supply at least one journal", error)
            self.assertEqual(target.read_text(encoding="utf-8"), "existing seed\n")

            journal = folder / "incomplete.keys"
            journal.write_bytes(struct.pack("<8sII", b"POPKEYS1", 13, 70) + b"\x01")
            code, _, error = run("--recover-prefix", target, journal)
            self.assertNotEqual(code, 0)
            self.assertIn("no complete pipelines", error)
            self.assertEqual(target.read_text(encoding="utf-8"), "existing seed\n")

            code, _, error = run("--empty", target)
            self.assertEqual(code, 0, error)
            code, output, error = run("--check", target)
            self.assertEqual(code, 0, error)
            self.assertIn("0 pipelines", output)

    def test_invalid_key_cannot_enter_seed_and_recovery_stops_at_the_bad_key(self):
        good_key = b"\x00" * 14
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            journal, target = folder / "journal.keys", folder / "seed.inc"
            for index, (field, maximum) in enumerate(GX_KEY_FIELDS, 1):
                with self.subTest(field=field):
                    bad_key = bytearray(good_key)
                    bad_key[index] = maximum + 1
                    journal.write_bytes(HEADER + good_key + bad_key)
                    code, _, error = run(target, journal)
                    self.assertNotEqual(code, 0)
                    self.assertIn(f"invalid {field}", error)
                    self.assertFalse(target.exists())
            trailing = bytearray(good_key)
            trailing[1] = 2
            journal.write_bytes(HEADER + good_key + bad_key + trailing)
            code, output, error = run("--recover-prefix", target, journal)
            self.assertEqual(code, 0, error)
            self.assertIn("1 pipelines", output)
            self.assertIn("using the complete prefix", error)

    def test_check_accepts_bom_but_rejects_duplicate_records(self):
        record = b"\x00" * 14
        with tempfile.TemporaryDirectory() as temporary:
            seed = Path(temporary) / "seed.inc"
            for repeat, expected in ((1, 0), (2, 1)):
                body = " ".join(f"0x{byte:02x}," for byte in HEADER + record * repeat)
                seed.write_text(f"static const unsigned char kPipelineSeed[] = {{\n{body}\n}};\n", encoding="utf-8-sig")
                code, _, error = run("--check", seed)
                self.assertEqual(code, expected, error)
                if repeat > 1:
                    self.assertIn("duplicate pipeline records", error)

    def test_legacy_journal_gains_the_clip_flag_and_its_ubershader_record(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            journal, target = folder / "legacy.keys", folder / "seed.inc"
            key = bytes([0, 1, 4, 5, 6, 7, 0, 0, 15, 0, 0, 1])  # twelve bytes: no clipping flag
            words = bytes(range(70 * 4 % 256)) + b"\0" * (70 * 4 - 70 * 4 % 256)
            journal.write_bytes(struct.pack("<8sII", b"POPKEYS1", 12, 70) + b"\x01" + key + words)
            code, output, error = run(target, journal)
            self.assertEqual(code, 0, error)
            self.assertIn("2 pipelines", output)
            code, output, error = run("--check", target)
            self.assertEqual(code, 0, error)
            text = target.read_text(encoding="utf-8")
            self.assertIn("1 of the ubershader's, 1 specialised", text)
            journal.write_bytes(struct.pack("<8sII", b"POPKEYS1", 11, 70) + b"\x00" * 12)
            code, _, error = run(target, journal)
            self.assertNotEqual(code, 0)
            self.assertIn("layout is 11/70", error)

    def test_output_cannot_replace_the_source_journal_or_an_alias(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            journal, alias = folder / "journal.keys", folder / "alias.inc"
            original = HEADER + b"\0" * 14
            journal.write_bytes(original)
            alias.hardlink_to(journal)
            for target in (journal, alias):
                code, _, error = run(target, journal)
                self.assertNotEqual(code, 0)
                self.assertIn("must be separate", error)
                self.assertEqual(target.read_bytes(), original)


if __name__ == "__main__":
    unittest.main()
