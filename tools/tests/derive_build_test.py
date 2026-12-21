import contextlib
import io
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "analysis"))
import derive_build as derive


class DeriveBuildTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = pathlib.Path(self.directory.name)

    def content(self, name, text):
        path = self.root / name
        path.write_text(text, encoding="utf-8")
        return path

    def test_linker_yaml(self):
        path = self.content("dol.yml", "\ufeffr13: 0x803D1420 # r13\nr2:\t0x803D45A0\n")
        self.assertEqual(derive.linker_places(path), (0x803D1420, 0x803D45A0))
        for text, diagnostic in (("r13: 0x803D1420\n", "one r2 entry"),
                                 ("r13: 0x1\nr13: 0x2\nr2: 0x3\n", "one r13 entry"),
                                 ("r13: 0x123456789\nr2: 0x3\n", "32-bit hexadecimal value for r13"),
                                 ("r13:\nr2: 0x3\n", "32-bit hexadecimal value for r13")):
            path.write_text(text, encoding="utf-8")
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, diagnostic):
                derive.linker_places(path)

    def test_linker_layout_reports_invalid_places(self):
        places = [("_SDA2_BASE_", 0x803D45A0, False, None), ("_stack_end", 0x803D22F4, False, None),
                  ("_stack_addr", 0x803E22F8, False, None), ("__ArenaLo", 0x803E4300, False, None),
                  ("_SDA_BASE_", 0x803D1420, False, None)]
        self.assertEqual(derive.linker_rows(places, 0, 0x803D45A0)["__ArenaLo"][0], 0x803E4300)
        for invalid, diagnostic in ((places[:4], "missing linker places"),
                                    (places[:2] + [("_stack_addr", 0x803E22F0, False, None)] + places[3:],
                                     "stack bounds"),
                                    (places[:3] + [("__ArenaLo", 0x803E4310, False, None)] + places[4:], "source arena")):
            with self.subTest(diagnostic=diagnostic), self.assertRaisesRegex(ValueError, diagnostic):
                derive.linker_rows(invalid, 0, 0x803D45A0)
        with self.assertRaisesRegex(ValueError, "exceeds the 32-bit address space"):
            derive.linker_rows(places, 0, 0xFFFFFFFF)

    def test_symbol_and_place_parsing(self):
        symbols = self.content("symbols.txt", "\ufeff  # comment\n80003100 000004 test lib sample.o A\n")
        self.assertEqual(derive.read_us([symbols]), {"test": 0x80003100})
        symbols.write_text("80003100 test\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "symbols.txt:1: incomplete symbol row"):
            derive.read_us([symbols])
        source = self.content("builds.cpp", 'constexpr Place kGm4e01Places[] = {\n    {"test", 0x800031a4u, true},\n};\n')
        self.assertEqual(derive.read_places(source), [("test", 0x800031A4, True, None)])
        source.write_text('constexpr Place kGm4e01Places[] = {\n    {"test", invalid, true},\n};\n', encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "builds.cpp:2: invalid GM4E01 place row"):
            derive.read_places(source)
        source.write_text("constexpr Place kGm4e01Places[] = {\n};\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "place table is empty"):
            derive.read_places(source)

    def test_exact_pal_names_without_anchors(self):
        source = self.content("plan.tsv", "80000010\t80000020\treplace\tlibrary\n")
        symbols = {"OSGetProgressiveMode": 0x80000010, "end": 0x80000020}
        eu = {"OSGetEuRgb60Mode": 0x80000030, "end": 0x80000040}
        plan, problems = derive.derive_plan(source, symbols, eu, derive.Shifts({}, {}))
        self.assertIn("80000030\t80000040\treplace\tlibrary\n", plan)
        self.assertEqual(problems, [])

    def test_pal_symbol_addresses(self):
        source = self.content("pal.yml", "\ufeff0x80000000: start  # comment\n")
        self.assertEqual(derive.read_eu(source), {"start": 0x80000000})
        for text in ("0x100000000: start\n", "0x80000000: # missing symbol\n"):
            source.write_text(text, encoding="utf-8")
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "pal.yml:1: expected a PAL symbol"):
                derive.read_eu(source)
        class Shift:
            def around(self, _):
                return 4, 4
        rows, problems = derive.derive([("overflow", 0xFFFFFFFC, False, None)], {}, {}, Shift(), {})
        self.assertEqual(rows, [])
        self.assertIn("outside the 32-bit address space", problems[0])

    def test_missing_plan_evidence(self):
        source = self.content("plan.tsv", "80000010\t80000020\tlift\tlibrary\n")
        with self.assertRaisesRegex(ValueError, "no PAL address or neighbour"):
            derive.derive_plan(source, {}, {}, derive.Shifts({}, {}))
        src = {"a": 0x80000030, "b": 0x80000034}
        eu = {name: value + 0x100 for name, value in src.items()}
        plan, problems = derive.derive_plan(source, src, eu, derive.Shifts(src, eu))
        self.assertIn("80000110\t80000120\tlift\tlibrary\n", plan)
        self.assertEqual(len(problems), 2)

    def test_invalid_source_and_generated_plan(self):
        source = self.content("plan.tsv", "80000010\t80000020\ttypo\tlibrary\n")
        with self.assertRaisesRegex(ValueError, "expected start, end"):
            derive.derive_plan(source, {}, {}, derive.Shifts({}, {}))
        source.write_text("80000010\t80000020\tlift\tlibrary\n", encoding="utf-8")
        symbols = {"a": 0x80000010, "b": 0x80000020}
        eu = {"a": 0x80000040, "b": 0x80000030}
        with self.assertRaisesRegex(ValueError, "derived GM4P01 plan:.*empty range"):
            derive.derive_plan(source, symbols, eu, derive.Shifts({}, {}))
        source.write_text("# comments only\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "source plan has no ranges"):
            derive.derive_plan(source, {}, {}, derive.Shifts({}, {}))

    def test_output_validation_and_rollback(self):
        first = self.content("places.inc", "previous first")
        blocked = self.root / "blocked"
        blocked.mkdir()
        before = sorted(self.root.iterdir())
        with self.assertRaisesRegex(ValueError, "output must be a regular file"):
            derive.publish_outputs([(first, "new first"), (blocked, "new second")])
        self.assertEqual(first.read_text(), "previous first")
        self.assertEqual(sorted(self.root.iterdir()), before)

        second = self.content("plan.tsv", "previous second")
        before = sorted(self.root.iterdir())
        original_replace = pathlib.Path.replace

        def fail_second(temp, target):
            if target == second:
                raise PermissionError("fixture blocks second publication")
            return original_replace(temp, target)

        with mock.patch.object(pathlib.Path, "replace", fail_second):
            with self.assertRaisesRegex(OSError, "fixture blocks second publication"):
                derive.publish_outputs([(first, "new first"), (second, "new second")])
        self.assertEqual(first.read_text(), "previous first")
        self.assertEqual(second.read_text(), "previous second")
        self.assertEqual(sorted(self.root.iterdir()), before)

        derive.publish_outputs([(first, "new first\n"), (second, "new second\n")])
        self.assertEqual(first.read_bytes(), b"new first\n")
        self.assertEqual(second.read_bytes(), b"new second\n")
        self.assertEqual(sorted(self.root.iterdir()), before)

    def test_cli_refuses_to_publish_incomplete_places(self):
        args = ["derive_build.py", "--us-symbols", "us", "--us-data", "data", "--eu-symbols", "eu",
                "--eu-dol", "dol", "--commit", "1234567"]
        with mock.patch.object(sys, "argv", args), contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()) as stderr, \
                mock.patch.multiple(derive, read_us=mock.Mock(return_value={}), read_eu=mock.Mock(return_value={}),
                                    read_places=mock.Mock(return_value=[]), linker_places=mock.Mock(return_value=(0, 0)),
                                    linker_rows=mock.Mock(return_value={}),
                                    derive=mock.Mock(return_value=([], ["missing native place"])),
                                    derive_plan=mock.Mock(return_value=("fixture", []))), \
                mock.patch.object(derive, "publish_outputs") as publish:
            self.assertEqual(derive.main(), 1)
            publish.assert_not_called()
            self.assertIn("missing native place", stderr.getvalue())

        args[-1] = "release\ninvalid"
        with mock.patch.object(sys, "argv", args), contextlib.redirect_stderr(io.StringIO()) as stderr:
            with self.assertRaises(SystemExit) as error:
                derive.main()
        self.assertEqual(error.exception.code, 2)
        self.assertIn("hexadecimal revision", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
