"""The headers a player's kit carries for the lifted code: every one that code includes is among them."""
import importlib.util
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / "runtime/include/qilin/rt"


def included(name, seen):
    """`name` and every header of the runtime's that it includes, its own includes too."""
    if name not in seen:
        seen.add(name)
        for other in re.findall(r'#include "qilin/rt/([\w.]+)"', (RUNTIME / name).read_text(encoding="utf-8")):
            included(other, seen)
    return seen


class LiftedHeadersTest(unittest.TestCase):
    def setUp(self):
        spec = importlib.util.spec_from_file_location("check_kit_includes", ROOT / "tools/player-kit/check-kit-includes.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.listed = [Path(name).name for name in module.listed() if name.startswith("qilin/rt/")]

    def test_every_header_the_lifter_names_is_in_the_kit(self):
        named = {"lifted.hpp", "cpu.hpp"}
        for source in sorted((ROOT / "recomp/src").glob("*")):
            if source.suffix in (".cpp", ".hpp", ".inc"):
                named |= set(re.findall(r'"qilin/rt/(native_\w+\.hpp)"', source.read_text(encoding="utf-8")))
        self.assertIn("native_memory.hpp", named)
        needed = set()
        for name in named:
            included(name, needed)
        self.assertEqual(needed - set(self.listed), set(), "add these to tools/player-kit/kit-headers.txt")

    def test_every_native_header_is_in_the_kit_once(self):
        self.assertEqual({p.name for p in RUNTIME.glob("native_*.hpp")} - set(self.listed), set(), "add these to tools/player-kit/kit-headers.txt")
        self.assertEqual(len(self.listed), len(set(self.listed)))
        for name in self.listed:
            self.assertTrue((RUNTIME / name).is_file(), name)


if __name__ == "__main__":
    unittest.main()
