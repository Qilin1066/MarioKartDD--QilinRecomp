"""tools/analysis/hot_functions.py: what it takes from a profile's report, and the header it writes."""
from pathlib import Path
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/analysis"))
import hot_functions  # noqa: E402


class HotFunctionsTest(unittest.TestCase):
    def test_reads_the_first_part_of_a_report(self):
        report = """100 samples
  5.16%  mkdd::decode
  2.75%  qilin::gen::fn_800A9774   = 0000CC PSMTXConcat Dolphin.a mtx.c A
  1.25%  fn_80003100
  0.50%  qilin::gen::fn_80003100_wrapped
  0.50%  qilin::gen::fn_80003100_other
--- grouped
 44.23%  qilin::gen::fn_80005000
"""
        self.assertEqual(hot_functions.functions(report), {0x800A9774: 2.75, 0x80003100: 1.75})

    def test_the_header_is_sorted_and_complete(self):
        text = hot_functions.header([0x80300000 + 4 * i for i in range(25, 0, -1)])
        found = [int(a, 16) for a in re.findall(r"0x([0-9A-F]{8}),", text)]
        self.assertEqual(found, [0x80300000 + 4 * i for i in range(1, 26)])
        self.assertLessEqual(max(map(len, text.splitlines())), 125)

    def test_the_committed_header_is_the_tools_own(self):
        path = ROOT / "recomp/src/hot_functions.hpp"
        text = path.read_text(encoding="utf-8")
        found = [int(a, 16) for a in re.findall(r"0x([0-9A-F]{8}),", text)]
        self.assertGreater(len(found), 500)
        self.assertEqual(text, hot_functions.header(found))


if __name__ == "__main__":
    unittest.main()
