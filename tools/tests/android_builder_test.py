#!/usr/bin/env python3
"""Android builder checks without downloads, SDK licence acceptance or game data."""
import contextlib
import hashlib
import importlib.util
import io
import json
import os
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import warnings
import zipfile

ROOT = Path(__file__).resolve().parents[2]
ANDROID = ROOT / "tools/player-kit/android"


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


setup = module("android_setup_tested", ANDROID / "android_setup.py")
build = module("build_apk_tested", ANDROID / "build-apk.py")
windows_package = module("windows_package_tested", ANDROID.parent / "package-android-windows.py")


def response(data):
    stream = io.BytesIO(data)
    stream.headers = {"Content-Length": str(len(data))}
    return stream


class InstallerTests(unittest.TestCase):
    @staticmethod
    def fixture_adb(sdk):
        adb = sdk / "platform-tools" / ("adb.exe" if os.name == "nt" else "adb")
        adb.parent.mkdir(parents=True, exist_ok=True)
        adb.write_bytes(b"fixture")
        return adb

    def test_verified_download_reuses_cache_and_replaces_corruption(self):
        data = b"official test tool"
        spec = dict(url="https://example.test/tool.zip", sha256=hashlib.sha256(data).hexdigest())
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary) / "tool.zip"
            with patch.object(setup.urllib.request, "urlopen", return_value=response(data)):
                setup.download(spec, target, lambda *a, **k: None)
            with patch.object(setup.urllib.request, "urlopen", side_effect=AssertionError("cache should be reused")):
                setup.download(spec, target)
            target.write_bytes(b"corrupt")
            with patch.object(setup.urllib.request, "urlopen", return_value=response(data)):
                setup.download(spec, target, lambda *a, **k: None)
            self.assertEqual(target.read_bytes(), data)

    def test_bad_checksum_does_not_install_or_leave_partial(self):
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary) / "tool.zip"
            with patch.object(setup.urllib.request, "urlopen", return_value=response(b"bad")):
                with self.assertRaisesRegex(RuntimeError, "could not be verified"):
                    setup.download(dict(url="https://example.test/tool.zip", sha256="0" * 64), target)
            self.assertFalse(target.exists())
            self.assertEqual(list(target.parent.iterdir()), [])

    def test_two_downloads_use_separate_partial_files(self):
        data = b"complete dependency"
        spec = dict(url="https://example.test/tool.zip", sha256=hashlib.sha256(data).hexdigest())
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary) / "tool.zip"

            def finish_other_download(*args, **kwargs):
                with patch.object(setup.urllib.request, "urlopen", return_value=response(data)):
                    setup.download(spec, target, lambda *a, **k: None)

            with patch.object(setup.urllib.request, "urlopen", return_value=response(data)):
                setup.download(spec, target, finish_other_download)
            self.assertEqual(target.read_bytes(), data)
            self.assertEqual(list(target.parent.iterdir()), [target])

    def test_download_with_invalid_length_still_reports_progress(self):
        data = b"complete dependency"
        spec = dict(url="https://example.test/tool.zip", sha256=hashlib.sha256(data).hexdigest())
        stream = response(data)
        stream.headers["Content-Length"] = "unknown"
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary) / "tool.zip"
            events = []
            with patch.object(setup.urllib.request, "urlopen", return_value=stream):
                setup.download(spec, target, lambda event, **fields: events.append((event, fields)))
            self.assertEqual(target.read_bytes(), data)
            self.assertEqual(events, [("download", dict(received=len(data), total=0))])

    def test_archives_cannot_escape_tools_directory(self):
        for name in ("../outside", "/outside", "C:/outside", "..\\outside"):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                with zipfile.ZipFile(root / "bad.zip", "w") as archive:
                    archive.writestr(name, b"bad")
                with self.assertRaisesRegex(RuntimeError, "unsafe|escapes"):
                    setup.extract_zip(root / "bad.zip", root / "tools")
                self.assertFalse((root / "outside").exists())

    def test_conflicting_zip_paths_fail_before_extracting_members(self):
        for paths in (["tools/file", "tools/file"], ["Tools/log.txt", "tools/LOG.txt"],
                      ["tool", "tool/details.txt"], ["tool/details.txt", "tool"],
                      ["Tools/first.txt", "tools/second.txt"]):
            with self.subTest(paths=paths), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                archive = root / "tools.zip"
                target = root / "installation"
                with warnings.catch_warnings(), zipfile.ZipFile(archive, "w") as zipped:
                    warnings.simplefilter("ignore", UserWarning)
                    zipped.writestr("initial.txt", "safe file, before the conflicting paths")
                    for name in paths:
                        zipped.writestr(name, "fixture")
                with self.assertRaisesRegex(RuntimeError, "conflicting paths"):
                    setup.extract_zip(archive, target)
                self.assertEqual(list(target.iterdir()), [])

    def test_zip_backslash_directories_and_explicit_parent_entries_are_accepted(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "tools.zip"
            directory = zipfile.ZipInfo("Tools/")
            directory.filename = "Tools\\"
            with zipfile.ZipFile(archive, "w") as zipped:
                zipped.writestr("Tools/qilin.txt", "tool")
                zipped.writestr(directory, "")
                zipped.writestr("Tools/", "")
            setup.extract_zip(archive, root / "installation")
            self.assertEqual((root / "installation/Tools/qilin.txt").read_text(), "tool")

    def test_license_prompt_without_newline_requires_explicit_consent(self):
        with tempfile.TemporaryDirectory() as temporary:
            flag = Path(temporary) / "accepted"
            script = ("import sys;from pathlib import Path;"
                      "sys.stdout.write('SDK licence terms\\nAccept? (y/N): ');sys.stdout.flush();"
                      "answer=sys.stdin.readline().strip();"
                      "Path(sys.argv[1]).write_text(answer)")
            seen = []
            setup.stream_command([sys.executable, "-c", script, flag], os.environ.copy(),
                                 consent=lambda text: seen.append(text) or True, report=lambda *a, **k: None)
            self.assertIn("SDK licence terms", seen[0])
            self.assertEqual(flag.read_text(), "y")
            flag.unlink()
            with self.assertRaisesRegex(RuntimeError, "declined"):
                setup.stream_command([sys.executable, "-c", script, flag], os.environ.copy(),
                                     consent=lambda text: False, report=lambda *a, **k: None)
            self.assertFalse(flag.exists())

    def test_noninteractive_tools_receive_eof(self):
        script = (
            "import os,sys,threading;"
            "timer=threading.Timer(2,lambda:os._exit(7));timer.daemon=True;timer.start();"
            "assert sys.stdin.read()=='';"
            "print('input closed');timer.cancel()"
        )
        events = []
        setup.stream_command([sys.executable, "-c", script], os.environ.copy(),
                             report=lambda event, **fields: events.append((event, fields["message"])))
        self.assertEqual(events, [("log", "input closed")])

    def test_noninteractive_output_keeps_lines_and_final_partial_line(self):
        script = "import sys; sys.stdout.write(('compiler output\\n' * 30000) + '\\nfinal compiler diagnostic')"
        events = []
        setup.stream_command([sys.executable, "-c", script], os.environ.copy(),
                             report=lambda event, **fields: events.append((event, fields["message"])))
        self.assertEqual(len(events), 30001)
        self.assertEqual(events[0], ("log", "compiler output"))
        self.assertEqual(events[-1], ("log", "final compiler diagnostic"))

    def test_licence_prompt_keeps_only_the_bounded_transcript(self):
        script = (
            "import sys;sys.stdout.write('old information\\n' + 'x'*110000 + '\\nSDK final terms\\nAccept? (Y/n)');"
            "sys.stdout.flush();assert sys.stdin.readline().strip()=='y'"
        )
        transcripts = []
        setup.stream_command([sys.executable, "-c", script], os.environ.copy(),
                             consent=lambda text: transcripts.append(text) or True, report=lambda *a, **k: None)
        self.assertEqual(len(transcripts), 1)
        self.assertLessEqual(len(transcripts[0]), 100000)
        self.assertNotIn("old information", transcripts[0])
        self.assertTrue(transcripts[0].endswith("SDK final terms\nAccept? (Y/n)"))

    def test_long_sdk_archive_paths_need_no_system_setting_change(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            name = "/".join(["long-library-name-" + "x" * 30] * 5) + "/sdk.jar"
            with zipfile.ZipFile(root / "sdk.zip", "w") as archive:
                archive.writestr(name, b"SDK library")
            try:
                setup.extract_zip(root / "sdk.zip", root / "tools")
                self.assertEqual((setup.file_path(root / "tools") / name).read_bytes(), b"SDK library")
            finally:
                # TemporaryDirectory needs the same extended path for cleanup.
                import shutil
                shutil.rmtree(setup.file_path(root / "tools"), ignore_errors=True)

    def test_incomplete_external_sdk_does_not_get_modified(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            with patch.dict(os.environ, {"ANDROID_HOME": str(root / "existing")}), patch.object(setup, "java17", return_value=False):
                _, sdk = setup.choose_paths(root / "managed")
                self.assertEqual(sdk, root / "managed/sdk")

    def test_complete_sdk_root_is_reused_when_android_home_is_partial(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            complete = root / "complete"
            with patch.dict(os.environ, {"ANDROID_HOME": str(root / "partial"), "ANDROID_SDK_ROOT": str(complete)}), \
                 patch.object(setup, "java17", return_value=False), \
                 patch.object(setup, "sdk_missing", side_effect=lambda sdk: [] if sdk == complete else ["SDK"]):
                _, sdk = setup.choose_paths(root / "managed")
                self.assertEqual(sdk, complete)

    def test_java_runtime_without_javac_is_not_a_jdk(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            binary = root / "bin"
            binary.mkdir()
            suffix = ".exe" if os.name == "nt" else ""
            (binary / ("java" + suffix)).write_bytes(b"java")
            result = subprocess.CompletedProcess([], 0, "", 'openjdk version "17.0.1"')
            with patch.object(setup.subprocess, "run", return_value=result) as probe:
                self.assertFalse(setup.java17(root))
                probe.assert_not_called()
                javac = binary / ("javac" + suffix)
                javac.touch()
                self.assertFalse(setup.java17(root))
                probe.assert_not_called()
                javac.write_bytes(b"javac")
                self.assertTrue(setup.java17(root))

    def test_ndk_compiler_must_be_a_file(self):
        host_tag = setup.NDK_HOST_TAGS.get(sys.platform)
        if not host_tag:
            self.skipTest("no official Android NDK host tag for this system")
        with tempfile.TemporaryDirectory() as temporary:
            sdk = Path(temporary)
            ndk = sdk / "ndk" / setup.NDK
            cmake = ndk / "build/cmake"
            cmake.mkdir(parents=True)
            (cmake / "android.toolchain.cmake").write_text("fixture")
            (ndk / "source.properties").write_text("Pkg.Revision = " + setup.NDK)
            prebuilt = ndk / "toolchains/llvm/prebuilt"
            binary = "clang++.exe" if os.name == "nt" else "clang++"
            foreign = prebuilt / "foreign-host/bin" / binary
            foreign.parent.mkdir(parents=True)
            foreign.write_bytes(b"wrong host compiler")
            self.assertIn("Android NDK " + setup.NDK, setup.sdk_missing(sdk))
            compiler = prebuilt / host_tag / "bin" / binary
            compiler.mkdir(parents=True)
            self.assertIn("Android NDK " + setup.NDK, setup.sdk_missing(sdk))
            compiler.rmdir()
            compiler.write_bytes(b"compiler")
            self.assertNotIn("Android NDK " + setup.NDK, setup.sdk_missing(sdk))
            (ndk / "source.properties").write_text("Pkg.Revision = " + setup.NDK + "-preview")
            self.assertIn("Android NDK " + setup.NDK, setup.sdk_missing(sdk))

    def test_sdk_needs_ninja_and_nonempty_component_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            sdk = Path(temporary)
            suffix = ".exe" if os.name == "nt" else ""
            cmake = sdk / "cmake" / setup.CMAKE / "bin"
            cmake.mkdir(parents=True)
            (cmake / ("cmake" + suffix)).write_bytes(b"fixture")
            platform = sdk / "platforms/android-35"
            platform.mkdir(parents=True)
            jar = platform / "android.jar"
            jar.touch()
            ninja = cmake / ("ninja" + suffix)
            self.assertIn("Ninja", " ".join(setup.sdk_missing(sdk)))
            self.assertIn("Android SDK Platform 35", setup.sdk_missing(sdk))
            ninja.write_bytes(b"fixture")
            jar.write_bytes(b"fixture")
            self.assertNotIn("Ninja", " ".join(setup.sdk_missing(sdk)))
            self.assertNotIn("Android SDK Platform 35", setup.sdk_missing(sdk))

    def test_empty_kit_payloads_do_not_report_ready(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            kit, tools = root / "kit", root / "tools"
            (kit / "lib").mkdir(parents=True)
            tools.mkdir()
            for folder in (kit, tools):
                (folder / "VERSION").write_text("1.2.3\n")
            suffix = ".exe" if os.name == "nt" else ""
            executables = [tools / (name + suffix) for name in ("qilin", "qilin-disc", "qilin-dsp")]
            runtime = kit / "lib/libmkdd_android_kit.a"
            for path in [runtime, *executables]:
                path.touch()
            with patch.object(setup, "KIT", kit), patch.object(setup, "choose_paths", return_value=(root, root)), \
                 patch.object(setup, "java17", return_value=True), patch.object(setup, "sdk_missing", return_value=[]):
                status = setup.check(root, tools)
                self.assertFalse(status["ready"])
                self.assertIn("matching desktop tools", "\n".join(status["missing"]))
                self.assertIn("Android runtime", "\n".join(status["missing"]))
                for path in [runtime, *executables]:
                    path.write_bytes(b"fixture")
                self.assertTrue(setup.check(root, tools)["ready"])

    def test_failed_extracted_tool_validation_allows_retry(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "tools.zip"
            target = root / "sdk/cmdline-tools/latest"
            jar = Path("lib/sdkmanager-classpath.jar")

            def validate(folder):
                self.assertFalse(target.exists())
                return setup.nonempty_file(folder / jar)

            with patch.object(setup, "download", return_value=archive):
                with zipfile.ZipFile(archive, "w") as zipped:
                    zipped.writestr("cmdline-tools/" + jar.as_posix(), b"")
                with self.assertRaisesRegex(RuntimeError, "did not pass their installation check"):
                    setup.install_archive({}, "fixture.zip", target, root, "cmdline-tools", validate=validate)
                self.assertFalse(target.exists())
                self.assertEqual(list(target.parent.iterdir()), [])
                with zipfile.ZipFile(archive, "w") as zipped:
                    zipped.writestr("cmdline-tools/" + jar.as_posix(), b"fixtures")
                setup.install_archive({}, "fixture.zip", target, root, "cmdline-tools", validate=validate)
            self.assertEqual((target / jar).read_bytes(), b"fixtures")

    def test_invalid_tool_archive_does_not_publish_a_dependency(self):
        for entries, expected, error in (
            (["unpacked.txt"], None, "one top-level directory"),
            (["first/tool", "second/tool"], None, "one top-level directory"),
            (["unexpected/tool"], "cmdline-tools", "missing its cmdline-tools directory"),
        ):
            with self.subTest(entries=entries), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                target = root / "sdk/cmdline-tools/latest"
                archive = root / "tools.zip"
                with zipfile.ZipFile(archive, "w") as zipped:
                    for name in entries:
                        zipped.writestr(name, "fixture")
                with patch.object(setup, "download", return_value=archive):
                    with self.assertRaisesRegex(RuntimeError, error):
                        setup.install_archive({}, "fixture.zip", target, root, expected)
                self.assertFalse(target.exists())
                self.assertEqual(list(target.parent.iterdir()), [])

    def test_incomplete_managed_tools_are_repaired_without_losing_old_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "tools.zip"
            target = root / "sdk/cmdline-tools/latest"
            target.mkdir(parents=True)
            (target / "existing.txt").write_bytes(b"keep")
            jar = Path("lib/sdkmanager-classpath.jar")

            def validate(folder):
                return setup.nonempty_file(folder / jar)

            with patch.object(setup, "download", return_value=archive), contextlib.redirect_stdout(io.StringIO()):
                with zipfile.ZipFile(archive, "w") as zipped:
                    zipped.writestr("cmdline-tools/" + jar.as_posix(), b"")
                with self.assertRaisesRegex(RuntimeError, "did not pass their installation check"):
                    setup.install_archive({}, "fixture.zip", target, root, "cmdline-tools", validate=validate)
                self.assertEqual((target / "existing.txt").read_bytes(), b"keep")
                self.assertEqual(list(target.parent.iterdir()), [target])

                with zipfile.ZipFile(archive, "w") as zipped:
                    zipped.writestr("cmdline-tools/" + jar.as_posix(), b"valid replacement")

                rename = Path.rename

                def fail_publish(source, destination):
                    if source.name == "cmdline-tools":
                        raise PermissionError("fixture publication failure")
                    return rename(source, destination)

                with patch.object(Path, "rename", fail_publish):
                    with self.assertRaisesRegex(PermissionError, "fixture publication failure"):
                        setup.install_archive({}, "fixture.zip", target, root, "cmdline-tools", validate=validate)
                self.assertEqual((target / "existing.txt").read_bytes(), b"keep")
                self.assertEqual(list(target.parent.iterdir()), [target])
                self.assertFalse(list(root.glob(".latest-previous-*")))

                setup.install_archive({}, "fixture.zip", target, root, "cmdline-tools", validate=validate)
                setup.install_archive({}, "fixture.zip", target, root, "cmdline-tools", validate=validate)
            backups = list(root.glob(".latest-previous-*"))
            self.assertEqual(len(backups), 1)
            self.assertEqual((backups[0] / "latest/existing.txt").read_bytes(), b"keep")
            self.assertEqual((target / jar).read_bytes(), b"valid replacement")

    def test_tool_repair_refuses_a_target_outside_the_managed_directory(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            target = root / "external"
            target.mkdir()
            (target / "existing.txt").write_bytes(b"keep")
            with patch.object(setup, "download") as download:
                with self.assertRaisesRegex(RuntimeError, "outside Android setup"):
                    setup.install_archive({}, "fixture.zip", target, root / "managed", "cmdline-tools")
                download.assert_not_called()
            self.assertEqual((target / "existing.txt").read_bytes(), b"keep")

    def test_blank_version_files_do_not_match(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            kit, tools = root / "kit", root / "tools"
            kit.mkdir()
            tools.mkdir()
            (kit / "VERSION").write_text("  \n", encoding="utf-8")
            (tools / "VERSION").write_text("  \n", encoding="utf-8")
            with patch.object(setup, "KIT", kit):
                self.assertIn("desktop tools matching this kit's version", setup.check(root, tools)["missing"])

    def test_usb_install_can_use_an_external_platform_tools_only_sdk(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            external = root / "external SDK"
            adb = self.fixture_adb(external)
            listed = subprocess.CompletedProcess([], 0, "List of devices attached\nphone\tdevice\n", "")
            serial = subprocess.CompletedProcess([], 0, "phone\n", "")
            with patch.dict(os.environ, {"ANDROID_HOME": str(external), "ANDROID_SDK_ROOT": ""}), \
                 patch.object(setup, "java17", return_value=False), patch.object(setup.subprocess, "run", side_effect=[listed, serial]) as run, \
                 patch.object(setup, "stream_command") as install, contextlib.redirect_stdout(io.StringIO()):
                status = setup.check(root / "managed", root / "tools")
                self.assertFalse(status["ready"])
                self.assertTrue(status["can_install"])
                self.assertEqual(Path(status["sdk"]), root / "managed/sdk")
                setup.install_apk(root / "managed", root / "personal.apk")
                self.assertEqual(run.call_args.args[0][0], str(adb))
                self.assertEqual(install.call_args.args[0][:4], [adb, "-s", "phone", "install"])
            self.assertFalse((root / "managed").exists())

    def test_usb_install_fails_clearly_without_adb(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            adb = self.fixture_adb(root / "sdk")
            adb.write_bytes(b"")
            with patch.dict(os.environ, {"ANDROID_HOME": "", "ANDROID_SDK_ROOT": ""}), \
                 patch.object(setup.subprocess, "run") as run:
                with self.assertRaisesRegex(RuntimeError, "platform tools were not found"):
                    setup.install_apk(root, root / "personal.apk")
                run.assert_not_called()

    def test_missing_device_list_does_not_select_startup_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            self.fixture_adb(Path(temporary) / "sdk")
            result = subprocess.CompletedProcess([], 0, "*\nstartup-message\tdevice\n", "")
            with patch.object(setup.subprocess, "run", return_value=result), patch.object(setup, "stream_command") as install:
                with self.assertRaisesRegex(RuntimeError, "device list"):
                    setup.install_apk(Path(temporary), Path(temporary) / "personal.apk")
                install.assert_not_called()

    def test_no_random_phone_is_selected(self):
        with tempfile.TemporaryDirectory() as temporary:
            self.fixture_adb(Path(temporary) / "sdk")
            result = subprocess.CompletedProcess([], 0, "List of devices attached\na\tdevice\nb\tdevice\n", "")
            ambiguous = subprocess.CompletedProcess([], 1, "", "adb: more than one device")
            with patch.object(setup.subprocess, "run", side_effect=[result, ambiguous]), patch.object(setup, "stream_command") as install:
                with self.assertRaisesRegex(RuntimeError, "one phone"):
                    setup.install_apk(Path(temporary), Path(temporary) / "personal.apk")
                install.assert_not_called()

    def test_phone_authorisation_is_reported(self):
        with tempfile.TemporaryDirectory() as temporary:
            self.fixture_adb(Path(temporary) / "sdk")
            result = subprocess.CompletedProcess([], 0, "List of devices attached\na\tunauthorized\n", "")
            with patch.object(setup.subprocess, "run", return_value=result):
                with self.assertRaisesRegex(RuntimeError, "authorisation|debugging prompt"):
                    setup.install_apk(Path(temporary), Path(temporary) / "personal.apk")

    def test_install_targets_the_single_authorised_phone(self):
        with tempfile.TemporaryDirectory() as temporary:
            self.fixture_adb(Path(temporary) / "sdk")
            result = subprocess.CompletedProcess(
                [], 0, "startup-message\tdevice\nList of devices attached\nemulator-5554\tdevice\nphone-serial\tdevice\n", ""
            )
            serial = subprocess.CompletedProcess([], 0, "phone-serial\n", "")
            with patch.object(setup.subprocess, "run", side_effect=[result, serial]) as adb, \
                    patch.object(setup, "stream_command") as install, contextlib.redirect_stdout(io.StringIO()):
                setup.install_apk(Path(temporary), Path(temporary) / "personal.apk")
                self.assertEqual(adb.call_args.args[0][-2:], ["-d", "get-serialno"])
                args = install.call_args.args[0]
                self.assertEqual(args[1:5], ["-s", "phone-serial", "install", "-r"])

    def test_usb_install_refuses_an_emulator_or_reconnected_phone(self):
        with tempfile.TemporaryDirectory() as temporary:
            self.fixture_adb(Path(temporary) / "sdk")
            for usb, error in (
                (subprocess.CompletedProcess([], 1, "", "adb: no USB device"), "one phone"),
                (subprocess.CompletedProcess([], 0, "different-phone\n", ""), "USB device changed"),
            ):
                with self.subTest(usb=usb):
                    result = subprocess.CompletedProcess([], 0, "List of devices attached\nemulator-5554\tdevice\n", "")
                    with patch.object(setup.subprocess, "run", side_effect=[result, usb]), patch.object(setup, "stream_command") as install:
                        with self.assertRaisesRegex(RuntimeError, error):
                            setup.install_apk(Path(temporary), Path(temporary) / "personal.apk")
                        install.assert_not_called()


class BuildTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name).resolve()
        self.kit, self.tools = self.root / "kit", self.root / "tools"
        self.kit.mkdir(); self.tools.mkdir()
        self.disc = self.root / "my disc & unicode-\u00e9.iso"; self.disc.write_bytes(b"synthetic disc")
        self.work = self.root / "personal project & build"
        for folder in ("app/src", "gradle/wrapper", "lib", "include", "plans/GM4E01"):
            (self.kit / folder).mkdir(parents=True)
        for name in ("VERSION", "plan.tsv", "build.gradle", "settings.gradle", "gradle.properties",
                     "gradle/wrapper/gradle-wrapper.jar", "lib/libmkdd_android_kit.a", "include/example.hpp", "plans/GM4E01/plan.tsv"):
            (self.kit / name).write_text("fixture")
        for name in ("VERSION", "qilin", "qilin-disc", "qilin-dsp"):
            (self.tools / (name + (".exe" if os.name == "nt" and name != "VERSION" else ""))).write_text("fixture")
        java = self.root / "Java 17/bin"; java.mkdir(parents=True)
        suffix = ".exe" if os.name == "nt" else ""
        for name in ("java", "javac"):
            (java / (name + suffix)).write_text("not executed")
        self.sdk = self.root / "sdk"
        self.sdk.mkdir()
        self.calls = []
        self.gradle_env = None
        self.apk_contents = b"synthetic APK"

    def tearDown(self):
        self.assertEqual(self.root.resolve().parent, Path(tempfile.gettempdir()).resolve())
        shutil.rmtree(build.file_path(self.root))
        self.temporary.cleanup()

    def fake_run(self, args, **kwargs):
        self.calls.append([str(a) for a in args])
        exe = Path(args[0]).stem
        if exe == "qilin-disc":
            Path(args[-1]).write_bytes(b"synthetic DOL")
        elif exe == "qilin":
            out = Path(args[args.index("-o") + 1]); (out / "functions.hpp").write_text("fixture"); (out / "lifted.cpp").write_text("fixture")
        elif exe == "qilin-dsp":
            Path(args[-1]).write_text("fixture")
        else:
            self.assertEqual(exe, "java")
            self.gradle_env = kwargs["env"]
            self.assertIn("org.gradle.wrapper.GradleWrapperMain", args)
            self.assertIn("assembleRelease", args)
            if self.apk_contents is not None:
                apk = self.work / "app/build/outputs/apk/release/app-release.apk"
                apk.parent.mkdir(parents=True, exist_ok=True)
                apk.write_bytes(self.apk_contents)

    def invoke(self, resume=False, identified='{"ok":true}', environment=None, ndk=None):
        args = ["build-apk.py", str(self.disc), "--tools", str(self.tools), "--work", str(self.work)] + (["--resume"] if resume else [])
        if ndk is not None:
            args.extend(["--ndk", str(ndk)])
        result = subprocess.CompletedProcess([], 0, identified, "")
        env = {"JAVA_HOME": str(self.root / "Java 17"), "ANDROID_HOME": str(self.sdk)}
        env.update(environment or {})
        with patch.object(build, "__file__", str(self.kit / "build-apk.py")), patch.object(sys, "argv", args), \
                patch.dict(os.environ, env), \
                patch.object(build.subprocess, "run", return_value=result), patch.object(build, "run", side_effect=self.fake_run), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            build.main()

    def test_retry_reuses_completed_recompilation_and_safe_arguments(self):
        self.invoke()
        self.assertEqual(len(self.calls), 4)
        self.assertEqual((self.work / "DoubleDash-Android.apk").read_bytes(), b"synthetic APK")
        self.calls.clear()
        self.invoke(resume=True)
        self.assertEqual(len(self.calls), 1)
        self.assertEqual(Path(self.calls[0][0]).stem, "java")
        self.assertEqual(Path(self.calls[0][self.calls[0].index("-classpath") + 1]).resolve(),
                         (self.work / "gradle/wrapper/gradle-wrapper.jar").resolve())

    def test_compressed_images_are_taken(self):
        # The kit's qilin-disc and the game read GCZ, RVZ, WIA, archives and parts by their contents, as the desktop does.
        for suffix in (".gcz", ".rvz", ".wia", ".RVZ", ".tgc", ".zip", ".7z", ".001", ".part1", ".z01"):
            self.disc = self.root / ("compressed" + suffix); self.disc.write_bytes(b"synthetic disc")
            self.invoke()
            self.assertEqual((self.work / "DoubleDash-Android.apk").read_bytes(), b"synthetic APK")
            shutil.rmtree(build.file_path(self.work)); self.calls.clear()

    def test_other_files_are_still_refused(self):
        for name in ("game.wbfs", "game.rar", "game"):
            self.disc = self.root / name; self.disc.write_bytes(b"synthetic")
            with self.assertRaises(SystemExit) as stop:
                self.invoke()
            self.assertEqual(stop.exception.code, 2)
        self.assertEqual(self.calls, [])

    def test_a_disc_check_without_an_answer_is_a_message(self):
        # A JSON value that isn't an object (or nothing) is said plainly, not a Python traceback.
        for output in ("[]", "null", ""):
            with self.assertRaises(SystemExit) as stop:
                self.invoke(identified=output)
            self.assertEqual(stop.exception.code, 2)
        self.assertEqual(self.calls, [])

    def test_manual_build_normalizes_the_two_sdk_variables(self):
        self.invoke(environment={"ANDROID_HOME": str(self.root / "missing-sdk"), "ANDROID_SDK_ROOT": str(self.sdk)})
        self.assertEqual(self.gradle_env["ANDROID_HOME"], str(self.sdk.resolve()))
        self.assertEqual(self.gradle_env["ANDROID_SDK_ROOT"], str(self.sdk.resolve()))

    def fixture_ndk(self, ndk, revision=setup.NDK):
        host = setup.NDK_HOST_TAGS.get(sys.platform)
        if host is None:
            self.skipTest("no official Android NDK host tag for this system")
        suffix = ".exe" if os.name == "nt" else ""
        for name in ("build/cmake/android.toolchain.cmake", f"toolchains/llvm/prebuilt/{host}/bin/clang++{suffix}"):
            path = ndk / name
            path.parent.mkdir(parents=True)
            path.write_bytes(b"fixture")
        (ndk / "source.properties").write_text(f"Pkg.Revision={revision}\n")

    def test_manual_build_prefers_complete_sdk_over_existing_partial_root(self):
        partial = self.root / "partial sdk"
        partial.mkdir()
        suffix = ".exe" if os.name == "nt" else ""
        for name in ("platforms/android-35/android.jar", f"build-tools/35.0.0/aapt2{suffix}",
                     f"cmake/{setup.CMAKE}/bin/cmake{suffix}", f"cmake/{setup.CMAKE}/bin/ninja{suffix}"):
            path = self.sdk / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"fixture")
        ndk = self.root / "standalone NDK"
        self.fixture_ndk(ndk)
        self.invoke(environment={"ANDROID_HOME": str(partial), "ANDROID_SDK_ROOT": str(self.sdk)}, ndk=ndk)
        self.assertEqual(self.gradle_env["ANDROID_HOME"], str(self.sdk.resolve()))
        self.assertEqual(self.gradle_env["ANDROID_SDK_ROOT"], str(self.sdk.resolve()))
        self.assertIn("-PqilinNdk=" + str(ndk.resolve()), self.calls[-1])

    def test_manual_build_rejects_wrong_standalone_ndk_before_creating_project(self):
        ndk = self.root / "older NDK"
        self.fixture_ndk(ndk, "28.0.13004108")
        with self.assertRaises(SystemExit) as error:
            self.invoke(ndk=ndk)
        self.assertEqual(error.exception.code, 2)
        self.assertEqual(self.calls, [])
        self.assertFalse(self.work.exists())

    def test_manual_build_rejects_runtime_only_java(self):
        name = "javac.exe" if os.name == "nt" else "javac"
        (self.root / "Java 17/bin" / name).unlink()
        with self.assertRaisesRegex(RuntimeError, "JDK was not found"):
            self.invoke()
        self.assertFalse(self.work.exists())
        self.assertEqual(self.calls, [])

    def test_blank_versions_cannot_start_the_manual_build(self):
        for folder in (self.kit, self.tools):
            (folder / "VERSION").write_text("  \n")
        with self.assertRaises(SystemExit):
            self.invoke()
        self.assertFalse(self.work.exists())
        self.assertEqual(self.calls, [])

    def test_release_code_is_passed_to_gradle(self):
        for folder in (self.kit, self.tools):
            (folder / "VERSION").write_text("1.12.34\n")
        self.invoke()
        self.assertIn("-PqilinVersionCode=1012034", self.calls[-1])
        self.assertEqual(build.android_version_code("1.12.34-5-gabc123"), 1012034)
        self.assertEqual(build.android_version_code("development"), 1)
        with self.assertRaisesRegex(ValueError, "does not fit"):
            build.android_version_code("1.1000.0")

    def test_empty_gradle_apk_does_not_replace_a_previous_build(self):
        self.invoke()
        self.apk_contents = b""
        with self.assertRaisesRegex(RuntimeError, "nonempty APK"):
            self.invoke(resume=True)
        self.assertEqual((self.work / "DoubleDash-Android.apk").read_bytes(), b"synthetic APK")

    def test_successful_gradle_without_new_output_cannot_republish_stale_apk(self):
        self.invoke()
        intermediate = self.work / "app/build/outputs/apk/release/app-release.apk"
        self.assertTrue(intermediate.is_file())
        self.apk_contents = None
        with self.assertRaisesRegex(RuntimeError, "did not produce a nonempty APK"):
            self.invoke(resume=True)
        self.assertFalse(intermediate.exists())
        self.assertEqual((self.work / "DoubleDash-Android.apk").read_bytes(), b"synthetic APK")

    def test_redirected_gradle_output_is_rejected_before_replacing_it(self):
        self.invoke()
        intermediate = self.work / "app/build/outputs/apk/release/app-release.apk"
        outside = self.root / "other build"
        outside.mkdir()
        (outside / intermediate.name).write_bytes(b"another APK")
        resolve = Path.resolve

        def redirected(path, *args, **kwargs):
            return outside if path == intermediate.parent else resolve(path, *args, **kwargs)

        with patch.object(Path, "resolve", redirected):
            with self.assertRaisesRegex(RuntimeError, "APK output directory points outside"):
                self.invoke(resume=True)
        self.assertEqual((outside / intermediate.name).read_bytes(), b"another APK")
        self.assertEqual(intermediate.read_bytes(), b"synthetic APK")

    def test_resume_fingerprints_stream_inputs(self):
        self.invoke()
        generated = self.work / "generated"
        expected = build.fingerprint(self.kit, self.disc, self.tools)
        expected_generated = build.generated_hash(generated)
        with patch.object(Path, "read_bytes", side_effect=AssertionError("must stream fingerprints")):
            self.assertEqual(build.fingerprint(self.kit, self.disc, self.tools), expected)
            self.assertEqual(build.generated_hash(generated), expected_generated)

    def test_failed_apk_copy_preserves_previous_output_and_unrelated_file(self):
        self.invoke()
        retained = self.work / "DoubleDash-Android.apk.new"
        retained.write_bytes(b"keep separate file")
        copy = shutil.copy2

        def partial_copy(source, destination, **args):
            if Path(source).name == "app-release.apk":
                Path(destination).write_bytes(b"incomplete")
                raise OSError("fixture: incomplete copy")
            return copy(source, destination, **args)

        with patch.object(build.shutil, "copy2", side_effect=partial_copy):
            with self.assertRaisesRegex(OSError, "incomplete copy"):
                self.invoke(resume=True)
        self.assertEqual((self.work / "DoubleDash-Android.apk").read_bytes(), b"synthetic APK")
        self.assertEqual(retained.read_bytes(), b"keep separate file")
        self.assertEqual(list(self.work.glob(".qilin-apk-*")), [])

    def test_empty_folder_from_the_folder_picker_is_accepted(self):
        self.work.mkdir(); self.invoke(resume=True)
        self.assertTrue((self.work / ".qilin-android-build.json").is_file())

    def test_partial_generation_is_repaired(self):
        self.invoke(); (self.work / "generated/functions.hpp").unlink(); self.calls.clear()
        self.invoke(resume=True)
        self.assertEqual(len(self.calls), 4)

    def test_deeply_extracted_kit_can_be_fingerprinted_and_copied(self):
        header = self.kit / "include" / ("long-folder-" * 12) / ("nested-" * 20) / "example.hpp"
        build.file_path(header.parent).mkdir(parents=True)
        build.file_path(header).write_text("synthetic deep header")
        self.invoke()
        self.assertTrue(build.file_path(self.work / header.relative_to(self.kit)).is_file())

    def test_unrelated_folder_is_never_overwritten(self):
        self.work.mkdir(); sentinel = self.work / "important.txt"; sentinel.write_text("keep")
        with self.assertRaises(SystemExit): self.invoke(resume=True)
        self.assertEqual(sentinel.read_text(), "keep")
        self.assertEqual(self.calls, [])

    def test_another_kit_cannot_reuse_a_build(self):
        self.invoke(); (self.kit / "include/example.hpp").write_text("a new runtime"); self.calls.clear()
        with self.assertRaises(SystemExit): self.invoke(resume=True)
        self.assertEqual(self.calls, [])

    def test_replaced_desktop_tool_cannot_reuse_generated_code(self):
        shutil.copy2(ANDROID / "build-apk.py", self.kit / "build-apk.py")
        self.invoke()
        self.calls.clear()
        with patch.object(setup, "KIT", self.kit):
            first = setup.managed_work(self.root, self.disc, self.tools)
            tool = self.tools / ("qilin-dsp.exe" if os.name == "nt" else "qilin-dsp")
            original = tool.stat()
            tool.write_bytes(b"updated")
            os.utime(tool, ns=(original.st_atime_ns, original.st_mtime_ns))
            self.assertNotEqual(first, setup.managed_work(self.root, self.disc, self.tools))
        with self.assertRaises(SystemExit):
            self.invoke(resume=True)
        self.assertEqual(self.calls, [])
        self.assertEqual((self.work / "DoubleDash-Android.apk").read_bytes(), b"synthetic APK")

    def test_generated_cleanup_never_removes_an_outside_folder(self):
        outside = self.root / "outside"; outside.mkdir(); sentinel = outside / "keep"; sentinel.write_text("keep")
        with self.assertRaises(RuntimeError): build.remove_generated(outside, self.work)
        self.assertTrue(sentinel.is_file())

    def test_automatic_projects_separate_changed_games_and_kits(self):
        with patch.object(setup, "KIT", self.kit):
            # Use the real script with a synthetic kit's inputs.
            import shutil
            shutil.copy2(ANDROID / "build-apk.py", self.kit / "build-apk.py")
            first = setup.managed_work(self.root, self.disc, self.tools)
            self.assertEqual(first, setup.managed_work(self.root, self.disc, self.tools))
            self.disc.write_bytes(b"different game image")
            self.assertNotEqual(first, setup.managed_work(self.root, self.disc, self.tools))
            changed = setup.managed_work(self.root, self.disc, self.tools)
            (self.kit / "include/example.hpp").write_text("changed runtime")
            self.assertNotEqual(changed, setup.managed_work(self.root, self.disc, self.tools))

    def create_app(self, install_error=None, wrong_disc=False, already_ready=False):
        import shutil
        shutil.copy2(ANDROID / "build-apk.py", self.kit / "build-apk.py")
        before = dict(ready=False, java=str(self.root / "Java 17"), sdk=str(self.root / "sdk"), missing=["Java 17"])
        after = dict(before, ready=True, missing=[])
        identified = subprocess.CompletedProcess([], 0, json.dumps(dict(ok=not wrong_disc, message="Wrong game")), "")
        def make_app(args, env):
            work = Path(args[args.index("--work") + 1]); work.mkdir(parents=True)
            (work / "DoubleDash-Android.apk").write_bytes(b"synthetic app")
        argv = ["android_setup.py", "create", "--root", str(self.root), "--disc", str(self.disc), "--tools", str(self.tools)]
        with patch.object(setup, "KIT", self.kit), patch.object(sys, "argv", argv), \
             patch.object(setup.subprocess, "run", return_value=identified), \
             patch.object(setup, "check", side_effect=[after] if already_ready else [before, after]), \
             patch.object(setup, "install", side_effect=install_error) as install, \
             patch.object(setup, "build_environment", return_value={}), \
             patch.object(setup, "stream_command", side_effect=make_app) as stream, \
             contextlib.redirect_stdout(io.StringIO()) as output:
            if install_error or wrong_disc:
                with self.assertRaises(RuntimeError): setup.main()
                stream.assert_not_called()
                if wrong_disc: install.assert_not_called()
            else:
                setup.main()
                if already_ready: install.assert_not_called()
                else: install.assert_called_once()
                events = [json.loads(line) for line in output.getvalue().splitlines()]
                self.assertTrue(any(event["type"] == "check" and event["ready"] for event in events))
                self.assertEqual(events[-1]["type"], "built")
                self.assertEqual(Path(events[-1]["apk"]).name, "DoubleDash-Android.apk")

    def test_create_sets_up_missing_tools_and_continues_without_another_click(self):
        self.create_app()

    def test_existing_tools_are_reused_and_reported_ready_for_usb_install(self):
        self.create_app(already_ready=True)

    def test_declining_setup_never_continues_into_a_build(self):
        self.create_app(install_error=RuntimeError("SDK licence declined"))

    def test_an_unpacked_archive_goes_again_and_one_that_was_there_stays(self):
        cache = self.root / "cach\u00e9"; cache.mkdir()
        there, new = cache / "old-0123456789abcdef.image", cache / "a disc-fedcba9876543210.image"
        there.write_bytes(b"")
        def listed(*a, **k):
            lines = "".join(f"{f} (1392 MB)\n" for f in sorted(cache.iterdir())) or f"nothing is unpacked in {cache}\n"
            return subprocess.CompletedProcess([], 0, lines, "")
        for fault in (None, RuntimeError("no room")):
            with patch.object(build.subprocess, "run", side_effect=listed), contextlib.suppress(RuntimeError):
                with build.without_leftovers(self.tools):
                    new.write_bytes(b"")
                    if fault: raise fault
            self.assertEqual(list(cache.iterdir()), [there])

    def test_the_disc_check_waits_for_an_archive_to_be_unpacked(self):
        # (A .bz2 or .zst is unpacked whole before it can say which disc it is: more than a minute on a slow PC.)
        with patch.object(setup.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, '{"ok": true}', "")) as run:
            setup.validate_disc(self.disc, self.tools)
        self.assertGreaterEqual(run.call_args.kwargs["timeout"], 1800)

    def test_wrong_game_does_not_download_tools(self):
        self.create_app(wrong_disc=True)


class WindowsPackagingTests(unittest.TestCase):
    files = ("VERSION", "android_setup.py", "build-apk.py", "dependencies.json",
             "build.gradle", "settings.gradle", "gradle.properties", "app/build.gradle",
             "app/src/main/AndroidManifest.xml", "app/src/main/cpp/CMakeLists.txt",
             "gradle/wrapper/gradle-wrapper.jar", "gradle/wrapper/gradle-wrapper.properties",
             "lib/libmkdd_android_kit.a", "include/qilin/rt/lifted.hpp", "include/dsp_core.hpp",
             "plan.tsv", "plans/GM4E01/plan.tsv")

    @staticmethod
    def executable(machine, flags=0x0002):
        magic = 0x010B if machine == 0x014C else 0x020B
        dos = b"MZ" + bytes(58) + (64).to_bytes(4, "little")
        coff = machine.to_bytes(2, "little") + bytes(14) + b"\x02\0" + flags.to_bytes(2, "little")
        return dos + b"PE\0\0" + coff + magic.to_bytes(2, "little")

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.tools = self.root / "tools"
        self.tools.mkdir()
        (self.tools / "VERSION").write_text("1.2.3\n", encoding="utf-8")
        for name in ("qilin.exe", "qilin-disc.exe", "qilin-dsp.exe"):
            (self.tools / name).write_bytes(self.executable(0x8664))
        self.builder = self.root / "build UI.exe"
        self.builder.write_bytes(self.executable(0x014C))
        self.archive = self.root / "runtime.zip"
        self.output = self.root / "setup release.zip"

    def tearDown(self):
        self.assertEqual(self.root.resolve().parent, Path(tempfile.gettempdir()).resolve())
        shutil.rmtree(build.file_path(self.root))
        self.temporary.cleanup()

    def make_runtime(self, omitted="", version="1.2.3", extra=None):
        with zipfile.ZipFile(build.file_path(self.archive), "w") as runtime:
            for name in self.files:
                if name != omitted:
                    runtime.writestr("Runtime/" + name, version if name == "VERSION" else "fixture")
            if extra:
                runtime.writestr("Runtime/" + extra, "nested input")

    def package(self):
        args = ["package-android-windows.py", str(self.archive), "--tools", str(self.tools),
                "--builder", str(self.builder), "--output", str(self.output)]
        with patch.object(sys, "argv", args), contextlib.redirect_stdout(io.StringIO()):
            windows_package.main()

    def test_mismatched_versioned_desktop_kit_keeps_previous_archive(self):
        self.make_runtime()
        (self.tools / "VERSION").write_text("1.2.4\n")
        self.output.write_bytes(b"previous archive")
        with self.assertRaisesRegex(RuntimeError, "different versions"):
            self.package()
        self.assertEqual(self.output.read_bytes(), b"previous archive")

    def test_desktop_tools_require_one_valid_version_line(self):
        self.make_runtime()
        self.output.write_bytes(b"previous archive")
        marker = self.tools / "VERSION"
        marker.unlink()
        with self.assertRaisesRegex(RuntimeError, "Missing VERSION"):
            self.package()
        self.assertEqual(self.output.read_bytes(), b"previous archive")
        for value in (" \n", "1.2.3\n1.2.4\n", "not-a-version\n"):
            with self.subTest(value=value):
                marker.write_text(value, encoding="utf-8")
                with self.assertRaisesRegex(RuntimeError, "one valid VERSION line"):
                    self.package()
                self.assertEqual(self.output.read_bytes(), b"previous archive")

    def test_incomplete_runtime_kit_cannot_be_published(self):
        for name in ("lib/libmkdd_android_kit.a", "app/src/main/AndroidManifest.xml", "settings.gradle",
                     "gradle/wrapper/gradle-wrapper.properties", "plans/GM4E01/plan.tsv"):
            with self.subTest(name=name):
                self.make_runtime(omitted=name)
                with self.assertRaisesRegex(RuntimeError, "Android runtime kit is missing"):
                    self.package()
        self.make_runtime(version="  \n")
        with self.assertRaisesRegex(RuntimeError, "one valid VERSION line"):
            self.package()
        self.assertFalse(self.output.exists())

    def test_invalid_desktop_executables_keep_previous_archive(self):
        self.make_runtime()
        self.output.write_bytes(b"previous archive")
        tool = self.tools / "qilin.exe"
        for value in (b"", self.executable(0x014C), self.executable(0xAA64), self.executable(0x8664, flags=0x2002)):
            with self.subTest(value=value):
                tool.write_bytes(value)
                with self.assertRaisesRegex(RuntimeError, "Expected a 64-bit Windows executable"):
                    self.package()
                self.assertEqual(self.output.read_bytes(), b"previous archive")
        tool.write_bytes(self.executable(0x8664))
        self.builder.write_bytes(b"non-executable builder")
        with self.assertRaisesRegex(RuntimeError, "Expected a Windows x86 or x64 executable"):
            self.package()
        self.assertEqual(self.output.read_bytes(), b"previous archive")

    def test_windows_bundle_carries_rebuild_source_and_icon_only(self):
        self.make_runtime()
        own = self.root / "packager"
        source = own / "android-builder"
        source.mkdir(parents=True)
        icon = own / "launcher/launcher.ico"
        icon.parent.mkdir()
        icon.write_bytes(b"bundle icon")
        for name in ("AndroidBuilder.cs", "build.ps1", "local build.exe"):
            (source / name).write_bytes(b"fixture")
        with patch.object(windows_package, "__file__", str(own / "package-android-windows.py")):
            self.package()
        with zipfile.ZipFile(self.output) as package:
            root = "Double Dash Android setup/"
            self.assertEqual(package.read(root + "desktop-tools/VERSION").decode("utf-8").splitlines(), ["1.2.3"])
            self.assertEqual(package.read(root + "builder-source/launcher.ico"), b"bundle icon")
            self.assertIn(root + "builder-source/AndroidBuilder.cs", package.namelist())
            self.assertIn(root + "builder-source/build.ps1", package.namelist())
            self.assertNotIn(root + "builder-source/local build.exe", package.namelist())

    def test_package_preserves_deep_entries_and_outputs(self):
        suffix = "/".join(["long-segment-" + "x" * 38] * 5)
        self.archive = self.root.joinpath(*suffix.split("/"), "Android runtime.zip")
        build.file_path(self.archive.parent).mkdir(parents=True)
        self.make_runtime(extra=f"include/{suffix}/header.hpp")
        self.output = self.root.joinpath(*suffix.split("/"), "setup release.zip")
        self.package()
        with zipfile.ZipFile(build.file_path(self.output)) as package:
            self.assertEqual(package.read(f"Double Dash Android setup/include/{suffix}/header.hpp"), b"nested input")


if __name__ == "__main__":
    unittest.main()
