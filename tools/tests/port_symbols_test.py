import contextlib
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "analysis"))
import port_symbols as symbols


class PortSymbolsTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.home = Path(work.name)
        self.input = self.home / "disc.dol"
        self.input.write_bytes(b"original disc")

    def invoke(self, *options):
        base = ["--map", str(self.home / "debug.map"), "--dol", str(self.input), "--cfg", str(self.home / "cfg.json")]
        return subprocess.run([sys.executable, "-B", symbols.__file__, *base, *options],
                              capture_output=True, text=True, timeout=60)

    def test_output_aliases_are_reported_before_reading_inputs(self):
        for options in (("-o", str(self.input)), ("--data-output", str(self.input)),
                        ("-o", str(self.home / "same"), "--data-output", str(self.home / "same")),
                        ("-o", str(self.home / "cfg.json"))):
            with self.subTest(options=options):
                result = self.invoke(*options)
                self.assertEqual(result.returncode, 1)
                self.assertIn("output overlaps", result.stderr)
        alias = self.home / "alias"
        os.link(self.input, alias)
        same_file = self.invoke("-o", str(alias))
        self.assertIn("output overlaps", same_file.stderr)
        self.assertTrue(self.input.samefile(alias))
        self.assertEqual(self.input.read_bytes(), b"original disc")

    def test_cli_validates_confidence_and_its_pal_dependency(self):
        for options, message in ((("--min", "AB"), "invalid choice"),
                                 (("--pal-fix",), "--pal-fix requires --pal")):
            with self.subTest(options=options):
                result = self.invoke(*options)
                self.assertEqual(result.returncode, 2)
                self.assertIn(message, result.stderr)

    def test_pal_reads_unique_text_symbols_and_portable_object_paths(self):
        catalog = self.home / "symbols.yml"
        catalog.write_text("\ufeff0x80000001: a\n  0x80000001: a\n  0x80300000: data\n  0x80000007: b\n",
                           encoding="utf-8")
        self.assertEqual(symbols.pal_symbols(catalog), {"a": [0x80000001], "b": [0x80000007]})
        slices = self.home / "slices.yml"
        slices.write_text("\ufeffsrc\\game\\first.o:\n  .text: [0x80100000, 0x80100300]\n"
                          "sdks/second.o:\n  .text: [0x80100300, 0x80100380]\n", encoding="utf-8")
        self.assertEqual(symbols.pal_slices(slices), {"first": 0x80100000, "second": 0x80100300})

    def test_pal_check_requires_an_independent_majority(self):
        names = ("a", "b", "c", "d")
        pal = {name: [0x80001000 + index * 4] for index, name in enumerate(names)}
        port = types.SimpleNamespace(D=[types.SimpleNamespace(name=name) for name in names])
        port.match = {index: index for index in range(len(names))}

        def verify(shifts):
            port.R = [(pal[name][0] + offset,) for name, offset in zip(names, shifts)]
            return symbols.pal_check(port, pal)

        self.assertEqual(verify([4, 4, 8, 8]), {})
        self.assertEqual(verify([4, 4, 8, 12]), {})
        self.assertEqual(verify([4, 4, 4, 8]), {0: True, 1: True, 2: True, 3: False})
        port.match = {0: 0, 3: 3}
        self.assertEqual(verify([4, 4, 4, 8]), {})

    def test_publication_and_empty_cfg(self):
        code, data = self.home / "symbols.txt", self.home / "symbols-data.txt"
        args = ["port_symbols.py", "--map", "map", "--dol", "disc", "--cfg", "cfg",
                "-o", str(code), "--data-output", str(data)]
        fixture = types.SimpleNamespace(
            D=[types.SimpleNamespace(name="Function", lib="SDK.a")],
            data=[(0x80300010, 4, types.SimpleNamespace(name="Data", lib="SDK.a", obj="file.c", section=".data"), "B")],
            R=[(0x80000400, 0x80000404, ())],
            map=types.SimpleNamespace(sections={}), absent=[], adopted=[], match={0: 0},
            location=lambda _: ("SDK.a", "file.c"), run=lambda: {0: "A"})
        with mock.patch.object(sys, "argv", args), contextlib.redirect_stdout(io.StringIO()), \
                mock.patch.object(symbols.gcdol, "Dol"), mock.patch.object(symbols.gcdol, "LinkMap"), \
                mock.patch.object(symbols.gcdol, "run_qilin", return_value={"functions": []}) as cfg, \
                mock.patch.object(symbols, "Port", return_value=fixture) as port:
            with self.assertRaisesRegex(ValueError, "CFG contains no retail functions"):
                symbols.main()
            port.assert_not_called()
            self.assertFalse(code.exists())
            self.assertFalse(data.exists())
            cfg.return_value = {"functions": [{}]}
            self.assertEqual(symbols.main(), 0)
            self.assertIn("80000400 000004 Function SDK.a file.c A\n", code.read_text(encoding="utf-8"))
            self.assertIn("80300010 000004 Data SDK.a file.c B\n", data.read_text(encoding="utf-8"))

            code.unlink()
            code.mkdir()
            data.write_text("previous data", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "output must be a regular file"):
                symbols.main()
            self.assertEqual(data.read_text(encoding="utf-8"), "previous data")


if __name__ == "__main__":
    unittest.main()
