from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import wave


SCRIPT = Path(__file__).resolve().parents[1] / "analysis" / "dsp_waves.py"


def wave_system(name=b"track-WSYS.aw", fmt=2, samples=2, rate=32000.0, size=2):
    block = bytearray(0xE4)
    struct.pack_into(">4s4I", block, 0, b"WSYS", len(block), 0, 0, 0x18)
    struct.pack_into(">4sII", block, 0x18, b"WINF", 1, 0x28)
    block[0x28:0x28 + len(name)] = name
    struct.pack_into(">II", block, 0x98, 1, 0xC0)
    struct.pack_into(">xBBxfIIIIIIhh", block, 0xC0, fmt, 60, rate, 0, size, 0, 0, 0, samples, 0, 0)
    return block


class WaveToolTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.archive = self.root / "fixture.baa"
        self.source = self.root / "track-WSYS.aw"
        self.source.write_bytes(b"\x80\x7f")
        self.archive.write_bytes(wave_system())

    def run_tool(self, *options):
        return subprocess.run([sys.executable, str(SCRIPT), self.archive.name, *options], cwd=self.root,
                              capture_output=True, text=True, timeout=60)

    def decode(self, name="track-WSYS.aw", output="out.wav"):
        return self.run_tool("--decode", name, "0", "--waves", ".", "-o", output)

    def test_pcm_needs_no_dol_and_nested_marker_is_data(self):
        run = self.decode()
        self.assertEqual(run.returncode, 0, run.stderr)
        with wave.open(str(self.root / "out.wav"), "rb") as fixture:
            self.assertEqual((fixture.getframerate(), fixture.getnframes()), (32000, 2))
            self.assertEqual(fixture.readframes(2), b"\x00\x80\x00\x7f")

    def test_bad_group_table_cannot_read_another_archive(self):
        malformed = wave_system()
        struct.pack_into(">I", malformed, 0x1C, 0xFFFFFFFF)
        self.archive.write_bytes(malformed + wave_system())
        run = self.run_tool()
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("WINF group table is outside WSYS", run.stderr)
        self.assertNotIn("Traceback", run.stderr)

    def test_invalid_rates_samples_and_formats_leave_output_untouched(self):
        existing = self.root / "out.wav"
        existing.write_bytes(b"keep")
        for change, diagnostic in (({"samples": 3}, "declared sample count"), ({"size": 3}, "declared wave byte range"),
                                   ({"rate": float("nan")}, "sample rate"), ({"fmt": 4}, "unsupported wave format")):
            with self.subTest(change=change):
                self.archive.write_bytes(wave_system(**change))
                run = self.decode()
                self.assertNotEqual(run.returncode, 0)
                self.assertIn(diagnostic, run.stderr)
                self.assertEqual(existing.read_bytes(), b"keep")
        self.assertIn("unknown", self.run_tool().stdout)

    def test_ambiguous_selection_path_components_and_aliases_are_rejected(self):
        self.archive.write_bytes(wave_system() * 2)
        self.assertIn("matches more than one entry", self.decode().stderr)
        self.archive.write_bytes(wave_system(name=b"..\\track-WSYS.aw"))
        self.assertIn("wave name is not a filename", self.decode(name="..\\track-WSYS.aw").stderr)
        self.archive.write_bytes(wave_system())
        self.assertIn("output path refers to an input", self.decode(output=self.source.name).stderr)
        self.assertEqual(self.source.read_bytes(), b"\x80\x7f")

    def test_publication_failure_keeps_destination_and_removes_staging(self):
        (self.root / "out.wav").mkdir()
        run = self.decode()
        self.assertNotEqual(run.returncode, 0)
        self.assertTrue((self.root / "out.wav").is_dir())
        self.assertEqual(list(self.root.glob("*.wav.tmp")), [])

    def test_zero_adpcm_samples_produce_an_empty_wave(self):
        sys.path.insert(0, str(SCRIPT.parent))
        try:
            import dsp_waves

            self.assertEqual(dsp_waves.decode(b"\x00" * 9, 0, 0), [])
        finally:
            sys.path.pop(0)

    def test_pcm_streaming_ignores_padding_and_rounds_the_sample_rate(self):
        count = 5000
        pcm = b"\x80\x7f" * (count // 2)
        self.source.write_bytes(pcm + b"unused wave padding")
        self.archive.write_bytes(wave_system(samples=count, rate=32000.75, size=self.source.stat().st_size))
        result = self.decode(output="export/out.wav")
        self.assertEqual(result.returncode, 0, result.stderr)
        with wave.open(str(self.root / "export/out.wav"), "rb") as waveform:
            self.assertEqual((waveform.getnframes(), waveform.getframerate()), (count, 32001))
            self.assertEqual(waveform.readframes(count), b"\x00\x80\0\x7f" * (count // 2))

    def test_adpcm_predictor_history_survives_stream_blocks(self):
        samples = 2048 * 16 + 5
        frames = b"\0\x10" + bytes(7) + bytes(2048 * 9)
        self.source.write_bytes(frames)
        self.archive.write_bytes(wave_system(fmt=0, samples=samples, size=len(frames)))
        dol = bytearray(0x140)
        for off, value in ((0x1C, 0x100), (0x64, 0x80328E60), (0xAC, 64)):
            struct.pack_into(">I", dol, off, value)
        struct.pack_into(">h", dol, 0x100, 2048)
        (self.root / "coefs.dol").write_bytes(dol)
        result = self.run_tool("--decode", self.source.name, "0", "--waves", ".", "--dol", "coefs.dol", "-o", "out.wav")
        self.assertEqual(result.returncode, 0, result.stderr)
        with wave.open(str(self.root / "out.wav"), "rb") as waveform:
            self.assertEqual(waveform.getnframes(), samples)
            self.assertEqual(waveform.readframes(samples), b"\x01\0" * samples)

    def test_requested_dol_is_protected_when_decoding_pcm(self):
        executable = self.root / "main.dol"
        executable.write_bytes(b"keep")
        result = self.run_tool("--decode", self.source.name, "0", "--waves", ".", "--dol", executable.name,
                               "-o", executable.name)
        self.assertIn("output path refers to an input file", result.stderr)
        self.assertEqual(executable.read_bytes(), b"keep")

    def test_arguments_and_standard_wav_header_size(self):
        self.assertIn("used only with --decode", self.run_tool("-o", "out.wav").stderr)
        self.assertIn("requires --waves and -o", self.run_tool("--decode", self.source.name, "0").stderr)
        self.assertIn("must be nonnegative",
                      self.run_tool("--decode", self.source.name, "-1", "--waves", ".", "-o", "out.wav").stderr)
        count = (0xFFFFFFFF - 36) // 2 + 1
        self.archive.write_bytes(wave_system(samples=count, size=count))
        self.assertIn("too large for a standard PCM WAV", self.decode().stderr)
        self.assertFalse((self.root / "out.wav").exists())

    def test_wave_filename_is_portable(self):
        for name in ("test?.aw", "test.aw.", "test.aw "):
            with self.subTest(name=name):
                self.archive.write_bytes(wave_system(name=name.encode("ascii")))
                self.assertIn("wave name is not a filename", self.decode(name=name).stderr)


if __name__ == "__main__":
    unittest.main()
