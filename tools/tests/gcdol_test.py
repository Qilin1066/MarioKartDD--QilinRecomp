from contextlib import redirect_stdout
from io import StringIO
import json
from pathlib import Path
import os
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "analysis"))
import gcdol
import port_data
import audit_natives


class DolToolTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def dol_image(self):
        header = bytearray(0x100)
        for index, (offset, address) in enumerate(((0x100, 0x80000100), (0x104, 0x80001000))):
            struct.pack_into(">I", header, 4 * index, offset)
            struct.pack_into(">I", header, 0x48 + 4 * index, address)
            struct.pack_into(">I", header, 0x90 + 4 * index, 4)
        return header + b"word\0end"

    def test_mapped_reads_do_not_cross_section_boundaries(self):
        path = self.root / "test.dol"
        path.write_bytes(self.dol_image())
        dol = gcdol.Dol(path)
        self.assertEqual(dol.u32(0x80000100), 0x776F7264)
        self.assertIsNone(dol.u32(0x80000101))
        self.assertIsNone(dol.bytes(0x80000102, 3))
        self.assertIsNone(dol.cstr(0x80000100))
        self.assertEqual(dol.cstr(0x80001000), b"")

    def test_truncated_dol_fails_at_load(self):
        path = self.root / "test.dol"
        path.write_bytes(self.dol_image()[:-1])
        with self.assertRaisesRegex(ValueError, "section 1 is outside"):
            gcdol.Dol(path)
        path.write_bytes(b"short")
        with self.assertRaisesRegex(ValueError, "incomplete DOL header"):
            gcdol.Dol(path)

    def test_dol_rejects_overlapping_sections_and_wraparound_bss(self):
        path = self.root / "test.dol"
        for field, value, diagnostic in (
            (4, 0x102, "overlap in the file"), (0x4C, 0x80000102, "overlap in guest memory"),
        ):
            data = self.dol_image()
            struct.pack_into(">I", data, field, value)
            path.write_bytes(data)
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, diagnostic):
                gcdol.Dol(path)
        data = self.dol_image()
        struct.pack_into(">II", data, 0xD8, 0xFFFFFFFC, 8)
        path.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "BSS extends outside"):
            gcdol.Dol(path)
        path.write_bytes(bytes(256))
        with self.assertRaisesRegex(ValueError, "no mapped DOL sections"):
            gcdol.Dol(path)

    def test_failed_analysis_neither_publishes_nor_leaks_an_output(self):
        target = self.root / "cfg.json"

        def failed(command, **kwargs):
            Path(command[-1]).write_text("partial", encoding="utf-8")
            raise subprocess.CalledProcessError(1, command)

        with patch.object(gcdol.subprocess, "run", side_effect=failed), patch.object(tempfile, "tempdir", str(self.root)):
            for destination in (target, None):
                with self.assertRaises(subprocess.CalledProcessError):
                    gcdol.run_qilin("qilin", "test.dol", "cfg", destination)
                self.assertEqual(list(self.root.iterdir()), [])

    def test_completed_analysis_is_parsed_before_becoming_a_cache(self):
        target = self.root / "cfg.json"

        def completed(command, **kwargs):
            Path(command[-1]).write_text('{"functions":[]}', encoding="utf-8")

        with patch.object(gcdol.subprocess, "run", side_effect=completed) as child:
            self.assertEqual(gcdol.run_qilin("qilin", "test.dol", "cfg", target), {"functions": []})
            self.assertEqual(gcdol.run_qilin("qilin", "test.dol", "cfg", target), {"functions": []})
            self.assertEqual(child.call_count, 1)
        self.assertEqual(list(self.root.iterdir()), [target])

    def test_cache_refreshes_for_newer_inputs_and_repairs_invalid_cached_data(self):
        dol = self.root / "main.dol"
        binary = self.root / "qilin"
        target = self.root / "cfg.json"
        for path in (dol, binary, target):
            path.touch()

        def completed(command, **kwargs):
            Path(command[-1]).write_text('{"functions":[]}', encoding="utf-8")

        with patch.object(gcdol.subprocess, "run", side_effect=completed) as child:
            self.assertEqual(gcdol.run_qilin(binary, dol, "cfg", target), {"functions": []})
            for index, path in enumerate((dol, binary), 2):
                modified = target.stat().st_mtime_ns
                os.utime(path, ns=(modified, modified + 1_000_000_000))
                gcdol.run_qilin(binary, dol, "cfg", target)
                self.assertEqual(child.call_count, index)
                os.utime(path, ns=(modified - 1_000_000_000, modified - 1_000_000_000))
            gcdol.run_qilin(binary, dol, "cfg", target)
            self.assertEqual(child.call_count, 3)

    def test_malformed_analysis_and_cache_aliases_never_replace_inputs(self):
        dol, target = self.root / "main.dol", self.root / "cfg.json"
        dol.write_bytes(b"original")
        alias = self.root / "alias.json"
        alias.hardlink_to(dol)
        with self.assertRaisesRegex(ValueError, "cache must be separate"):
            gcdol.run_qilin("qilin", dol, "cfg", alias)
        self.assertEqual(dol.read_bytes(), b"original")

        def invalid(command, **kwargs):
            Path(command[-1]).write_text('{"functions":[{"start":"80000020","end":"80000010"}]}', encoding="utf-8")

        with patch.object(gcdol.subprocess, "run", side_effect=invalid):
            with self.assertRaisesRegex(ValueError, "invalid CFG function 1"):
                gcdol.run_qilin("qilin", dol, "cfg", target)
        with patch.object(gcdol.subprocess, "run"):
            with self.assertRaisesRegex(ValueError, "produced no instructions"):
                gcdol.run_qilin("qilin", dol, "insns", target)
        self.assertFalse(target.exists())

    def test_input_replacement_during_analysis_keeps_previous_cache(self):
        dol, target = self.root / "main.dol", self.root / "cfg.json"
        target.write_text('{"functions":[],"old":true}', encoding="utf-8")
        dol.write_bytes(b"analysis input")
        t = dol.stat().st_mtime_ns
        os.utime(target, ns=(t - 1_000_000_000, t - 1_000_000_000))

        def tool_rewrites_dol(command, **kwargs):
            dol.write_bytes(b"new and longer input")
            Path(command[-1]).write_text('{"functions":[]}', encoding="utf-8")

        with patch.object(gcdol.subprocess, "run", side_effect=tool_rewrites_dol):
            with self.assertRaisesRegex(ValueError, "changed while analysis was running"):
                gcdol.run_qilin("qilin", dol, "cfg", target)
        self.assertIn('"old":true', target.read_text(encoding="utf-8"))
        self.assertEqual(set(self.root.iterdir()), {dol, target})

    def test_insn_parser_accepts_spacing_but_reports_an_incomplete_line(self):
        self.assertEqual(gcdol.parse_insns("80000100\t  38600001\t li r3, 1\n"),
                         {0x80000100: (0x38600001, "li", "li r3, 1")})
        with self.assertRaisesRegex(ValueError, "invalid instruction on line 2"):
            gcdol.parse_insns("\n80000100 38600001\n")

    def test_link_map_accepts_uppercase_and_preserves_object_name_after_whitespace(self):
        path = self.root / "debug.MAP"
        path.write_text("1] example (function,global) found in lib.a\t  archive member.o\n"
                        ".text section layout\n"
                        "  800000A0  00000C  800000A0  4 example\tlib.a   archive member.o\n"
                        "Memory map:\n.text 800000A0 0000000C 00000100\n"
                        "Linker generated symbols:\nSymbol Address\n_h 800000BC\n", encoding="latin-1")
        result = gcdol.LinkMap(path)
        symbol, = result.functions()
        self.assertEqual((symbol.name, symbol.obj, symbol.size, symbol.binding), ("example", "archive member.o", 12, "global"))
        self.assertEqual(result.memory[".text"], (0x800000A0, 12))
        self.assertEqual(result.linker, {"_h": 0x800000BC})

    def test_missing_register_setup_has_a_diagnostic(self):
        class MissingReturn:
            entry = 0x100

            def u32(self, address):
                return 0x48000009 if address == self.entry else None

            def is_text(self, address):
                return True

        with self.assertRaisesRegex(SystemExit, "outside mapped code without a return"):
            gcdol.small_data_bases(MissingReturn())

    def test_small_data_bases_accepts_absolute_calls_and_signed_low_halves(self):
        instruction = {
            0x1000: 0x48002003, 0x2000: 0x3C208100, 0x2004: 0x3821FFF0,
            0x2008: 0x3C408040, 0x200C: 0x60420040, 0x2010: 0x3DA08050, 0x2014: 0x4E800020,
        }
        dol = SimpleNamespace(entry=0x1000, u32=instruction.get, is_text=lambda address: address in instruction)
        self.assertEqual(gcdol.small_data_bases(dol), (0x80FFFFF0, 0x80400040, 0x80500000))
        dol.is_text = lambda address: address == 0x1000
        with self.assertRaisesRegex(SystemExit, "outside mapped code without a return"):
            gcdol.small_data_bases(dol)

    def test_plan_agrees_with_recompiler_range_rules(self):
        path = self.root / "plan.tsv"
        row = "80000100\t80000200\tlift\touter\n"
        for second, expected in (("80000100\t80000200\tdrop\tconflict", "conflicting plan rows"),
                                 ("80000180\t80000280\tlift\tpartial", "overlaps without nesting"),
                                 ("80000180\t80000180\twrap\tempty", "empty range"),
                                 ("80000180\t80000188\tbad\tunknown", "expected start"),
                                 ("-8000180\t80000188\tdrop\taddress", "invalid range address")):
            with self.subTest(expected=expected):
                path.write_text(row + second, encoding="utf-8")
                with self.assertRaisesRegex(ValueError, rf"plan\.tsv:2: .*{expected}"):
                    gcdol.Plan(path)
        path.write_text(row + "80000180\t80000188\twrap\tinner\n", encoding="utf-8-sig")
        self.assertEqual(gcdol.Plan(path).decide(0x80000184), ("wrap", "inner"))

    def test_reference_tracking_follows_small_data_reassignments_and_register_copies(self):
        def data_refs(*words):
            dol = SimpleNamespace(sections=[(0x100, len(words) * 4, 0, True, 0)],
                                  u32=lambda address: words[(address - 0x100) // 4])
            return port_data.data_references(SimpleNamespace(dol=dol, R=[(0x100, 0x100 + 4 * len(words), [])]),
                                             0x80310000, 0x80320000)[0]

        self.assertEqual(data_refs(0x3C408040, 0x80620010), {0x80400010})  # lis r2 / lwz r3,16(r2)
        self.assertEqual(data_refs(0x3C808040, 0x60840100, 0x60850080), {0x80400100, 0x80400180})
        self.assertEqual(data_refs(0x3C808040, 0x84640004, 0x80A40004), {0x80400004, 0x80400008})
        self.assertEqual(data_refs(0x3C608040, 0x4E800421, 0x38830004), set())  # bctrl drops the known r3
        self.assertEqual(data_refs(0x3C808040, 0x7C852378, 0x80C50004), {0x80400004})  # mr r5,r4

    def test_reference_tracking_follows_indexed_accesses_and_wide_or_immediates(self):
        def indexed(xo, destination, base, index):
            return 31 << 26 | destination << 21 | base << 16 | index << 11 | xo << 1

        def data_refs(*words):
            dol = SimpleNamespace(sections=[(0x100, len(words) * 4, 0, True, 0)],
                                  u32=lambda address: words[(address - 0x100) // 4])
            return port_data.data_references(SimpleNamespace(dol=dol, R=[(0x100, 0x100 + 4 * len(words), [])]),
                                             0x80310000, 0x80320000)[0]

        self.assertEqual(data_refs(0x38800040, 0x64848040, 0x80C40004), {0x80400040, 0x80400044})  # li / oris / lwz
        lis, index = 0x3C808040, 0x38A00004
        self.assertEqual(data_refs(lis, index, indexed(151, 4, 4, 5), 0x80C40008), {0x80400004, 0x80400008})
        self.assertEqual(data_refs(lis, index, indexed(55, 6, 4, 5), 0x80C40008), {0x80400004, 0x8040000C})
        self.assertEqual(data_refs(lis, index, indexed(535, 4, 4, 5), 0x80C40008), {0x80400004, 0x80400008})
        self.assertEqual(data_refs(lis, index, indexed(23, 4, 4, 5), 0x80C40008), {0x80400004})

    def test_reference_tracking_reports_a_function_that_ends_outside_the_dol(self):
        dol = SimpleNamespace(sections=[(0x100, 4, 0, True, 0)], u32=lambda a: 0x3C808040 if a == 0x100 else None)
        with self.assertRaisesRegex(ValueError, "function at 00000100 extends outside the DOL at 00000104"):
            port_data.data_references(SimpleNamespace(dol=dol, R=[(0x100, 0x108, [])]), 0, 0)

    def test_missing_or_truncated_rom_copy_table_has_a_diagnostic(self):
        missing = SimpleNamespace(sections=[(0x100, 24, 0, True, 0)], u32=lambda _: 0)
        with self.assertRaisesRegex(ValueError, "was not found"):
            port_data.retail_sections(missing)
        shortened = SimpleNamespace(sections=missing.sections, u32=lambda _: 0x100)
        with self.assertRaisesRegex(ValueError, "outside .init"):
            port_data.retail_sections(shortened)

    def test_rom_copy_table_can_follow_a_false_signature_and_rejects_bad_clear_ranges(self):
        words = {0x1000: 0x1000, 0x1004: 0x1000}
        actual = 0x1040
        for index in range(11):
            start = 0x1000 + 4 * index
            at = actual + 12 * index
            words.update({at: start, at + 4: start, at + 8: 4})
        clear = actual + 12 * 12
        for index in range(3):
            words[clear + 8 * index], words[clear + 8 * index + 4] = 0x1200 + 4 * index, 4
        fixture = SimpleNamespace(sections=[(0x1000, 0x200, 0, True, 0)], u32=lambda address: words.get(address, 0))
        self.assertEqual(port_data.retail_sections(fixture)[".text"], (0x100C, 0x1010))
        self.assertEqual(port_data.retail_sections(fixture)[".sbss2"], (0x1208, 0x120C))
        words[actual + 12] = 0x3000
        with self.assertRaisesRegex(ValueError, "mapped DOL sections"):
            port_data.retail_sections(fixture)
        words[actual + 12] = 0x1004
        words[actual + 12 * 11 + 8] = 4
        with self.assertRaisesRegex(ValueError, "no terminator after eleven sections"):
            port_data.retail_sections(fixture)
        words[actual + 12 * 11 + 8] = 0
        words[clear] = 0xFFFFFFFE
        with self.assertRaisesRegex(ValueError, "BSS table extends outside"):
            port_data.retail_sections(fixture)

    def test_reference_lookup_handles_cycles_and_checks_full_symbol_and_vtable_ranges(self):
        data = port_data.Data.__new__(port_data.Data)
        a, b = ("first", "lib", "obj"), ("second", "lib", "obj")
        words = [0, 0, 0x1100]
        data.port = SimpleNamespace(map=SimpleNamespace(kind={a: ("notype", ""), b: ("section", "")}),
                                    dol=SimpleNamespace(u32=lambda address: words[(address - 0x1000) // 4]),
                                    rindex={0x1100})
        data.up = {a: b, b: a}
        data.referenced = {0x1000}
        self.assertIsNone(data.referrer(a))
        self.assertFalse(data.plausible(SimpleNamespace(name="large", size=20), 0x1000, 0x1000, 0x1010))
        self.assertTrue(data.vtable(0x1000, 12))
        self.assertFalse(data.vtable(0x1000, 13))
        words[1] = 0x80
        self.assertFalse(data.vtable(0x1000, 12))

    def test_native_pointer_scanner_handles_moves_or_immediates_and_register_clobbers(self):
        def scan(*words):
            memory = {4 * index: word for index, word in enumerate(words)}
            return list(gcdol.built_addresses(SimpleNamespace(u32=memory.get), 0, len(words) * 4))

        self.assertEqual(scan(0x3C808040, 0x7C852378, 0x60A50008), [(8, 0x80400008)])
        self.assertEqual(scan(0x38800018, 0x64848040), [(4, 0x80400018)])
        self.assertEqual(scan(0x3C808040, 0x80830004, 0x38840008), [])  # lwz overwrites the saved high half
        self.assertEqual(scan(0x3C808040, 0x4BFFFFFD, 0x38840008), [])  # bl may replace r4
        self.assertEqual(scan(0x3C808040, 0x48000008, 0x38840008), [])  # b prevents fallthrough

    def test_symbol_reader_reports_bad_addresses_and_wrapping_ranges(self):
        path = self.root / "symbols.txt"
        path.write_text("  # ignored\n80003100 4 Float fixture sample.o\n", encoding="utf-8")
        self.assertEqual(gcdol.read_symbols(path)[0], (0x80003100, 4, "Float", "fixture", "sample.o", "A"))
        for start, size, error in (("badhex", "4", "hexadecimal address and size"),
                                   ("FFFFFFFC", "8", "wraps past")):
            path.write_text(f"# entries\n{start} {size} Float fixture sample.o\n", encoding="utf-8")
            with self.subTest(start=start), self.assertRaisesRegex(ValueError, rf"symbols\.txt:2: .*{error}"):
                gcdol.read_symbols(path)

    def test_native_table_parser_ignores_commented_bindings(self):
        path = self.root / "native.cpp"
        path.write_text('// {"Muted", old_handler},\n'
                        '/* {"Muted", old_handler}, {0x80003104u, "Hidden", old_handler}, */\n'
                        'const build::Native table[] = {\n'
                        '    {"Active", handler, "Title // retained"},\n'
                        '};\n', encoding="utf-8")
        with patch.object(gcdol, "build_places", return_value={"Muted": 0x80003100, "Active": 0x80003108}):
            bindings = gcdol.native_tables([self.root])
            self.assertEqual([(address, label) for address, label, *_ in bindings], [(0x80003108, "Title // retained")])
            with self.assertRaisesRegex(ValueError, "native source directory not found"):
                gcdol.native_tables([self.root / "missing"])

    def test_native_audit_reports_dropped_targets_and_preserves_input_and_peer_temporary(self):
        names, source, plan = (self.root / filename for filename in ("symbols.txt", "input.dol", "plan.tsv"))
        cfg, report, other = (self.root / filename for filename in ("cfg.json", "audit.txt", "audit.txt.tmp"))
        data = self.dol_image()
        struct.pack_into(">I", data, 0x100, 0x4E800020)
        struct.pack_into(">I", data, 0x104, 0x4E800020)
        for at, value in ((4 * 7, 0x108), (0x48 + 4 * 7, 0x80001100), (0x90 + 4 * 7, 4)):
            struct.pack_into(">I", data, at, value)
        data += struct.pack(">I", 0x80001000)
        source.write_bytes(data)
        cfg.write_text(json.dumps({"functions": [
            {"start": "80000100", "end": "80000104", "calls": ["80002000"]},
            {"start": "80001000", "end": "80001004"}, {"start": "80002000", "end": "80002004"},
        ]}), encoding="utf-8")
        names.write_text("80000100 04 Calls fixture code.o\n80001000 04 Pointed fixture code.o\n"
                         "80002000 04 Dropped fixture code.o\n", encoding="utf-8")
        plan.write_text("80000100\t80000104\tlift\tfixture\n80001000\t80002004\tdrop\tfixture\n", encoding="utf-8")
        other.write_text("other writer's data", encoding="utf-8")
        args = ["audit_natives.py", str(cfg), "--symbols", str(names), "--dol", str(source), "--plan", str(plan),
                "--sources", str(self.root), "-o"]
        with patch.object(sys, "argv", [*args, str(source)]):
            with self.assertRaisesRegex(ValueError, "output must be separate"):
                audit_natives.main()
        with patch.object(sys, "argv", [*args, str(report)]), redirect_stdout(StringIO()):
            self.assertEqual(audit_natives.main(), 1)
        result = report.read_text(encoding="utf-8")
        self.assertIn("80002000 Dropped", result)
        self.assertIn("80001000 Pointed", result)
        self.assertIn("called from: 80000100 Calls", result)
        self.assertEqual(source.read_bytes(), data)
        self.assertEqual(other.read_text(encoding="utf-8"), "other writer's data")


if __name__ == "__main__":
    unittest.main()
