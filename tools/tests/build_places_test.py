"""Every place the runtime and the tools name is in each build's description.

The runtime finds the game's functions and data by name in the running
build's description (recomp/src/builds.cpp; GM4P01's in builds_gm4p01.inc):
build::at("name") and the natives' tables ({"name", fn, ...}). A name missing
from a description is fatal only when that build runs, so this checks them
all here: in GM4E01's and in GM4P01's, but for natives marked one_region (an
SDK function one region's build has: VIGetDTVStatus, OSGet/SetProgressiveMode
on NTSC, OSGetLanguage and OSGet/SetEuRgb60Mode on PAL), which must be in at least one, and for
places only an NTSC console's code asks for (derive_build.NTSC_ONLY), whose
functions must have left for any other console before they do.

The other way about, what the European SDK has and nothing here answers ends
the game at its first call: every function its symbols name in a replaced
range has a native or is in data/GM4P01/no-native.tsv (region_natives.py).
"""
import pathlib
import re
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "analysis"))
import derive_build  # noqa: E402
import gcdol  # noqa: E402
import region_natives  # noqa: E402

SOURCES = [ROOT / "mkdd" / "src"]
AT = re.compile(r'build::at\("([^"]+)"\)')
NATIVE = re.compile(r'^\s*\{"([^"]+)",\s*[\w:<>]+(?:,\s*(?:"[^"]*"|nullptr))?(?:,\s*(true|false))?\s*\},', re.M)
NAMED = re.compile(r'constexpr const char\* kFollowsWorld\[\] = \{([^}]*)\}')
TABLE = re.compile(r'build::Native\s+\w+\[\]\s*=\s*\{')
SITE = re.compile(r'^\s*\{"([^"]+)", 0x[0-9A-Fa-f]+, \d+, (?:true|false)\},', re.M)


def referenced():
    """{name: one_region} of every place the runtime names."""
    names = {}
    for d in SOURCES:
        for f in sorted(d.glob("*.cpp")):
            text = f.read_text(encoding="utf-8", errors="replace")
            for m in AT.finditer(text):
                names.setdefault(m.group(1), False)
            for table in TABLE.finditer(text):  # the natives' tables: build::Native k...[] = { ... };
                body = text[table.end():text.index("\n};", table.end())]
                for m in NATIVE.finditer(body):
                    names[m.group(1)] = names.get(m.group(1), False) or m.group(2) == "true"
            for m in NAMED.finditer(text):
                for n in re.findall(r'"([^"]+)"', m.group(1)):
                    names.setdefault(n, False)
            for m in SITE.finditer(text):
                names.setdefault(m.group(1), False)
    return names


class BuildPlacesTest(unittest.TestCase):
    def test_every_named_place_is_described(self):
        usa = gcdol.build_places("kGm4e01Places")
        pal = gcdol.build_places("kGm4p01Places")
        names = referenced()
        self.assertGreater(len(names), 200, "the runtime's place names were found")
        for name, one_region in sorted(names.items()):
            with self.subTest(name=name):
                if one_region or name in derive_build.NTSC_ONLY:
                    self.assertTrue(name in usa or name in pal, f"{name} is in neither build")
                else:
                    self.assertTrue(name in usa, f"{name} isn't in GM4E01's description")
                    self.assertTrue(name in pal, f"{name} isn't in GM4P01's description")

    def test_ntsc_places_are_asked_for_on_ntsc_only(self):
        # build::at of a name the running build hasn't stops the game: such a call comes after the return for a PAL console.
        usa = gcdol.build_places("kGm4e01Places")
        pal = gcdol.build_places("kGm4p01Places")
        leaves = "if (build::current().video != qilin::Video::Ntsc) return;"
        for name in sorted(derive_build.NTSC_ONLY):
            self.assertTrue(name in usa and name not in pal, name)
        for d in SOURCES:
            for f in sorted(d.glob("*.cpp")):
                text = f.read_text(encoding="utf-8", errors="replace")
                for m in AT.finditer(text):
                    if m.group(1) in derive_build.NTSC_ONLY:
                        function = text[text.rindex("\n}", 0, m.start()):m.start()]
                        self.assertIn(leaves, function, f"{f.name}: {m.group(1)} is asked for on a PAL console too")

    def test_one_region_natives(self):
        usa = gcdol.build_places("kGm4e01Places")
        pal = gcdol.build_places("kGm4p01Places")
        for name in ("VIGetDTVStatus", "OSGetProgressiveMode", "OSSetProgressiveMode"):
            self.assertTrue(name in usa and name not in pal, name)
        for name in ("OSGetLanguage", "OSGetEuRgb60Mode", "OSSetEuRgb60Mode"):
            self.assertTrue(name in pal and name not in usa, name)

    def test_every_replaced_european_function_is_answered(self):
        _, plan = region_natives.plans()
        self.assertGreater(len(region_natives.replaced_functions(plan)), 400, "the European symbols were read")
        known = {a: name for a, (name, _) in region_natives.read_list().items()}
        found = region_natives.unanswered(plan)
        self.assertEqual({}, {f"{a:08X}": n for a, n in found.items() if a not in known},
                         "neither a native nor in no-native.tsv: the first call would end the game")
        self.assertEqual({}, {f"{a:08X}": n for a, n in known.items() if found.get(a) != n}, "no-native.tsv names what isn't so any more")
        self.assertFalse(set(known.values()) & set(region_natives.PAL_SIZES), "what only the European SDK has needs a native")

    def test_the_two_sdks_differ_by_known_functions(self):
        # A function symbols.yml doesn't name would still move all that comes after it.
        us_plan, eu_plan = region_natives.plans()
        rows = region_natives.anchors(us_plan, eu_plan)
        self.assertGreater(len(rows), 150)
        self.assertEqual(region_natives.shift_changes(rows, eu_plan), [-region_natives.NTSC_SIZES["VIGetDTVStatus"], region_natives.PAL_SIZES["OSGetLanguage"]])
        names = derive_build.read_eu(region_natives.SYMBOLS)
        self.assertEqual(names["OSGetEuRgb60Mode"] - names["OSGetLanguage"], region_natives.PAL_SIZES["OSGetLanguage"])
        self.assertEqual(set(derive_build.PAL_ONLY), set(region_natives.PAL_SIZES))

    def test_tables_resolve(self):
        # The analysis tools read the same tables (gcdol.native_tables): one entry per native.
        tables = gcdol.native_tables([str(d) for d in SOURCES])
        self.assertEqual(len(tables), len({(a, f) for a, _, f, _ in tables}), "no native twice in a file")
        self.assertGreater(len(tables), 150)

    def test_native_tables_can_use_pal_plan_or_explicit_region(self):
        usa = gcdol.build_places("kGm4e01Places")
        pal = gcdol.build_places("kGm4p01Places")
        inferred = {address for address, *_ in gcdol.native_tables(SOURCES, plan=ROOT / "data" / "GM4P01" / "plan.tsv")}
        forced = {address for address, *_ in gcdol.native_tables(SOURCES, plan="custom.tsv", build="GM4P01")}
        self.assertEqual(inferred, forced)
        self.assertIn(pal["OSGetEuRgb60Mode"], inferred)
        self.assertNotIn(usa["VIGetDTVStatus"], inferred)


if __name__ == "__main__":
    unittest.main()
