import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "analysis"))
import hardware_access as hw


class FakeDol:
    def u32(self, address):
        return {0x80003010: 0xCBFFFFF0}.get(address)

    def data_words(self):
        return ()


class HardwareAccessTest(unittest.TestCase):
    def trace(self, *instructions):
        insns = {4 * i: (0, text.split()[0], text) for i, text in enumerate(instructions)}
        return hw.Tracer(insns, FakeDol(), 0x80003000, 0x80004000)

    def address(self, *instructions):
        tracer = self.trace(*instructions)
        mnemonic = instructions[-1].split()[0]
        return tracer.address(mnemonic, hw.operands(instructions[-1]), 4 * (len(instructions) - 1), 0)

    def test_indexed_registers_support_full_signed_offsets_and_real_r0(self):
        self.assertEqual(self.address("addis r0,0,-13312", "stwcx. r4,0,r0"), 0xCC000000)
        self.assertEqual(self.address("addis r3,0,-13311", "addi r4,0,-16", "lwzx r5,r3,r4"), 0xCC00FFF0)
        self.assertEqual(self.address("addis r3,0,-13312", "addi r4,0,16", "dcbz r3,r4"), 0xCC000010)
        self.assertEqual(self.address("addis r3,0,-13312", "lswi r4,r3,4"), 0xCC000000)

    def test_quantized_indexed_operands_and_update_forms(self):
        self.assertEqual(self.address("addis r3,0,-13312", "addi r4,0,16", "psq_lx f1,r3,r4,0,0"), 0xCC000010)
        self.assertEqual(self.address("addis r3,0,-13312", "psq_stu f1,4(r3),0,0", "stw r4,0(r3)"), 0xCC000004)
        self.assertEqual(self.address("addis r3,0,-13312", "addi r4,0,16", "lfsux f5,r3,r4", "stw r4,4(r3)"), 0xCC000014)

    def test_small_data_tracks_overwrites_and_can_resolve_static_pointers(self):
        self.assertEqual(self.address("lwz r4,16(r2)", "stw r5,32(r4)"), 0xCC000010)
        self.assertEqual(self.address("lwzu r4,16(r2)", "stw r5,32(r4)"), 0xCC000010)
        self.assertEqual(self.address("addis r2,0,-13312", "addi r4,r2,16", "stw r5,32(r4)"), 0xCC000030)
        self.assertIsNone(self.address("addis r2,0,-13312", "ba 32", "stw r5,32(r2)"))

    def test_hex_operands_and_oris_can_form_register_addresses(self):
        self.assertEqual(self.address("addi r3, 0, 0x10", "oris r3, r3, 0xcc00", "stw r4, -0x10(r3)"), 0xCC000000)
        self.assertEqual(self.address("addis r3, 0, -13312", "stw r4, 8(r3)"), 0xCC000008)

    def test_absolute_calls_and_gaps_end_the_trace_of_a_volatile_register(self):
        self.assertIsNone(self.address("addis r4,0,-13312", "bcla 12,eq,256", "stw r5,0(r4)"))
        tracer = self.trace("addis r4,0,-13312", "nop", "stw r5,0(r4)")
        del tracer.insns[4]
        self.assertIsNone(tracer.address("stw", ["r5", "0(r4)"], 8, 0))
        self.assertFalse(hw.gpr_writes("lmw", "lmw r33,0(r4)"))

    def test_report_includes_quantized_and_conditional_stores_in_their_plan_group(self):
        with tempfile.TemporaryDirectory() as temp:
            plan = Path(temp) / "plan.tsv"
            plan.write_text("80000100\t80000108\treplace\tshared\n80000200\t8000020c\tlift\tshared\n", encoding="utf-8")
            insns = ("80000100 00000000 addis r3,0,-13312\n80000104 00000000 stw r5,0(r3)\n"
                     "80000200 00000000 addis r0,0,-13312\n80000204 00000000 psq_l f1,8(r0),0,0\n"
                     "80000208 00000000 stwcx. r4,0,r0\n")
            cfg = {"functions": [{"start": "80000100", "end": "80000108"}, {"start": "80000200", "end": "8000020c"}]}
            output = io.StringIO()
            args = ["hardware_access.py", "--qilin", "stub", "--dol", "stub", "--plan", str(plan), "--list"]
            with (patch.object(sys, "argv", args), patch.object(hw.gcdol, "Dol", return_value=FakeDol()),
                  patch.object(hw.gcdol, "run_qilin", side_effect=[insns, cfg]),
                  patch.object(hw.gcdol, "small_data_bases", return_value=(0, 0, 0)), contextlib.redirect_stdout(output)):
                self.assertEqual(hw.main(), 0)
        self.assertIn("| shared | replace | 1 (1) |", output.getvalue())
        self.assertIn("| shared | lift | 2 (1) |", output.getvalue())
        self.assertIn("Accesses in lifted code: 2 in 1 functions", output.getvalue())

    def test_empty_report_still_has_two_valid_table_columns(self):
        with tempfile.TemporaryDirectory() as temp:
            plan = Path(temp) / "plan.tsv"
            plan.touch()
            output = io.StringIO()
            args = ["hardware_access.py", "--qilin", "stub", "--dol", "stub", "--plan", str(plan)]
            with (patch.object(sys, "argv", args), patch.object(hw.gcdol, "Dol", return_value=FakeDol()),
                  patch.object(hw.gcdol, "run_qilin", side_effect=["", {"functions": []}]),
                  patch.object(hw.gcdol, "small_data_bases", return_value=(0, 0, 0)), contextlib.redirect_stdout(output)):
                self.assertEqual(hw.main(), 0)
        self.assertEqual(output.getvalue().splitlines()[:2], ["| Library | Plan |", "|---|---|"])


if __name__ == "__main__":
    unittest.main()
