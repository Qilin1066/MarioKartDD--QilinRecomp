from contextlib import redirect_stderr, redirect_stdout
import ctypes
import io
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch


TOOL = Path(__file__).resolve().parents[1] / "analysis" / "profile_report.py"


class ProfileReportTest(unittest.TestCase):
    def run_invalid(self, *args):
        stderr = io.StringIO()
        with patch.object(sys, "argv", [str(TOOL), *map(str, args)]), redirect_stderr(stderr):
            with self.assertRaises(SystemExit) as stopped:
                runpy.run_path(str(TOOL), run_name="__main__")
        self.assertEqual(stopped.exception.code, 2)
        return stderr.getvalue()

    def run_linux(self, image, samples, outputs):
        def binutils(args, **unused):
            name, path = args[0], Path(args[-1]).name
            key = (name, path, '-D' in args)
            self.assertIn(key, outputs)
            return subprocess.CompletedProcess(args, 0, outputs[key], "")

        report = io.StringIO()
        with patch.object(sys, "argv", [str(TOOL), str(image), str(samples)]), \
                patch.object(sys, "platform", "linux"), patch.object(subprocess, "run", side_effect=binutils), \
                redirect_stdout(report):
            runpy.run_path(str(TOOL), run_name="__main__")
        return report.getvalue()

    def test_invalid_sample_reports_line_and_count(self):
        with tempfile.TemporaryDirectory() as temporary:
            samples = Path(temporary) / "samples.txt"
            samples.write_text("base 100\n\n0:100 -1\n", encoding="utf-8")
            error = self.run_invalid(sys.executable, samples)
            self.assertIn(f"{samples}:3:", error)
            self.assertIn("sample count is negative", error)

    def test_no_samples_or_invalid_top_counts(self):
        with tempfile.TemporaryDirectory() as temporary:
            samples = Path(temporary) / "samples.txt"
            samples.write_text("base 100\n0:100 0\n", encoding="utf-8")
            self.assertIn("the profile contains no samples", self.run_invalid(sys.executable, samples))
            self.assertIn("expected a nonnegative integer", self.run_invalid(sys.executable, samples, -1))

    def test_unreadable_addresses_and_reversed_mappings_report_line(self):
        with tempfile.TemporaryDirectory() as temporary:
            samples = Path(temporary) / "samples.txt"
            for record, diagnostic in (("0:-100 2", "unsigned 64-bit"), ("map 8010 8000 0 /program", "mapping end"),
                                       ("-2:100 1", "thread index is negative")):
                with self.subTest(record=record):
                    samples.write_text(f"base 100\n{record}\n", encoding="utf-8")
                    error = self.run_invalid(sys.executable, samples)
                    self.assertIn(f"{samples}:2:", error)
                    self.assertIn(diagnostic, error)

    def test_repeated_base_and_records_with_trailing_fields_are_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            samples = Path(temporary) / "samples.txt"
            for record, diagnostic in (("base 100\nbase 200", "duplicate base address"),
                                       ("base 100 junk", "expected one base address"),
                                       ("0:100 2 junk", "expected an address and sample count")):
                with self.subTest(record=record):
                    samples.write_text(f"{record}\n0:100 1\n", encoding="utf-8")
                    self.assertIn(diagnostic, self.run_invalid(sys.executable, samples))

    def test_ambiguous_thread_and_mapping_records_are_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            samples = Path(temporary) / "samples.txt"
            cases = (("thread 0 10 first\nthread 0 11 second", "duplicate thread index"),
                     ("thread 0 unknown first", "decimal integer"),
                     ("map 8010 8030 0 /late\nmap 8000 8020 0 /early", "mapping overlaps"),
                     ("map 8000 8030 fffffffffffffff0 /range", "mapping file range"),
                     ("map 8000 8030 0", "mapping needs a file path"))
            for records, expected in cases:
                with self.subTest(expected=expected):
                    samples.write_text(f"base 100\n{records}\n0:100 1\n", encoding="utf-8")
                    self.assertIn(expected, self.run_invalid(sys.executable, samples))

    def test_equal_results_are_sorted_consistently(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            image, samples = root / "mkdd", root / "samples.txt"
            image.touch()
            samples.write_text("base 3000\nthread 3 10 z\nthread 2 11 a\n3:4020 1\n2:4010 1\n", encoding="utf-8")
            report = self.run_linux(image, samples, {
                ("nm", "mkdd", False): "00001010 00000004 T alpha\n00001020 00000004 T zeta\n",
            })
            self.assertLess(report.index("alpha"), report.index("zeta"))
            self.assertLess(report.index("thread 2:"), report.index("thread 3:"))

    def test_windows_reports_module_size_and_initialization_errors(self):
        with tempfile.TemporaryDirectory() as temporary:
            samples = Path(temporary) / "samples.txt"
            samples.write_text("base 100\nmap 100 100000100 0 fixture.exe\n0:100 1\n", encoding="utf-8")
            with patch.object(sys, "platform", "win32"):
                self.assertIn("larger than the DbgHelp size field", self.run_invalid(sys.executable, samples))

            samples.write_text("base 100\n0:100 1\n", encoding="utf-8")
            dbghelp = Mock()
            dbghelp.SymInitializeW.return_value = False
            with patch.object(sys, "platform", "win32"), \
                    patch.object(ctypes, "WinDLL", return_value=dbghelp, create=True):
                self.assertIn("DbgHelp initialization failed", self.run_invalid(sys.executable, samples))

    def test_bom_is_accepted_and_labels_do_not_mask_a_containing_function(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image, samples = root / "mkdd", root / "samples.txt"
            image.touch()
            samples.write_text("base 3000\n0:4004 1\n0:4005 1\n0:4012 1\n0:4020 1\n", encoding="utf-8-sig")
            report = self.run_linux(image, samples, {
                ("nm", "mkdd", False): (
                    "00001000 00000020 T outer function\n00001004 T inner label\n"
                    "00001010 00000004 T inner function\n"
                ),
            })
            self.assertIn("25.00%  inner label", report)
            self.assertIn("25.00%  outer function", report)
            self.assertIn("25.00%  inner function", report)
            self.assertIn("25.00%  [the executable, no symbol]", report)

    def test_out_of_range_samples_do_not_inherit_a_symbol(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image, samples = root / "mkdd", root / "samples.txt"
            image.touch()
            samples.write_text("base 3000\nthread 0 55 start@worker\n0:4005 1\n0:4010 2\n0:4020 1\n0:4021 3\n", encoding="utf-8")
            report = self.run_linux(image, samples, {
                ("nm", "mkdd", False): "00001000 00000010 T sized function\n00001020 T exact label\n",
            })
            self.assertIn("71.43%  [the executable, no symbol]", report)
            self.assertIn("14.29%  sized function", report)
            self.assertIn("14.29%  exact label", report)
            self.assertIn("start@worker (tid 55)", report)

    def test_library_offset_is_translated_by_its_executable_segment(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image, library, samples = root / "mkdd", root / "library literal.so", root / "samples.txt"
            image.touch()
            library.touch()
            samples.write_text(f"base 500000\nmap 72000500 72001500 1000 {library}\n0:72000720 1\n", encoding="utf-8")
            report = self.run_linux(image, samples, {
                ("nm", "mkdd", False): "",
                ("nm", "mkdd", True): "",
                ("readelf", "library literal.so", False): "  LOAD 0x001100 0x004100 0x004100 0x000900 0x000900 R E 0x1000\n",
                ("nm", "library literal.so", True): "00001200 00000040 T wrong offset\n00004200 00000040 T real library function\n",
            })
            self.assertIn("[library literal.so] real library function", report)
            self.assertNotIn("wrong offset", report)

    def test_copied_executable_and_unavailable_library(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image, samples = root / "mkdd", root / "samples.txt"
            image.touch()
            samples.write_text(
                "base 500000\nmap 501000 502000 1000 /remote/mkdd (deleted)\n"
                "map 700000 701000 0 /remote/library.so\n0:501120 2\n0:700010 1\n0:900000 1\n", encoding="utf-8")
            report = self.run_linux(image, samples, {
                ("nm", "mkdd", False): "00001100 00000030 T main loop\n",
                ("readelf", "mkdd", False): "  LOAD 0x001100 0x001100 0x001100 0x000800 0x000800 R E 0x1000\n",
            })
            self.assertIn("50.00%  main loop", report)
            self.assertIn("[library.so, symbols unavailable]", report)
            self.assertIn("[outside every mapping: the kernel, generated code]", report)

    def test_missing_nm_reports_the_tool_before_the_report(self):
        with tempfile.TemporaryDirectory() as temporary:
            samples = Path(temporary) / "samples.txt"
            samples.write_text("base 100\n0:100 1\n", encoding="utf-8")
            with patch.object(sys, "platform", "linux"), patch.object(subprocess, "run", side_effect=FileNotFoundError("not installed")):
                error = self.run_invalid(sys.executable, samples)
            self.assertIn("cannot run nm", error)
            self.assertNotIn("Traceback", error)

    def test_timed_out_resolver_names_the_executable(self):
        with tempfile.TemporaryDirectory() as temporary:
            samples = Path(temporary) / "samples.txt"
            samples.write_text("base 100\n0:100 1\n", encoding="utf-8")
            with patch.object(sys, "platform", "linux"), \
                    patch.object(subprocess, "run", side_effect=subprocess.TimeoutExpired("nm", timeout=30)):
                error = self.run_invalid(sys.executable, samples)
            self.assertIn(f"nm timed out reading {sys.executable}", error)

    def test_windows_remaps_a_missing_recorded_executable_to_the_local_copy(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            image, samples = root / "mkdd.exe", root / "samples.txt"
            image.touch()
            (root / "mkdd.pdb").touch()
            recorded = root / "remote" / "mkdd.exe"
            library = root / "data.dll"
            library.touch()
            samples.write_text(f"base 400000\nmap 400000 410000 0 {recorded}\nmap 501000 520000 0 {library}\n"
                               "0:400040 1\n0:501080 1\n", encoding="utf-8")
            dbghelp = Mock()
            dbghelp.SymFromAddrW.return_value = False
            report = io.StringIO()
            with patch.object(sys, "argv", [str(TOOL), str(image), str(samples)]), \
                    patch.object(sys, "platform", "win32"), patch.object(ctypes, "WinDLL", return_value=dbghelp, create=True), \
                    redirect_stdout(report):
                runpy.run_path(str(TOOL), run_name="__main__")
                reported_paths = [call.args[2] for call in dbghelp.SymLoadModuleExW.call_args_list]
                self.assertEqual(reported_paths, [str(image), str(library)])
            self.assertIn("50.00%  [the executable, no symbol]", report.getvalue())
            self.assertIn("50.00%  [data.dll] ?", report.getvalue())

    def test_windows_fallback_does_not_cover_a_later_reported_module(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            image, samples = root / "mkdd.exe", root / "samples.txt"
            image.touch()
            (root / "mkdd.pdb").touch()
            library = root / "data.dll"
            samples.write_text(f"base 400000\nmap 501000 520000 0 {library}\n0:501080 1\n0:521080 1\n", encoding="utf-8")
            dbghelp = Mock()
            dbghelp.SymFromAddrW.return_value = False
            report = io.StringIO()
            with patch.object(sys, "argv", [str(TOOL), str(image), str(samples)]), \
                    patch.object(sys, "platform", "win32"), patch.object(ctypes, "WinDLL", return_value=dbghelp, create=True), \
                    redirect_stdout(report):
                runpy.run_path(str(TOOL), run_name="__main__")
            self.assertIn("50.00%  [data.dll] ?", report.getvalue())
            self.assertIn("50.00%  [outside every module: generated code]", report.getvalue())


    def test_lifted_functions_named_from_the_executables_table_without_a_pdb(self):
        # A PE image with the lifted code's table ({guest, 0, host} entries, guest addresses rising) in .rdata
        # and the host functions' extents in .pdata: each extent is named by the function it starts, a part
        # split off a function (its unwind information chained to the function's) by that function, a leaf
        # function (no .pdata entry) up to the next known start, and folded functions by the lowest guest
        # address with the others counted. A runtime function placed after a lifted one, and an extent past
        # the last function, are named by none.
        import ast
        import bisect
        import struct
        tree = ast.parse(TOOL.read_text(encoding="utf-8"))
        function = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == "lifted_functions")
        namespace = {"bisect": bisect}
        exec(compile(ast.Module(body=[function], type_ignores=[]), str(TOOL), "exec"), namespace)
        image_base, count = 0x140000000, 20
        pe, optional = 0x80, 0xF0
        headers = pe + 24 + optional + 2 * 40
        rdata_raw, pdata_raw, rdata_rva = 0x400, 0x800, 0x10400
        host = [0x1000 + 0x40 * i for i in range(count)]
        host[10] = host[9]  # folded together with the function before it
        table = b"".join(struct.pack("<IIQ", 0x80003000 + 0x10 * i, 0, image_base + host[i]) for i in range(count))
        plain, chained = rdata_rva + 0x200, rdata_rva + 0x210
        unwind = bytes((0x01, 0, 0, 0)) + bytes(12) + bytes((0x01 | 0x4 << 3, 0, 0, 0)) + struct.pack("<III", 0x10C0, 0x10F0, plain)
        extents = [(0x1000 + 0x40 * i, 0x1000 + 0x40 * i + 0x30, plain) for i in range(count) if i != 7]
        extents += [(0x10F0, 0x1100, chained),             # split off function 3
                    (0x1170, 0x1180, plain),               # a runtime function after function 5
                    (0x1000 + 0x40 * (count - 1) + 0x30000, 0x31000 + 0x40 * count, plain)]
        pdata = b"".join(struct.pack("<III", begin, end, info) for begin, end, info in extents)
        data = bytearray(pdata_raw + len(pdata))
        data[0:2] = b"MZ"
        struct.pack_into("<I", data, 0x3C, pe)
        data[pe:pe + 4] = b"PE\0\0"
        struct.pack_into("<HH", data, pe + 4, 0x8664, 2)
        struct.pack_into("<H", data, pe + 20, optional)
        struct.pack_into("<Q", data, pe + 24 + 24, image_base)
        for i, (name, raw, size) in enumerate(((b".rdata", rdata_raw, 0x300), (b".pdata", pdata_raw, len(pdata)))):
            h = pe + 24 + optional + 40 * i
            data[h:h + 8] = name.ljust(8, b"\0")
            struct.pack_into("<IIII", data, h + 8, size, raw + 0x10000, size, raw)
        self.assertLess(headers, rdata_raw)
        data[rdata_raw + 0x20:rdata_raw + 0x20 + len(table)] = table
        data[rdata_raw + 0x200:rdata_raw + 0x200 + len(unwind)] = unwind
        data[pdata_raw:] = pdata
        with tempfile.TemporaryDirectory() as temporary:
            image = Path(temporary) / "game.exe"
            image.write_bytes(bytes(data))
            found = namespace["lifted_functions"](str(image))
            (Path(temporary) / "other.exe").write_bytes(b"MZ" + bytes(0x100))
            self.assertEqual(namespace["lifted_functions"](str(Path(temporary) / "other.exe")), [])
        self.assertEqual(len(found), count)
        self.assertIn((0x1000, 0x1030, 0x80003000, 0), found)
        self.assertIn((0x10F0, 0x1100, 0x80003030, 0), found)
        self.assertIn((0x11C0, 0x1200, 0x80003070, 0), found)
        self.assertIn((0x1240, 0x1270, 0x80003090, 1), found)
        begins = [begin for begin, _, _, _ in found]
        self.assertEqual(begins, sorted(begins))
        for runtime in (0x1170, 0x1280, 0x1000 + 0x40 * (count - 1) + 0x30000):
            self.assertNotIn(runtime, begins)

if __name__ == "__main__":
    unittest.main()
