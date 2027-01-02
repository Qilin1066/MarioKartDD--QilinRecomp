import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import wave

MODULE = Path(__file__).resolve().parents[1] / "check" / "timing_check.py"
spec = importlib.util.spec_from_file_location("timing_check", MODULE)
timing = importlib.util.module_from_spec(spec)
spec.loader.exec_module(timing)


class TimingTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.checks = {"logic_hz": 60, "intervals": [{"name": "cue to attack", "from": "cue", "to": "attack", "tolerance_frames": 0}]}

    def tearDown(self):
        self.temp.cleanup()

    def capture(self, name, data):
        path = self.root / name
        path.write_text(json.dumps(data), encoding="utf-8")
        return timing.load_capture(path)

    def test_intervals_ignore_boot_offset(self):
        ref = self.capture("ref.json", {"fps": 60, "events": {"cue": {"frame": 100}, "attack": {"frame": 118}}})
        new = self.capture("new.json", {"fps": 60, "events": {"cue": {"frame": 500}, "attack": {"frame": 518}}})
        self.assertTrue(timing.compare(ref, new, self.checks)["passed"])
        new["events"]["attack"]["frame"] += 1
        report = timing.compare(ref, new, self.checks)
        self.assertFalse(report["passed"])
        self.assertEqual(report["intervals"][0]["delta_frames"], 1)

    def test_different_capture_rates(self):
        ref = self.capture("ref.json", {"fps": 60, "events": {"cue": {"frame": 10}, "attack": {"frame": 28}}})
        new = self.capture("new.json", {"fps": 120, "events": {"cue": {"frame": 20}, "attack": {"frame": 56}}})
        self.assertTrue(timing.compare(ref, new, self.checks)["passed"])

    def test_bad_inputs_fail(self):
        data = self.capture("x.json", {"events": {"cue": {"frame": 1}}})
        with self.assertRaises(ValueError):
            timing.compare(data, data, self.checks)
        with self.assertRaises(ValueError):
            self.capture("bad.json", {"fps": 0})
        with self.assertRaises(ValueError):
            self.capture("bad.json", {"fps": "NaN"})
        data["events"]["attack"] = {"frame": 0}
        with self.assertRaises(ValueError):
            timing.compare(data, data, self.checks)

    def test_json_objects_required(self):
        with self.assertRaisesRegex(ValueError, "capture must be a JSON object"):
            self.capture("bad.json", [])
        data = self.capture("bad.json", {"events": []})
        with self.assertRaisesRegex(ValueError, "capture events must be a JSON object"):
            timing.compare(data, data, self.checks)
        with self.assertRaisesRegex(ValueError, "timing checks must be a JSON object"):
            timing.compare(data, data, [])

    def test_video_edges_and_occurrence(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest('Pillow is not installed')
        frames = self.root / "frames"
        frames.mkdir()
        for index in range(12):
            colour = (255, 0, 0) if index in (3, 4, 8, 9) else (0, 0, 0)
            Image.new("RGB", (4, 4), colour).save(frames / f"{index:04d}.png")
        data = self.capture("x.json", {"fps": 60, "frames": "frames"})
        probe = {"name": "cue", "source": "video", "roi": [0, 0, 4, 4], "rgb": [255, 0, 0], "occurrence": 2}
        self.assertEqual(timing.video_event(data, probe) * 60, 8)
        probe["roi"] = [0, 0, 5, 4]
        with self.assertRaises(ValueError):
            timing.video_event(data, probe)

    def test_missing_frame_index_rejected(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest('Pillow is not installed')
        frames = self.root / "indexed"
        frames.mkdir()
        for index in range(3):
            Image.new("RGB", (2, 2), (255, 0, 0)).save(frames / f"{index}.png")
        (self.root / "frames.csv").write_text("file,vi_retrace\n0.png,10\n1.png,11\n2.png,13\n")
        with self.assertRaisesRegex(ValueError, "missing retraces"):
            self.capture("x.json", {"frames": "indexed", "frame_index": "frames.csv"})

    def test_frame_index_sets_presentation_order(self):
        frames = self.root / "indexed"
        frames.mkdir()
        for filename in ("1.png", "2.png", "10.png"):
            (frames / filename).touch()
        (frames / "notes.png").mkdir()
        index = self.root / "frames.csv"
        index.write_text("file,vi_retrace\n10.png,12\n2.png,11\n1.png,10\n")
        capture = self.capture("x.json", {"frames": "indexed", "frame_index": "frames.csv"})
        paths, indices = timing.video_frames(capture)
        self.assertEqual([path.name for path in paths], ["1.png", "2.png", "10.png"])
        self.assertEqual(indices, [10, 11, 12])

        index.write_text("file,vi_retrace\nmissing.png,12\n2.png,11\n1.png,10\n")
        with self.assertRaisesRegex(ValueError, "index does not match"):
            self.capture("x.json", {"frames": "indexed", "frame_index": "frames.csv"})
        index.write_text("file,vi_retrace\n10.png,12\n2.png,11\n1.png,11\n")
        with self.assertRaisesRegex(ValueError, "same retrace"):
            self.capture("x.json", {"frames": "indexed", "frame_index": "frames.csv"})

    def test_windows_utf8_bom_in_capture_and_index(self):
        frames = self.root / "frames"
        frames.mkdir()
        (frames / "frame.png").touch()
        (self.root / "index.csv").write_text("file,vi_retrace\nframe.png,10\n", encoding="utf-8-sig")
        capture = self.root / "capture.json"
        capture.write_text('{"frames":"frames","frame_index":"index.csv"}', encoding="utf-8-sig")
        paths, indices = timing.video_frames(timing.load_capture(capture))
        self.assertEqual(paths, [(frames / "frame.png").resolve()])
        self.assertEqual(indices, [10])

    def test_capture_metadata_cannot_override_derived_video_index(self):
        frames = self.root / "frames"
        frames.mkdir()
        (frames / "frame.png").touch()
        data = self.capture("capture.json", {"frames": "frames", "_video": [[], []]})
        self.assertEqual(timing.video_frames(data), ([(frames / "frame.png").resolve()], [0]))

    def test_capture_index_reports_malformed_columns_and_rows(self):
        frames = self.root / "frames"
        frames.mkdir()
        (frames / "frame.png").touch()
        index = self.root / "index.csv"
        for csv, error in (
            ("file,file,vi_retrace\na,frame.png,0\n", "one file column"),
            ("file,vi_retrace\nframe.png,0,extra\n", "incomplete capture index row 2"),
            ("file,vi_retrace\nframe.png,0\nframe.png,1\n", "same frame twice on row 3"),
            ("file,vi_retrace\nframe.png,bad\n", "invalid retrace on capture index row 2"),
            ('file,vi_retrace\n"frame.png"ignored,0\n', "malformed capture index CSV"),
        ):
            index.write_text(csv, encoding="utf-8")
            with self.subTest(csv=csv), self.assertRaisesRegex(ValueError, error):
                self.capture("capture.json", {"frames": "frames", "frame_index": "index.csv"})

    def test_unindexed_numbered_frames_keep_numeric_order(self):
        frames = self.root / "frames"
        frames.mkdir()
        for name in ("take-10.png", "take-9.png", "take-8.png"):
            (frames / name).touch()
        capture = self.capture("capture.json", {"frames": "frames"})
        paths, indices = timing.video_frames(capture)
        self.assertEqual([path.name for path in paths], ["take-8.png", "take-9.png", "take-10.png"])
        self.assertEqual(indices, [0, 1, 2])
        (frames / "take-08.png").touch()
        capture = self.capture("capture.json", {"frames": "frames"})
        with self.assertRaisesRegex(ValueError, "duplicate frame numbers"):
            timing.video_frames(capture)
        (frames / "take-08.png").unlink()
        (frames / "take-9.png").unlink()
        with self.assertRaisesRegex(ValueError, "missing frame numbers"):
            timing.video_frames(self.capture("capture.json", {"frames": "frames"}))

    def test_video_roi_and_exact_channel_tolerance(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest("Pillow is not installed")
        frames = self.root / "frames"
        frames.mkdir()
        Image.new("RGB", (2, 2), (1, 0, 0)).save(frames / "frame.png")
        data = self.capture("video.json", {"frames": "frames"})
        detector = {"name": "one", "roi": [1, 1, 1, 1], "rgb": [0, 0, 0], "max_channel_error": "1"}
        self.assertEqual(timing.video_event(data, detector), 0)
        detector["max_channel_error"] = "0.999999999999999999"
        with self.assertRaisesRegex(ValueError, "video event one not found"):
            timing.video_event(data, detector)
        with patch.object(Image, "MAX_IMAGE_PIXELS", 1), self.assertRaisesRegex(ValueError, "image size limit"):
            timing.video_event(data, detector)
        for field, value in (("roi", None), ("rgb", "000")):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, field):
                timing.video_event(data, dict(detector, **{field: value}))

    def test_audio_onset(self):
        with wave.open(str(self.root / "audio.wav"), "wb") as out:
            out.setparams((1, 2, 1000, 0, "NONE", "not compressed"))
            out.writeframes(struct.pack("<" + "h" * 100, *([0] * 40 + [16000] * 20 + [0] * 40)))
        data = self.capture("x.json", {"audio": "audio.wav"})
        result = timing.audio_event(data, {"name": "sound", "window_ms": 5, "rms": .1})
        self.assertEqual(result, timing.Fraction(40, 1000))

    def test_audio_onsets_are_aligned_to_the_capture_clock(self):
        with wave.open(str(self.root / "audio.wav"), "wb") as out:
            out.setparams((1, 2, 1000, 0, "NONE", "not compressed"))
            out.writeframes(struct.pack("<100h", *([0] * 40 + [16000] * 60)))
        capture = self.capture("audio.json", {"audio": "audio.wav"})
        for start in (0, 0.036, 0.038):
            event = timing.audio_event(capture, {"name": "cue", "window_ms": 5, "rms": .3, "search_seconds": [start, .095]})
            self.assertEqual(event, timing.Fraction(40, 1000))
        with self.assertRaisesRegex(ValueError, "occurrence must be"):
            timing.audio_event(capture, {"name": "cue", "occurrence": False})
        with self.assertRaisesRegex(ValueError, "pair of times"):
            timing.audio_event(capture, {"name": "cue", "search_seconds": {"0": 30, "1": 40}})

    def test_audio_search_end_does_not_shorten_a_qualifying_rms_window(self):
        with wave.open(str(self.root / "audio.wav"), "wb") as out:
            out.setparams((1, 2, 1000, 0, "NONE", "not compressed"))
            samples = [0] * 50
            samples[44] = 32767
            out.writeframes(struct.pack("<50h", *samples))
        capture = self.capture("audio.json", {"audio": "audio.wav"})
        detector = {"name": "cue", "window_ms": 5, "rms": .4, "search_seconds": [.039, .041]}
        self.assertEqual(timing.audio_event(capture, detector), timing.Fraction(40, 1000))
        detector["search_seconds"][1] = .04
        with self.assertRaisesRegex(ValueError, "event cue not found"):
            timing.audio_event(capture, detector)

    def test_timing_check_validates_detector_and_interval_config_before_reading_media(self):
        capture = self.capture("capture.json", {})
        scenarios = (
            ({"events": {}}, "event detectors must be a list"),
            ({"events": ["cue"]}, "event detector 1 must be a JSON object"),
            ({"events": [{}]}, "event detector 1 needs a name"),
            ({"intervals": {}}, "intervals must be a list"),
            ({"intervals": ["cue"]}, "interval 1 must be a JSON object"),
            ({"intervals": [{"to": "attack"}]}, "needs named from and to events"),
            ({"intervals": [{"from": "cue", "to": "attack", "name": 5}]}, "needs a nonempty display name"),
            ({"intervals": [{"from": "cue", "to": "attack", "tolerance_frames": -1}]}, "frame tolerance"),
        )
        for replacements, message in scenarios:
            with self.subTest(replacements=replacements), self.assertRaisesRegex(ValueError, message):
                timing.compare(capture, capture, self.checks | replacements)

    def test_timing_report_does_not_overwrite_capture_media(self):
        frames = self.root / "frames"
        frames.mkdir()
        video = frames / "test.png"
        audio = self.root / "test.wav"
        index = self.root / "index.csv"
        for file in (video, audio, index):
            file.write_bytes(b"captured data")
        alias = self.root / "report.link"
        alias.hardlink_to(audio)
        reference = self.root / "reference.json"
        reference.write_text("invalid metadata", encoding="utf-8")
        candidate = self.root / "candidate.json"
        candidate.write_text(json.dumps({"frames": "frames", "audio": audio.name, "frame_index": index.name}),
                             encoding="utf-8")
        config = self.root / "checks.json"
        config.write_text(json.dumps(self.checks), encoding="utf-8")
        for output in (video, audio, index, alias):
            command = [sys.executable, "-B", str(MODULE), "--reference", str(reference), "--candidate",
                       str(candidate), "--checks", str(config), "--out", str(output)]
            result = subprocess.run(command, timeout=60, capture_output=True, text=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("separate path from capture media", result.stderr)
            self.assertEqual(output.read_bytes(), b"captured data")

    def test_truncated_audio_reports_a_data_error(self):
        audio = self.root / "audio.wav"
        with wave.open(str(audio), "wb") as out:
            out.setparams((2, 2, 1000, 0, "NONE", "not compressed"))
            out.writeframes(bytes(400))
        audio.write_bytes(audio.read_bytes()[:-1])
        data = self.capture("x.json", {"audio": audio.name})
        with self.assertRaisesRegex(ValueError, "truncated PCM audio"):
            timing.audio_event(data, {"name": "sound", "window_ms": 5})

    def test_audio_threshold_is_exact_at_the_sample_amplitude(self):
        with wave.open(str(self.root / "audio.wav"), "wb") as out:
            out.setparams((1, 2, 1000, 0, "NONE", "not compressed"))
            out.writeframes(struct.pack("<5h", *([16384] * 5)))
        data = self.capture("audio.json", {"audio": "audio.wav"})
        self.assertEqual(timing.audio_event(data, {"name": "sound", "rms": "0.5"}), 0)
        with self.assertRaisesRegex(ValueError, "event sound not found"):
            timing.audio_event(data, {"name": "sound", "rms": "0.50000000000000000001"})

    def test_truncated_wav_header_names_the_file(self):
        (self.root / "audio.wav").write_bytes(b"RIFF")
        capture = self.capture("audio.json", {"audio": "audio.wav"})
        with self.assertRaisesRegex(ValueError, "truncated WAV header.*audio.wav"):
            timing.audio_event(capture, {"name": "cue"})

    def test_missing_events_are_reported_in_interval_order(self):
        capture = self.capture("capture.json", {})
        with self.assertRaisesRegex(ValueError, "missing event cue"):
            timing.compare(capture, capture, self.checks)

    def test_report_replaces_output_without_touching_another_temporary_file(self):
        report = self.root / "reports" / "report.json"
        report.parent.mkdir()
        prior_temporary = report.with_suffix(".json.tmp")
        prior_temporary.write_text("another process")
        timing.write_report(report, {"passed": True})
        timing.write_report(report, {"passed": False})
        self.assertEqual(json.loads(report.read_text()), {"passed": False})
        self.assertEqual(prior_temporary.read_text(), "another process")
        self.assertEqual(set(report.parent.iterdir()), {report, prior_temporary})

    def test_cli_missing_events_cannot_pass(self):
        for name in ("ref.json", "new.json"):
            self.capture(name, {"events": {}})
        checks = self.root / "checks.json"
        checks.write_text(json.dumps(self.checks))
        result = subprocess.run([sys.executable, str(MODULE), "--reference", str(self.root / "ref.json"), "--candidate",
                                 str(self.root / "new.json"), "--checks", str(checks), "--out", str(self.root / "report.json")], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("missing event", result.stderr)
        self.assertFalse(json.loads((self.root / "report.json").read_text())["passed"])

    def test_cli_never_replaces_input_metadata_with_a_report(self):
        for name in ("ref.json", "new.json"):
            self.capture(name, {"events": {}})
        checks = self.root / "checks.json"
        source = json.dumps(self.checks)
        checks.write_text(source, encoding="utf-8")
        command = [sys.executable, str(MODULE), "--reference", str(self.root / "ref.json"), "--candidate",
                   str(self.root / "new.json"), "--checks", str(checks), "--out"]
        alias = self.root / "alias.json"
        alias.hardlink_to(checks)
        for target in (checks, alias):
            result = subprocess.run([*command, str(target)], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 2)
            self.assertIn("separate path", result.stderr)
            self.assertEqual(target.read_text(encoding="utf-8"), source)

    def test_cli_unrepresentable_result_reports_a_data_error(self):
        data = {"events": {"cue": {"frame": 0}, "attack": {"seconds": "1e1000"}}}
        self.capture("ref.json", data)
        self.capture("new.json", data)
        checks = self.root / "checks.json"
        checks.write_text(json.dumps(self.checks), encoding="utf-8")
        report = self.root / "report.json"
        result = subprocess.run([sys.executable, str(MODULE), "--reference", str(self.root / "ref.json"), "--candidate",
                                 str(self.root / "new.json"), "--checks", str(checks), "--out", str(report)],
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 2)
        self.assertNotIn("Traceback", result.stderr)
        self.assertIn("error", json.loads(report.read_text(encoding="utf-8")))


if __name__ == "__main__":
    unittest.main()
