import importlib.util
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from subprocess import TimeoutExpired


spec = importlib.util.spec_from_file_location(
    "picture_check", Path(__file__).resolve().parents[1] / "check" / "picture_check.py"
)
picture = importlib.util.module_from_spec(spec)
try:
    spec.loader.exec_module(picture)
except ModuleNotFoundError as error:
    if error.name != "PIL":
        raise
    picture = None


@unittest.skipIf(picture is None, "Pillow is not installed")
class PictureCheckTest(unittest.TestCase):
    def test_unknown_scene_does_not_pass(self):
        with self.assertRaisesRegex(ValueError, "unknown picture scenes: tyop"):
            picture.select_scenes([{"name": "title"}], "title, tyop", False, None)
        with self.assertRaisesRegex(ValueError, "no picture scenes selected"):
            picture.select_scenes([{"name": "title", "slow": True}], None, False, None)

    def test_required_save_cannot_skip_an_entire_check(self):
        race = {"name": "race", "needs_save": True}
        title = {"name": "title"}
        with self.assertRaisesRegex(ValueError, "require --save.*race"):
            picture.select_scenes([race], None, False, None)
        with self.assertRaisesRegex(ValueError, "require --save.*race"):
            picture.select_scenes([title, race], "title,race", False, None)
        self.assertEqual(picture.select_scenes([title, race], None, False, None), ([title], [race]))
        with tempfile.TemporaryDirectory() as temporary:
            (Path(temporary) / "card-b").mkdir()
            self.assertEqual(picture.select_scenes([race], "race", False, temporary), ([race], []))

    def test_scene_names_cannot_overwrite_each_others_artifacts_on_windows(self):
        with self.assertRaisesRegex(ValueError, "scene names must be distinct"):
            picture.select_scenes([{"name": "title"}, {"name": "Title"}], None, False, None)

    def test_scene_names_stay_inside_the_output_folder(self):
        for name in ("../away", "nested/frame", "drive:frame", "space ", "NUL", "COM1.frame"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "not a file name"):
                picture.select_scenes([{"name": name}], None, False, None)
        self.assertEqual(picture.select_scenes([{"name": "Title screen"}], None, False, None),
                         ([{"name": "Title screen"}], []))

    def test_invalid_scene_values_and_timeouts_are_reported_before_capture(self):
        normal = {"name": "title", "seconds": 0, "max_over8": .1, "max_over48": .01}
        picture.check_scene_settings(normal)
        for key, wrong in (("seconds", float("nan")), ("seconds", -1), ("max_over8", 101),
                           ("max_over48", False), ("env", {"unexpected": 2})):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                picture.check_scene_settings(dict(normal, **{key: wrong}))
        with tempfile.TemporaryDirectory() as temporary:
            out = Path(temporary) / "report"
            run = subprocess.run([sys.executable, spec.origin, "--game", "unused", "--disc", "unused", "--dolphin", "unused",
                                  "--dolphin-user", temporary, "--out", str(out), "--timeout", "0"],
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 2)
            self.assertIn("timeout must be positive", run.stderr)
            self.assertFalse(out.exists())

    def test_select_scenes_requires_objects_and_boolean_flags(self):
        with self.assertRaisesRegex(ValueError, "list of objects"):
            picture.select_scenes({"title": "intro"}, None, False, None)
        for flag in ("slow", "needs_save"):
            with self.subTest(flag=flag), self.assertRaisesRegex(ValueError, f"{flag} must be a boolean"):
                picture.select_scenes([{"name": "intro", flag: "false"}], None, False, None)

    def test_cli_reports_output_folder_and_scene_preparation_errors(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            out = root / "report"
            out.touch()
            scenes = root / "scenes.json"
            scenes.write_text(json.dumps({"scenes": [{"name": "title", "seconds": 0,
                                                      "max_over8": 0, "max_over48": 0}]}), encoding="utf-8")
            argv = [spec.origin, "--game", "unused", "--disc", "unused", "--dolphin", "unused",
                    "--dolphin-user", temporary, "--out", str(out), "--scenes", str(scenes)]
            run = subprocess.run([sys.executable, *argv], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 2)
            self.assertIn("could not prepare the picture output folder", run.stderr)
            out.unlink()
            argv += ["--only", "title"]
            with patch.object(sys, "argv", argv), redirect_stdout(StringIO()), \
                    patch.object(picture, "capture", side_effect=PermissionError("locked save")):
                self.assertEqual(picture.main(), 2)
            self.assertIn("could not prepare the capture", (out / "report.html").read_text(encoding="utf-8"))
            with patch.object(sys, "argv", argv), redirect_stdout(StringIO()), \
                    patch.object(picture, "capture", return_value=(root / "test.dff", None)), \
                    patch.object(picture, "render_ours", return_value=(root / "test.ppm", None)), \
                    patch.object(picture, "render_dolphin", side_effect=UnicodeError("invalid profile")):
                self.assertEqual(picture.main(), 2)
            self.assertIn("could not prepare the renderer", (out / "report.html").read_text(encoding="utf-8"))
            report = out / "report.html"
            previous = report.read_bytes()
            errors = StringIO()
            with patch.object(sys, "argv", argv), redirect_stdout(StringIO()), redirect_stderr(errors), \
                    patch.object(picture, "capture", return_value=(None, "new capture failed")), \
                    patch.object(Path, "replace", side_effect=PermissionError("locked report")):
                self.assertEqual(picture.main(), 2)
            self.assertIn("could not publish the picture report", errors.getvalue())
            self.assertEqual(report.read_bytes(), previous)
            self.assertEqual(set(out.iterdir()), {report, out / "report.json"})
            self.assertIn('"exit_code": 2', (out / "report.json").read_text(encoding="utf-8"))

    def test_report_preserves_punctuation_and_unicode_in_image_links(self):
        links = picture.pictures_html("Piste #1 50% été")
        self.assertIn('src="Piste%20%231%2050%25%20%C3%A9t%C3%A9.ours.png"', links)

    def test_ini_updates_the_intended_section_and_all_occurrences(self):
        with tempfile.TemporaryDirectory() as temporary:
            config = Path(temporary) / "Dolphin.ini"
            config.write_text("[Core]\nBackend = Software\nBackend = OpenGL\n"
                              "  [AnotherSection]\nBackend = Keep this\n", encoding="utf-8-sig")
            picture.set_ini(config, {"Core": {"Backend": "Vulkan", "Extra": "1"}})
            self.assertEqual(config.read_text(encoding="utf-8"),
                             "[Core]\nBackend = Vulkan\nBackend = Vulkan\nExtra = 1\n"
                             "  [AnotherSection]\nBackend = Keep this\n")

    def test_failed_capture_start_removes_its_temporary_save(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            temp_directory = tempfile.TemporaryDirectory

            def isolated_save(**kwargs):
                kwargs.setdefault("dir", root)
                return temp_directory(**kwargs)

            args = SimpleNamespace(game="unavailable", disc="unused")
            with patch.object(picture.tempfile, "TemporaryDirectory", side_effect=isolated_save), \
                    patch.object(picture.subprocess, "Popen", side_effect=FileNotFoundError("missing executable")):
                dff, why = picture.capture({"name": "title", "seconds": 1}, args, root)

            self.assertIsNone(dff)
            self.assertIn("could not start the game", why)
            self.assertEqual([item.name for item in root.iterdir()], ["title.game.log"])

    def test_incomplete_capture_and_publication_failure_keep_existing_pair(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            dff, prims = root / "title.dff", root / "title.dff.prims"
            dff.write_bytes(b"prior FIFO")
            prims.write_bytes(b"prior index")
            args = SimpleNamespace(game="unused", disc="unused", timeout=1)
            scene = {"name": "title", "seconds": 1}

            def write_capture(_command, **kwargs):
                target = Path(kwargs["env"]["MKDD_DFF"].rsplit("@", 1)[0])
                self.assertNotEqual(target, dff)
                target.write_bytes(b"new FIFO")
                target.with_suffix(".dff.prims").write_bytes(footer)
                return SimpleNamespace(poll=lambda: 0, returncode=0)

            footer = b"# capture interrupted before final copy\n"
            with patch.object(picture.subprocess, "Popen", side_effect=write_capture):
                captured, why = picture.capture(scene, args, root)
            self.assertIsNone(captured)
            self.assertIn("before capturing", why)
            self.assertEqual(dff.read_bytes(), b"prior FIFO")
            self.assertEqual(prims.read_bytes(), b"prior index")

            footer = b"xfb 000000 000000 000000 000000 000000 000000\n"
            replace = Path.replace

            def reject_capture(source, target):
                if target == dff:
                    raise PermissionError("locked capture")
                return replace(source, target)

            with patch.object(picture.subprocess, "Popen", side_effect=write_capture), \
                    patch.object(Path, "replace", reject_capture):
                captured, why = picture.capture(scene, args, root)
            self.assertIsNone(captured)
            self.assertIn("could not publish the capture", why)
            self.assertEqual(dff.read_bytes(), b"prior FIFO")
            self.assertEqual(prims.read_bytes(), b"prior index")

            with patch.object(picture.subprocess, "Popen", side_effect=write_capture):
                captured, why = picture.capture(scene, args, root)
            self.assertIsNone(why)
            self.assertEqual(captured.read_bytes(), b"new FIFO")
            self.assertEqual(prims.read_bytes(), footer)
            self.assertFalse(list(root.glob(".picture-capture-*")))

    def test_dolphin_output_uses_a_separate_profile(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            profile = root / "Dolphin profile"
            config = profile / "Config" / "GFX.ini"
            config.parent.mkdir(parents=True)
            config.write_text("[Hardware]\nAdapter = 2\n", encoding="utf-8")
            existing = profile / "Dump" / "Frames" / "framedump_1.png"
            existing.parent.mkdir(parents=True)
            existing.write_bytes(b"existing frame")
            used_profiles = []

            def mock_dolphin(command, **kwargs):
                isolated = Path(command[command.index("-u") + 1])
                used_profiles.append(isolated)
                self.assertNotEqual(isolated, profile)
                self.assertIn("Adapter = 2", (isolated / "Config" / "GFX.ini").read_text(encoding="utf-8"))
                frames = isolated / "Dump" / "Frames"
                picture.Image.new("RGB", (4, 4), (25, 30, 50)).save(frames / "framedump_1.png")
                return SimpleNamespace(poll=lambda: 0)

            args = SimpleNamespace(dolphin="unused", dolphin_user=profile, timeout=1)
            with patch.object(picture.subprocess, "Popen", side_effect=mock_dolphin):
                rendered, why = picture.render_dolphin(root / "test.dff", args, root, "title", False)

            self.assertIsNone(why)
            with picture.Image.open(rendered) as image:
                self.assertEqual(image.getpixel((0, 0)), (25, 30, 50))
            self.assertEqual(existing.read_bytes(), b"existing frame")
            self.assertEqual(config.read_text(encoding="utf-8"), "[Hardware]\nAdapter = 2\n")
            self.assertFalse(used_profiles[0].exists())

    def test_dolphin_single_frame_is_used_while_the_process_is_running(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            previous = root / "title.dolphin.png"
            picture.Image.new("RGB", (1, 1), (31, 32, 33)).save(previous)
            polls = []

            def mock_dolphin(command, **kwargs):
                profile = Path(command[command.index("-u") + 1])
                first = profile / "Dump" / "Frames" / "framedump_1.png"
                def poll():
                    polls.append(len(polls))
                    if len(polls) == 1:
                        first.write_bytes(b"unfinished PNG")
                    else:
                        with picture.Image.open(previous) as image:
                            self.assertEqual(image.getpixel((0, 0)), (31, 32, 33))
                        picture.Image.new("RGB", (1, 1), (21, 22, 23)).save(first)
                    return None
                return SimpleNamespace(poll=poll)

            args = SimpleNamespace(dolphin="unused", dolphin_user=root, timeout=2)
            with patch.object(picture.subprocess, "Popen", side_effect=mock_dolphin), \
                    patch.object(picture, "stop") as stop, patch.object(picture.time, "sleep"):
                rendered, why = picture.render_dolphin(root / "test.dff", args, root, "title", False)
            self.assertIsNone(why)
            self.assertEqual(polls, [0, 1])
            stop.assert_called_once()
            with picture.Image.open(rendered) as image:
                self.assertEqual(image.getpixel((0, 0)), (21, 22, 23))

    def test_capture_detects_publication_as_the_game_exits(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)

            def start(_command, **kwargs):
                target = Path(kwargs["env"]["MKDD_DFF"].rsplit("@", 1)[0])

                def poll():
                    target.write_bytes(b"new FIFO")
                    target.with_suffix(".dff.prims").write_bytes(b"xfb 000000\n")
                    return 0

                return SimpleNamespace(poll=poll, returncode=0)

            with patch.object(picture.subprocess, "Popen", side_effect=start):
                captured, why = picture.capture({"name": "title", "seconds": 0},
                                                SimpleNamespace(game="unused", disc="unused", timeout=1), root)
            self.assertIsNone(why)
            self.assertEqual(captured.read_bytes(), b"new FIFO")

    def test_unavailable_renderer_and_unreadable_pictures_are_reported(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            args = SimpleNamespace(game="unavailable", timeout=1)
            with patch.object(picture.subprocess, "run", side_effect=FileNotFoundError("missing renderer")):
                rendered, why = picture.render_ours(root / "test.dff", args, root, "title", False)
            self.assertIsNone(rendered)
            self.assertIn("could not start our renderer", why)
            bad_image = root / "bad.png"
            bad_image.write_bytes(b"not an image")
            result, why = picture.compare(bad_image, bad_image, root, "title")
            self.assertIsNone(result)
            self.assertIn("could not read the comparison pictures", why)

    def test_failed_render_preserves_a_previous_picture(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            good = b"P6\n1 1\n255\n\x01\x02\x03"
            ours = root / "title.ours.ppm"
            ours.write_bytes(good)

            def mock_recompiler(command, **kwargs):
                Path(command[-2]).write_bytes(b"truncated")
                return SimpleNamespace(returncode=0)

            args = SimpleNamespace(game="unused", dolphin="unused", dolphin_user=root, timeout=1)
            with patch.object(picture.subprocess, "run", side_effect=mock_recompiler):
                result, error = picture.render_ours(root / "test.dff", args, root, "title", False)
            self.assertIsNone(result)
            self.assertIn("did not publish a readable picture", error)
            self.assertEqual(ours.read_bytes(), good)

            theirs = root / "title.dolphin.png"
            picture.Image.new("RGB", (2, 2)).save(theirs)
            original = theirs.read_bytes()

            def mock_dolphin(command, **kwargs):
                frames = Path(command[command.index("-u") + 1]) / "Dump" / "Frames"
                (frames / "framedump_1.png").write_bytes(b"truncated")
                (frames / "framedump_2.png").touch()
                return SimpleNamespace(poll=lambda: 0)

            with patch.object(picture.subprocess, "Popen", side_effect=mock_dolphin):
                result, error = picture.render_dolphin(root / "test.dff", args, root, "title", False)
            self.assertIsNone(result)
            self.assertIn("did not publish a readable picture", error)
            self.assertEqual(theirs.read_bytes(), original)
            self.assertFalse(list(root.glob(".picture-*")))

    def test_stop_escalates_without_an_unbounded_wait(self):
        calls = []

        def wait(timeout):
            calls.append(timeout)
            if "kill" not in calls:
                raise TimeoutExpired("fixture", timeout)
        process = SimpleNamespace(poll=lambda: None, terminate=lambda: calls.append("terminate"),
                                  kill=lambda: calls.append("kill"), wait=wait)
        picture.stop(process)
        self.assertEqual(calls, ["terminate", 2, "kill", 2])

    def test_comparison_reports_unreadable_or_unwritable_artifacts(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            frame = root / "frame.png"
            picture.Image.new("RGB", (4, 4)).save(frame)
            with patch.object(picture.Image, "MAX_IMAGE_PIXELS", 4):
                result, error = picture.compare(frame, frame, root, "title")
            self.assertIsNone(result)
            self.assertIn("could not read", error)
            (root / "title.ours.png").mkdir()
            result, error = picture.compare(frame, frame, root, "title")
            self.assertIsNone(result)
            self.assertIn("could not save", error)

    def test_failed_difference_publication_preserves_the_comparison_pair(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            frame = root / "frame.png"
            picture.Image.new("RGB", (4, 4)).save(frame)
            ours = root / "title.ours.png"
            diff = root / "title.diff.png"
            picture.Image.new("RGB", (4, 4), (20, 30, 40)).save(ours)
            picture.Image.new("RGB", (4, 4), (80, 90, 100)).save(diff)
            old_pair = ours.read_bytes(), diff.read_bytes()
            replace = Path.replace

            def locked_diff(source, output):
                if output == diff:
                    raise PermissionError("difference is locked")
                return replace(source, output)

            with patch.object(Path, "replace", locked_diff):
                result, error = picture.compare(frame, frame, root, "title")
            self.assertIsNone(result)
            self.assertIn("difference is locked", error)
            self.assertEqual((ours.read_bytes(), diff.read_bytes()), old_pair)
            self.assertCountEqual(root.iterdir(), [frame, ours, diff])
            self.assertEqual(picture.compare(frame, frame, root, "title"), ((100.0, 0.0, 0.0), None))
            self.assertEqual(ours.read_bytes(), frame.read_bytes())
            self.assertNotEqual(diff.read_bytes(), old_pair[1])


if __name__ == "__main__":
    unittest.main()
