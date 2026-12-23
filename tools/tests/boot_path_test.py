import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "analysis" / "boot_path.py"
BASE = 0x80000000


class BootPathTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        image = bytearray(0x198)
        for index, offset, address, size in ((0, 0x100, 0x100, 0x80), (7, 0x180, 0x180, 12), (8, 0x18C, 0x240, 12)):
            for field, value in ((0, offset), (0x48, BASE + address), (0x90, size)):
                struct.pack_into(">I", image, field + 4 * index, value)
        struct.pack_into(">I", image, 0xE0, BASE + 0x100)
        struct.pack_into(">5I", image, 0x100, 0x48000005, 0x3C208100, 0x3C408000, 0x3DA08000, 0x4E800020)
        struct.pack_into(">2I", image, 0x130, 0x3C608000, 0x38630240)
        struct.pack_into(">3I", image, 0x180, BASE + 0x120, 0, BASE + 0x124)
        struct.pack_into(">3I", image, 0x18C, 0, 0, BASE + 0x140)
        (self.root / "main.dol").write_bytes(image)
        functions = [
            (0x120, 4, "constructor", []),
            (0x124, 4, "past_terminator", []),
            (0x128, 4, "init__6SystemFv", [0x150]),
            (0x12C, 4, "run__6SystemFv", []),
            (0x130, 8, "make__4DemoFv", []),
            (0x140, 4, "virtual_target", []),
        ]
        cfg = {"functions": [{"start": f"{BASE + start:x}", "end": f"{BASE + start + size:x}",
                              "calls": [f"{BASE + target:x}" for target in calls]}
                             for start, size, _, calls in functions]}
        (self.root / "cfg.json").write_text(json.dumps(cfg), encoding="utf-8-sig")
        (self.root / "symbols.txt").write_text(
            "".join(f"{BASE + start:x} {size:x} {name} library object\n" for start, size, name, _ in functions), encoding="utf-8-sig")
        (self.root / "data.txt").write_text(f"{BASE + 0x240:x} c __vt__4Demo library object A\n", encoding="utf-8")
        (self.root / "plan.tsv").write_text(f"{BASE + 0x120:x}\t{BASE + 0x128:x}\tdrop\ttest\n"
                                            f"{BASE + 0x140:x}\t{BASE + 0x144:x}\treplace\ttest\n", encoding="utf-8")

    def run_tool(self, *options):
        return subprocess.run([sys.executable, str(SCRIPT), "cfg.json", "--symbols", "symbols.txt", "--data", "data.txt",
                               "--dol", "main.dol", "--plan", "plan.tsv", *options],
                              cwd=self.root, capture_output=True, text=True, timeout=60)

    def test_ctor_terminator_external_calls_and_class_vtables(self):
        run = self.run_tool("--stage", "Demo")
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn("80000120 constructor DROPPED", run.stdout)
        self.assertNotIn("past_terminator", run.stdout)
        self.assertIn("80000150 ? has no CFG body", run.stdout)
        self.assertIn("virtual 80000140 virtual_target", run.stdout)
        self.assertIn("via make__4DemoFv", run.stdout)

    def test_missing_stage_keeps_existing_report(self):
        report = self.root / "report.txt"
        report.write_text("previous", encoding="utf-8")
        run = self.run_tool("--stage", "Missing", "-o", report.name)
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("class Missing has no functions", run.stderr)
        self.assertEqual(report.read_text(encoding="utf-8"), "previous")

    def test_wrapped_original_remains_visible_to_boot_trace_and_native_audits(self):
        with (self.root / "plan.tsv").open("a", encoding="utf-8") as plan:
            plan.write(f"{BASE + 0x128:x}\t{BASE + 0x12C:x}\twrap\tbridge\n"
                       f"{BASE + 0x150:x}\t{BASE + 0x154:x}\treplace\tmissing\n")
        run = self.run_tool()
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn("init__6SystemFv [bridge] WRAPPED", run.stdout)
        self.assertIn("80000150 ? [missing]", run.stdout)
        (self.root / "native.cpp").write_text('{0x80000128u, "init__6SystemFv", fn}', encoding="utf-8")
        for script in ("audit_natives.py", "check_replacements.py"):
            run = subprocess.run([sys.executable, str(SCRIPT.with_name(script)), "cfg.json", "--sources", ".",
                                  "--symbols", "symbols.txt", "--dol", "main.dol", "--plan", "plan.tsv"],
                                 cwd=self.root, capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 1, run.stderr)
            self.assertIn("80000150", run.stdout)
            self.assertIn("called from", run.stdout)
            self.assertNotIn("rt::provide is fatal", run.stdout)

    def test_pointer_check_keeps_register_state_within_its_function(self):
        image = bytearray((self.root / "main.dol").read_bytes())
        struct.pack_into(">II", image, 0x138, 0x3C608000, 0x38630140)
        struct.pack_into(">III", image, 0x180, 0, 0, 0)
        struct.pack_into(">I", image, 0x194, 0)
        (self.root / "main.dol").write_bytes(image)
        file = self.root / "cfg.json"
        command = [sys.executable, str(SCRIPT.with_name("check_replacements.py")), "cfg.json",
                   "--sources", ".", "--dol", "main.dol", "--plan", "plan.tsv"]
        cfg = json.loads(file.read_text(encoding="utf-8-sig"))
        for separate in (True, False):
            new = [{"start": "80000138", "end": "8000013c" if separate else "80000140"}]
            if separate:
                new.append({"start": "8000013c", "end": "80000140"})
            file.write_text(json.dumps({"functions": cfg["functions"] + new}), encoding="utf-8-sig")
            run = subprocess.run(command, cwd=self.root, capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0 if separate else 1, run.stdout + run.stderr)
            self.assertEqual("code 8000013C" in run.stdout, not separate)

    def test_corrupt_vtable_cannot_point_outside_its_dol_section(self):
        for size in ("10", "b"):
            (self.root / "data.txt").write_text(f"{BASE + 0x240:x} {size} __vt__4Demo library object A\n", encoding="utf-8")
            run = self.run_tool()
            self.assertNotEqual(run.returncode, 0)
            self.assertIn("invalid bounds for vtable", run.stderr)

    def test_symbol_alias_does_not_hide_a_stage_entry(self):
        with (self.root / "symbols.txt").open("a", encoding="utf-8") as file:
            file.write(f"{BASE + 0x128:x} 4 alternate_init library object\n")
        run = self.run_tool()
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn("2. System::init", run.stdout)

    def test_pointer_calls_honor_register_overwrites(self):
        file = self.root / "main.dol"
        cfg_file = self.root / "cfg.json"
        cfg = json.loads(cfg_file.read_text(encoding="utf-8-sig"))
        make = next(function for function in cfg["functions"] if function["start"] == "80000130")
        for overwrite in (False, True):
            image = bytearray(file.read_bytes())
            if overwrite:
                words = (0x3C608000, 0x38600000, 0x38630140)
            else:
                words = (0x3C608000, 0x60640140)
            struct.pack_into(f">{len(words)}I", image, 0x130, *words)
            file.write_bytes(image)
            make["end"] = f"{BASE + 0x130 + len(words) * 4:x}"
            cfg_file.write_text(json.dumps(cfg), encoding="utf-8")
            run = self.run_tool("--stage", "Demo")
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual("ptr     80000140 virtual_target" in run.stdout, not overwrite, run.stdout)

    def test_only_executable_bodies_can_imply_virtual_calls(self):
        plan = self.root / "plan.tsv"
        original = plan.read_text(encoding="utf-8")
        for action in ("replace", "drop", "wrap"):
            plan.write_text(original + f"{BASE + 0x130:x}\t{BASE + 0x138:x}\t{action}\tfixture\n", encoding="utf-8")
            run = self.run_tool("--stage", "Demo")
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual("virtual 80000140 virtual_target" in run.stdout, action == "wrap")

    def test_output_cannot_replace_analysis_inputs(self):
        native = self.root / "native.cpp"
        native.write_text("// local replacement table", encoding="utf-8")
        for target in ("main.dol", "symbols.txt", "cfg.json", "plan.tsv", "data.txt", "native.cpp"):
            before = (self.root / target).read_bytes()
            run = self.run_tool("--sources", ".", "-o", target)
            self.assertNotEqual(run.returncode, 0)
            self.assertIn("output overlaps", run.stderr)
            self.assertEqual((self.root / target).read_bytes(), before)

    def test_cfg_rejects_duplicate_and_unaligned_instruction_addresses(self):
        cfg_file = self.root / "cfg.json"
        cfg = json.loads(cfg_file.read_text(encoding="utf-8-sig"))
        for functions, message in ((cfg["functions"] + cfg["functions"][:1], "duplicate function entry"),
                                   ([{"start": "80000121", "end": "80000124"}], "not word-aligned"),
                                   ([{"start": "80000120", "end": "80000124", "calls": ["80000121"]}], "not word-aligned"),
                                   ([], "CFG contains no retail functions"),
                                   ({}, "CFG must contain a list of functions")):
            cfg_file.write_text(json.dumps({"functions": functions}), encoding="utf-8")
            run = self.run_tool()
            self.assertNotEqual(run.returncode, 0)
            self.assertIn(message, run.stderr)

    def test_output_preserves_other_scratch_file_and_cleans_its_own(self):
        fixed_temp = self.root / "report.txt.tmp"
        fixed_temp.write_text("another writer", encoding="utf-8")
        run = self.run_tool("-o", "report.txt")
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn("static constructors", (self.root / "report.txt").read_text(encoding="utf-8"))
        self.assertEqual(fixed_temp.read_text(encoding="utf-8"), "another writer")
        blocked = self.root / "directory"
        blocked.mkdir()
        run = self.run_tool("-o", blocked.name)
        self.assertNotEqual(run.returncode, 0)
        self.assertNotIn("Traceback", run.stderr)
        self.assertTrue(blocked.is_dir())
        self.assertEqual(list(self.root.glob(".directory.*.tmp")), [])


if __name__ == "__main__":
    unittest.main()
