import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from shell_syntax_test import find_shell


ROOT = Path(__file__).resolve().parents[2]
SHELL = find_shell("sh")


@unittest.skipUnless(SHELL, "requires a POSIX shell")
class WindowsCompileCheckTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.output = self.root / "test outputs"
        script = self.root / "tools/check/windows_compile.sh"
        script.parent.mkdir(parents=True)
        shutil.copyfile(ROOT / "tools/check/windows_compile.sh", script)
        compiler = self.root / "compiler tools" / "mock-cxx"
        compiler.parent.mkdir()
        compiler.write_text(
            '#!/bin/sh\n'
            'set -eu\n'
            'output=\n'
            'while [ "$#" -gt 0 ]; do\n'
            '  case "$1" in\n'
            '    -o) shift; output=$1 ;;\n'
            '    -fsyntax-only) [ "$CHECK_FIXTURE" != fail-syntax ]; exit $? ;;\n'
            '  esac\n'
            '  shift\n'
            'done\n'
            '[ -n "$output" ]\n'
            'case "$CHECK_FIXTURE:$output" in\n'
            '  fail-link:*/settings_test.exe) exit 4 ;;\n'
            '  empty-link:*/settings_test.exe) : > "$output"; exit 0 ;;\n'
            'esac\n'
            'printf "compiler fixture: %s\\n" "$(basename "$output")" > "$output"\n',
            encoding="utf-8", newline="\n")
        compiler.chmod(0o755)
        for part in ("host/src", "mkdd/src", "mkdd/src/fsr3"):
            path = self.root / part / "sample.cpp"
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("int test();\n")

    def invoke(self, *arguments, mode="", compiler="./compiler tools/mock-cxx", imgui=""):
        env = os.environ | {"QILIN_WINDOWS_CXX": compiler, "CHECK_FIXTURE": mode, "IMGUI_DIR": imgui}
        env["PATH"] = str(Path(SHELL).parent) + os.pathsep + env.get("PATH", "")
        return subprocess.run([SHELL, "tools/check/windows_compile.sh", "test outputs", *arguments],
                              cwd=self.root, env=env, capture_output=True, text=True, timeout=3.5)

    def test_compiler_and_dependency_preflight(self):
        result = self.invoke(compiler="./missing-cxx")
        self.assertEqual(result.returncode, 2)
        self.assertIn("compiler not found", result.stderr)
        self.assertFalse(self.output.exists())
        result = self.invoke("dependency folder", "extra argument")
        self.assertIn("Usage:", result.stderr)

        result = self.invoke(imgui="explicit imgui")
        self.assertIn("missing or empty game dependency", result.stderr)
        self.assertFalse(self.output.exists())

    def test_new_outputs_and_failed_compiler_outputs(self):
        result = self.invoke()
        self.assertEqual(result.returncode, 0, result.stderr)
        generated = {p.name: p.read_bytes() for p in self.output.iterdir()}
        self.assertEqual(set(generated), {"threads_test.exe", "settings_test.exe"})
        for kind in ("fail-link", "empty-link"):
            with self.subTest(kind=kind):
                result = self.invoke(mode=kind)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual({p.name: p.read_bytes() for p in self.output.iterdir()}, generated)
        self.assertIn("compiler did not produce settings_test.exe", result.stderr)

    def test_invalid_output_directory_preserves_other_files(self):
        self.output.mkdir()
        previous = self.output / "threads_test.exe"
        previous.write_bytes(b"previous")
        (self.output / "settings_test.exe").mkdir()
        result = self.invoke()
        self.assertIn("output must be a regular file", result.stderr)
        self.assertEqual(previous.read_bytes(), b"previous")
        self.assertEqual(sorted(p.name for p in self.output.iterdir()), ["settings_test.exe", "threads_test.exe"])

    def test_required_headers_and_full_syntax_check(self):
        dependencies = self.root / "dependency folder"
        headers = ("sdl3-src/include/SDL3/SDL.h", "vulkanheaders-src/include/vulkan/vulkan.h", "volk-src/volk.h",
                   "imgui-src/imgui.h", "imgui-src/backends/imgui_impl_sdl3.h", "qilin_post/smaa/AreaTex.h",
                   "qilin_post/fsr1/ffx_fsr1.h")
        for name in headers:
            header = dependencies / name
            header.parent.mkdir(parents=True, exist_ok=True)
            header.write_text("// present\n")
        header.write_bytes(b"")
        result = self.invoke(dependencies.name)
        self.assertIn("empty game dependency", result.stderr)
        self.assertFalse(self.output.exists())
        header.write_text("// repaired\n")
        self.output.mkdir()
        (self.output / "threads_test.exe").write_bytes(b"old threads")
        result = self.invoke(dependencies.name, mode="fail-syntax")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(list(self.output.iterdir()), [self.output / "threads_test.exe"])
        self.assertEqual((self.output / "threads_test.exe").read_bytes(), b"old threads")
        result = self.invoke(dependencies.name)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Every game and host source compiles", result.stdout)


if __name__ == "__main__":
    unittest.main()
