#!/usr/bin/env python3
"""tools/shader_build_common.py's generated files: the mode a new one gets, and the
script its messages name. Offline, no shader compiler.

  python3 tools/tests/shader_build_test.py
"""
import http.client
import io
import os
import pathlib
import ssl
import stat
import struct
import sys
import tempfile
import unittest
import urllib.error
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import shader_build_common as shaders  # noqa: E402
import fsr3_sdk as fsr  # noqa: E402
from gen import fsr3_motion_spirv as motion  # noqa: E402

WORDS = (0x07230203, 0x00010600, 0, 1, 0, 0x00010000)
FRAGMENT = (0x07230203, 0x00010600, 0, 2, 0, 0x0005000F, 4, 1, 1852399981, 0)

def instruction(op, *args):
    return ((len(args) + 1) << 16 | op, *args)


def synthetic_module(*instructions, bound=64):
    words = [0x07230203, 0x00010300, 0, bound, 0]
    for row in instructions:
        words.extend(row)
    return struct.pack(f"<{len(words)}I", *words)


COMPUTE = instruction(15, 5, 7, 0x5343)
LOCAL = instruction(16, 7, 17, 8, 8, 1)


class ShaderBuildTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = pathlib.Path(folder.name)

    def test_cpp_reserved_names_are_refused(self):
        # Metal's language is C++: a shader with a variable named `register` is refused there.
        def module(name, member=False):
            text = name.encode() + b"\0"
            text += b"\0" * (-len(text) % 4)
            body = struct.unpack(f"<{len(text) // 4}I", text)
            operands = (1, 0, *body) if member else (1, *body)
            return (0x07230203, 0x00010600, 0, 2, 0, (len(operands) + 1) << 16 | (6 if member else 5), *operands)

        for name, member in (("register", False), ("register", True), ("template", False), ("this(u1;", False)):
            with self.subTest(name=name, member=member), self.assertRaisesRegex(ValueError, "reserved word in C"):
                shaders.checked_words(module(name, member), "shader")
        for name in ("reg", "registers", "main", ""):
            with self.subTest(name=name):
                shaders.checked_words(module(name), "shader")

    @unittest.skipIf(os.name == "nt", "POSIX file modes")
    def test_generated_file_modes(self):
        # A new file is an ordinary one (umask respected), not NamedTemporaryFile's 0600;
        # a replaced one keeps its own.
        target = self.root / "new.inc"
        old = os.umask(0o022)
        try:
            shaders.write_generated(target, ["new"])
        finally:
            os.umask(old)
        self.assertEqual(stat.S_IMODE(target.stat().st_mode), 0o644)
        target.chmod(0o640)
        shaders.write_generated(target, ["changed"])
        self.assertEqual(stat.S_IMODE(target.stat().st_mode), 0o640)

    def test_write_replaces_and_leaves_no_temporary(self):
        target = self.root / "shader.inc"
        shaders.write_generated(target, ["first"])
        shaders.write_generated(target, ["second"])
        self.assertEqual(target.read_bytes(), b"second\n")
        self.assertEqual(list(self.root.iterdir()), [target])

    def test_generated_file_can_fill_the_filesystem_basename_limit(self):
        base = "s" * 251 + ".inc"
        # Anchor the assertion at the filesystem's actual support for this basename.
        target = self.root / base
        try:
            target.write_bytes(b"first")
        except OSError as error:
            self.skipTest(f"filesystem cannot create a long basename: {error}")
        shaders.write_generated(target, ["updated"])
        self.assertEqual(target.read_bytes(), b"updated\n")
        self.assertEqual(list(self.root.iterdir()), [target])

    def test_compiler_fallback_finds_historical_cmake_binary(self):
        exe = "glslangValidator.exe" if os.name == "nt" else "glslangValidator"
        compiler = self.root / "build-local" / "_deps" / "glslang-build" / "StandAlone" / "Release" / exe
        compiler.parent.mkdir(parents=True)
        compiler.touch()
        with patch.dict(os.environ, {"GLSLANG_VALIDATOR": ""}), patch.object(shaders.shutil, "which", return_value=None):
            self.assertEqual(shaders.find_compiler(self.root, None), str(compiler))

    def test_only_requires_a_specific_group_when_basenames_are_shared(self):
        groups = [(self.root / "first", self.root / "a" / "shaders.inc", []),
                  (self.root / "second", self.root / "b" / "shaders.inc", [])]
        with self.assertRaisesRegex(ValueError, "choose a repository-relative path"):
            shaders.select_group(self.root, groups, "shaders.inc")
        self.assertEqual(shaders.select_group(self.root, groups, ".\\b\\shaders.inc"), [groups[1]])

    def test_compiler_must_write_a_new_output(self):
        target = self.root / "shader.spv"
        target.touch()
        source = self.root / "variant.frag"
        process = shaders.subprocess.CompletedProcess([], 0, "wrapper did not compile")
        with patch.object(shaders.subprocess, "run", return_value=process):
            with self.assertRaisesRegex(ValueError, "success on variant.frag without writing SPIR-V"):
                shaders.compile_words("wrapper", source, target)
        self.assertFalse(target.exists())

    def test_compiler_timeout_names_the_shader_variant(self):
        with patch.object(shaders.subprocess, "run",
                          side_effect=shaders.subprocess.TimeoutExpired("wrapper", timeout=120)):
            with self.assertRaisesRegex(ValueError, "timed out compiling variant.frag -DCOVERAGE"):
                shaders.compile_words("wrapper", self.root / "variant.frag", self.root / "out.spv", ("-DCOVERAGE",))

    def test_wrapper_cannot_pass_a_shader_of_the_wrong_stage(self):
        output = self.root / "out.spv"

        def write_fragment(command, **kwargs):
            output.write_bytes(struct.pack(f"<{len(FRAGMENT)}I", *FRAGMENT))
            return shaders.subprocess.CompletedProcess(command, 0, "")

        with patch.object(shaders.subprocess, "run", side_effect=write_fragment):
            with self.assertRaisesRegex(ValueError, "no vert entry point"):
                shaders.compile_words("wrapper", self.root / "shader.glsl", output, ("-S", "vert"))
            self.assertEqual(shaders.compile_words("wrapper", self.root / "shader.glsl", output, ("-S", "frag")), FRAGMENT)

    def test_rejects_unknown_spirv_versions_and_invalid_entry_point_ids(self):
        for version in (0x00010700, 0x00010601, 0):
            with self.subTest(version=version), self.assertRaisesRegex(ValueError, "unsupported SPIR-V version"):
                shaders.checked_words((FRAGMENT[0], version, *FRAGMENT[2:]), "variant.frag")
        for entry_id in (0, FRAGMENT[3]):
            with self.subTest(entry_id=entry_id), self.assertRaisesRegex(ValueError, "invalid SPIR-V entry point"):
                shaders.checked_words((*FRAGMENT[:7], entry_id, *FRAGMENT[8:]), "variant.frag", "frag")

    def test_check_rejects_unexpected_statements_and_wrong_stages_in_the_generated_header(self):
        body = ", ".join(f"0x{word:08x}" for word in FRAGMENT)
        header = f"#pragma once\n#include <cstdint>\ninline constexpr uint32_t variant[] = {{{body},}};\n"
        self.assertEqual(shaders.check_generated(header, ["variant"], "file.inc", {"variant": "frag"})["variant"], FRAGMENT)
        with self.assertRaisesRegex(ValueError, "no vert entry point"):
            shaders.check_generated(header, ["variant"], "file.inc", {"variant": "vert"})
        with self.assertRaisesRegex(ValueError, "unexpected content"):
            shaders.check_generated(header + "#include \"other.inc\"\n", ["variant"], "file.inc")

    def test_messages_name_the_running_script(self):
        src = self.root / "src"
        src.mkdir()
        (src / "a.frag").write_bytes(b"fixture")
        target = self.root / "shader.inc"
        target.write_text("stale\n", encoding="utf-8")
        script = self.root / "tools" / "other_shaders.py"
        with patch.object(shaders.sys, "argv", [str(script)]):
            with self.assertRaisesRegex(ValueError, r"out of date: run tools/other_shaders\.py"):
                shaders.run_group(self.root, None, src, target, [("a.frag", "fixture", ())], checking=True)
            with patch.object(shaders, "compile_words", return_value=WORDS):
                shaders.run_group(self.root, "test-compiler", src, target, [("a.frag", "fixture", ())],
                                  checking=False)
        self.assertTrue(target.read_text(encoding="utf-8").startswith(
            "// Generated by tools/other_shaders.py from src/"))
        # A script outside the tree is named by its file name, not a path that doesn't exist here.
        with patch.object(shaders.sys, "argv", [str(pathlib.Path(tempfile.gettempdir()).parent / "x" / "mk.py")]):
            self.assertEqual(shaders.script_name(self.root), "mk.py")

    def test_fsr_reflection_uses_the_compute_entry_point_local_size(self):
        wrong_entry = instruction(16, 8, 17, 32, 8, 1)
        self.assertEqual(fsr.reflect(synthetic_module(COMPUTE, LOCAL, wrong_entry)), ((8, 8, 1), []))
        for rows, error in (
            ((COMPUTE, wrong_entry), "compute entry point has no local workgroup size"),
            ((COMPUTE, LOCAL, instruction(16, 7, 17, 2, 2, 1)), "conflicting workgroup sizes"),
            ((COMPUTE, LOCAL, instruction(15, 5, 8, 0x43)), "expected one compute entry point"),
            ((COMPUTE, instruction(16, 7, 17, 8, 0, 1)), "invalid local workgroup size"),
        ):
            with self.subTest(rows=rows), self.assertRaisesRegex(ValueError, error):
                fsr.reflect(synthetic_module(*rows))

    def test_fsr_reflection_rejects_invalid_resource_metadata(self):
        image = instruction(25, 8, 3, 1, 0, 0, 0, 1, 0)
        binding = instruction(71, 21, 33, 2)
        pointer, variable = instruction(32, 20, 0, 8), instruction(59, 20, 21, 0)
        named = instruction(5, 21, 0x00636F64)
        spv = synthetic_module(COMPUTE, LOCAL, image, pointer, variable, named, binding)
        self.assertEqual(fsr.reflect(spv)[1], [(0, 2, 0, "doc")])
        for rows, error in (
            ((image, pointer, variable, instruction(5, 21, 0x74736574), binding), "unterminated resource name"),
            ((image, instruction(32, 20, 12, 8), variable, binding), "inconsistent SPIR-V storage classes"),
            ((instruction(25, 8, 3, 1, 0, 0, 0, 0, 0), pointer, variable, binding), "identify its descriptor type"),
        ):
            with self.subTest(rows=rows), self.assertRaisesRegex(ValueError, error):
                fsr.reflect(synthetic_module(COMPUTE, LOCAL, *rows))

    def test_fsr_atomic_images_require_32_bit_integers(self):
        atomic_image = (
            instruction(25, 8, 3, 1, 0, 0, 0, 2, 0),
            instruction(32, 20, 0, 8), instruction(59, 20, 21, 0),
            instruction(60, 31, 32, 21, 4, 5),
        )
        for width in (16, 64):
            with self.subTest(width=width), self.assertRaisesRegex(ValueError, "requires a 32-bit integer"):
                fsr.image_formats(synthetic_module(instruction(21, 3, width, 0), *atomic_image))
        transformed = fsr.decode_spirv(fsr.image_formats(synthetic_module(instruction(21, 3, 32, 0), *atomic_image)))
        self.assertEqual(transformed[5 + 4 + 8], 33)

    def test_fsr_widening_checks_that_new_result_ids_fit(self):
        rows = (instruction(22, 1, 32), instruction(23, 2, 1, 3),
                instruction(44, 2, 3, 4, 4, 4), instruction(99, 5, 6, 3))
        with self.assertRaisesRegex(ValueError, "exceeds the SPIR-V ID range"):
            fsr.widen_writes(synthetic_module(*rows, bound=0xFFFFFFFF))
        self.assertEqual(fsr.decode_spirv(fsr.widen_writes(synthetic_module(*rows)))[3], 67)

    def test_fsr_dxc_cache_requires_a_nonempty_executable(self):
        archive = self.root / "dxc.zip"
        executable = "bin/x64/dxc.exe"
        with zipfile.ZipFile(archive, "w") as package:
            package.writestr(executable, b"")
        payload = archive.read_bytes()
        pin = {"Windows": ("https://fixture.invalid/dxc.zip", fsr.sha256(payload), executable)}
        with patch.object(fsr.platform, "system", return_value="Windows"), patch.object(fsr, "DXC", pin), \
                patch.object(fsr, "download", return_value=payload) as downloader:
            with self.assertRaisesRegex(ValueError, "missing a nonempty"):
                fsr.fetch_dxc(self.root)
            folder = self.root / f"dxc-{fsr.DXC_VERSION}-windows-{fsr.sha256(payload)[:12]}"
            self.assertFalse(folder.exists())
            candidate = folder / executable
            candidate.parent.mkdir(parents=True)
            candidate.touch()
            with self.assertRaisesRegex(ValueError, "incomplete DXC"):
                fsr.fetch_dxc(self.root)
            self.assertEqual(downloader.call_count, 1)

    def test_fsr_compiler_deadline_identifies_the_pass(self):
        with patch.object(fsr.subprocess, "run",
                          side_effect=fsr.subprocess.TimeoutExpired("dxc", timeout=120)):
            with self.assertRaisesRegex(ValueError, "timed out compiling fixture.hlsl"):
                fsr.compile_pass("fake-dxc", self.root, "fixture.hlsl", {"setting": 1}, self.root)

    def test_fsr_validator_timeout_leaves_the_previous_headers_intact(self):
        destination = self.root / "generated"
        destination.mkdir()
        header = destination / "fsr3_upscale_spirv.inc"
        header.write_text("previous header", encoding="utf-8")

        def stage_license(source, pinning):
            license_file = source / fsr.SDK_LICENCE
            license_file.parent.mkdir(parents=True)
            license_file.write_text("These source files\n", encoding="utf-8")

        argv = ["fsr3_sdk.py", "--work", str(self.root / "work"), "--dxc", "dxc", "--spirv-val", "validator"]
        with patch.object(sys, "argv", argv), patch.object(fsr, "OUT", destination), patch.object(fsr, "FILES", {}), \
                patch.object(fsr, "fetch_sdk", side_effect=stage_license), \
                patch.object(fsr, "compile_pass", return_value=synthetic_module(COMPUTE, LOCAL)), \
                patch.object(fsr.subprocess, "run", side_effect=fsr.subprocess.TimeoutExpired("validator", timeout=60)):
            with self.assertRaisesRegex(ValueError, "spirv-val timed out validating .*prepare_inputs_pass.hlsl"):
                fsr.main()
        self.assertEqual(header.read_text(encoding="utf-8"), "previous header")
        self.assertEqual(list(destination.iterdir()), [header])

    def test_fsr_generated_metadata_is_checked_against_its_modules(self):
        body = synthetic_module(COMPUTE, LOCAL, instruction(25, 8, 3, 1, 0, 0, 0, 1, 0),
                                instruction(32, 20, 0, 8), instruction(59, 20, 21, 0),
                                instruction(5, 21, 0x00633B62), instruction(71, 21, 33, 2))
        staged = self.root / "fixture.inc"
        lines = []
        fsr.emit(lines, "fixture", body, (8, 8, 1), [(0, 2, 0, "b;c")], "synthetic module")
        original = "\n".join(lines)
        staged.write_text(original, encoding="utf-8")
        self.assertEqual(fsr.read_generated_header(staged), {"fixture"})
        for changed, error in (
            (original + original, "duplicate FSR 3 shader metadata"),
            (original.replace("{8, 8, 1}", "{8, 4, 1}"), "workgroup size differs"),
            (original.replace("{0, 2, FSR3_SAMPLED}", "{0, 3, FSR3_SAMPLED}"), "bindings differ"),
            (original.replace('"b;c"', '"other"'), "descriptor names differ"),
            (original.replace("_names", "_bad"), "every FSR 3 shader needs"),
        ):
            with self.subTest(error=error):
                staged.write_text(changed, encoding="utf-8")
                with self.assertRaisesRegex(ValueError, error):
                    fsr.read_generated_header(staged)

    def test_fsr_offline_check_covers_every_committed_shader_variant(self):
        repo = pathlib.Path(__file__).resolve().parents[2]
        self.assertEqual(fsr.check_generated_headers(repo / "mkdd/src/fsr3"), (12, 17))
        fg = {name for name, _ in fsr.FG_PASSES}
        up = {name for name, _, _ in fsr.UP_PASSES}
        first = next(iter(up))
        with patch.object(fsr, "read_generated_header", return_value=up - {first} | {first + "_ldr"}):
            with self.assertRaisesRegex(ValueError, "required passes and variants"):
                fsr.check_generated_headers(self.root)
        with patch.object(fsr, "read_generated_header", side_effect=[up, fg - {next(iter(fg))}]):
            with self.assertRaisesRegex(ValueError, "frame-generation shaders differ"):
                fsr.check_generated_headers(self.root)

    def test_motion_header_can_be_checked_offline(self):
        repo = pathlib.Path(__file__).resolve().parents[2]
        self.assertEqual(list(motion.check(repo)), [name for _, name, _ in motion.SHADERS])

    def test_motion_generator_preflights_all_sources_and_preserves_previous_output(self):
        output = self.root / motion.GENERATED
        output.parent.mkdir(parents=True)
        output.write_text("previous", encoding="utf-8")
        with patch.object(motion, "compile_words") as compiler:
            with self.assertRaisesRegex(ValueError, "shader source not found"):
                motion.build(self.root, "compiler", None)
            compiler.assert_not_called()
        for name, _, _ in motion.SHADERS:
            (output.parent / name).touch()
        with patch.object(motion, "compile_words", return_value=WORDS), \
                patch.object(shaders.subprocess, "run", side_effect=shaders.subprocess.TimeoutExpired("validator", timeout=60)):
            with self.assertRaisesRegex(ValueError, "spirv-val timed out validating fsr3_motion.comp"):
                motion.build(self.root, "compiler", "validator")
        self.assertEqual(output.read_text(encoding="utf-8"), "previous")

    def test_download_second_address(self):
        first = "https://raw.githubusercontent.com/owner/name/c0/a/file.h"
        second = "https://cdn.jsdelivr.net/gh/owner/name@c0/a/file.h"
        self.assertEqual(shaders.second_address(first), second)
        for other in ("https://raw.githubusercontent.com/Qilin1066/name/c0/a.h", "https://example.invalid/a/b/c/d"):
            self.assertIsNone(shaders.second_address(other))

        def tried(second_answers):
            asked = []

            def urlopen(request, timeout):
                asked.append(request.full_url)
                if request.full_url == second and second_answers:
                    return io.BytesIO(b"whole")
                raise urllib.error.HTTPError(request.full_url, 503, "refused", None, None)

            with patch.object(shaders.urllib.request, "urlopen", urlopen), patch.object(shaders.time, "sleep"), \
                 patch.object(shaders.sys, "stderr", io.StringIO()):
                try:
                    return shaders.download(first), asked
                except OSError as error:
                    return error.code, asked

        # Refused twice: then the second address, and the first again where that has nothing either.
        self.assertEqual(tried(True), (b"whole", [first, first, second]))
        self.assertEqual(tried(False), (503, [first, first, second, first, second, first]))

    def test_download_tries_again(self):
        class Answer:
            def __init__(self, data):
                self.data = data

            def __enter__(self):
                return self

            def __exit__(self, *_):
                return False

            def read(self):
                if isinstance(self.data, Exception):
                    raise self.data
                return self.data

        def refused(code):
            return urllib.error.HTTPError("https://example.invalid/a", code, "refused", None, None)

        def tried(answers):
            with patch.object(shaders.urllib.request, "urlopen", side_effect=answers) as urlopen, \
                 patch.object(shaders.time, "sleep") as sleep, patch.object(shaders.sys, "stderr", io.StringIO()):
                try:
                    data = shaders.download("https://example.invalid/a")
                except OSError as error:
                    data = error
                return data, urlopen.call_count, [call.args[0] for call in sleep.call_args_list]

        # A busy server, a connection refused, one broken off in the middle: again, each time after a longer pause.
        broken = http.client.IncompleteRead(b"par")
        self.assertEqual(tried([refused(503), urllib.error.URLError(ConnectionResetError()), Answer(broken), Answer(b"whole")]),
                         (b"whole", 4, [3, 10, 30]))
        self.assertEqual(tried([refused(429), Answer(b"whole")]), (b"whole", 2, [3]))
        # Not without end, and not for an answer that stays the same.
        error, tries, _ = tried([refused(503)] * 9)
        self.assertEqual((error.code, tries), (503, 4))
        for lasting in (refused(404), refused(403), urllib.error.URLError(ssl.SSLCertVerificationError("not trusted"))):
            error, tries, _ = tried([lasting] * 9)
            self.assertIs(error, lasting)
            self.assertEqual(tries, 1)


if __name__ == "__main__":
    unittest.main()
