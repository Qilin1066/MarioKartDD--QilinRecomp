#!/usr/bin/env python3
"""Compare cue/attack/counter intervals from matched Dolphin and recomp captures.

Capture JSON: {"fps":60,"frames":"frames","audio":"sound.wav","events":{...}}.
Events may be annotated as {"frame":123} or {"seconds":2.05}; otherwise the
checks file defines a video colour probe or an audio RMS onset detector.
See docs/timing-validation.md. No game events or timing claims are invented.
"""
import argparse
from bisect import bisect_left
import csv
from fractions import Fraction
import json
import math
from pathlib import Path
import re
import struct
import sys
import tempfile
import wave


def object_value(value, label):
    if not isinstance(value, dict):
        raise ValueError(f"{label} must be a JSON object")
    return value


def number(value, label, minimum=0):
    if isinstance(value, bool):
        raise ValueError(f"{label} must be a number")
    try:
        result = Fraction(str(value))
    except (ValueError, ZeroDivisionError) as error:
        raise ValueError(f"invalid {label}: {value}") from error
    if result < minimum:
        raise ValueError(f"{label} must be at least {minimum}")
    return result


def load_capture(path):
    data = object_value(json.loads(Path(path).read_text(encoding="utf-8-sig")), "capture")
    fps = number(data.get("fps", 60), "fps")
    if fps <= 0:
        raise ValueError("fps must be positive")
    data.pop("_video", None)
    data["_fps"], data["_base"] = fps, Path(path).resolve().parent
    for key in ("frames", "audio", "frame_index"):
        if key in data and (not isinstance(data[key], str) or not data[key].strip() or "\0" in data[key]):
            raise ValueError(f"{key} must name a capture file or folder")
    for medium in ("video", "audio"):
        origin = medium + "_start_seconds"
        data[origin] = number(data.get(origin, 0), origin)
    if "frame_index" in data:
        video_frames(data)
    return data


def annotated(capture, name):
    event = object_value(capture.get("events", {}), "capture events").get(name)
    if event is None:
        return None
    if not isinstance(event, dict) or ("frame" in event) == ("seconds" in event):
        raise ValueError(f"{name}: annotate exactly one of frame or seconds")
    if "seconds" in event:
        return number(event["seconds"], name)
    frame = number(event["frame"], name)
    if frame.denominator != 1:
        raise ValueError(f"{name}: frame annotations must use whole frames")
    if "frame_index" in capture:
        _, captured = video_frames(capture)
        if not captured[0] <= frame <= captured[-1]:
            raise ValueError(f"{name}: the annotated retrace does not appear in the capture index")
    return capture.get("video_start_seconds", 0) + frame / capture["_fps"]


def occurrence(spec):
    value = spec.get("occurrence", 1)
    if isinstance(value, bool) or not isinstance(value, int) or value < 1:
        raise ValueError("occurrence must be a positive integer")
    return value


def stable_windows(spec):
    value = spec.get("confirm_windows", 1)
    if isinstance(value, bool) or not isinstance(value, int) or value < 1:
        raise ValueError("confirm_windows must be a positive integer")
    return value


def onset(samples, start, desired, confirm, label):
    """Find an onset that remains active, reporting its first sample's time."""
    found = 0
    active = 0
    for at, on in samples:
        if not on:
            active = 0
            continue
        if not active:
            began = at
        active += 1
        if active == confirm and began >= start:
            found += 1
            if found == desired:
                return began
    raise ValueError(f"{label} not found")


def search_window(spec):
    bounds = spec.get("search_seconds", [0, 3600])
    if not isinstance(bounds, (list, tuple)) or len(bounds) != 2:
        raise ValueError("search_seconds must be a pair of times")
    start, end = bounds
    start, end = number(start, "search start"), number(end, "search end")
    if end <= start:
        raise ValueError("search end must follow its start")
    return start, end


def image_files(folder):
    return [path for path in folder.iterdir() if path.suffix.lower() in (".png", ".ppm", ".bmp") and path.is_file()]


def order_unindexed_frames(frames):
    numbered = [re.fullmatch(r"(.*?)([0-9]+)", frame.stem) for frame in frames]
    if all(numbered) and len({match[1] for match in numbered}) == 1:
        numbers = [int(match[2]) for match in numbered]
        if len(set(numbers)) != len(numbers):
            raise ValueError("unindexed capture contains duplicate frame numbers")
        ordered = sorted(zip(numbers, frames))
        if any(b[0] != a[0] + 1 for a, b in zip(ordered, ordered[1:])):
            raise ValueError("unindexed capture contains missing frame numbers")
        return [frame for _, frame in ordered]
    return sorted(frames)


def video_frames(capture):
    if "_video" in capture:
        return capture["_video"]
    folder = capture["_base"] / capture["frames"]
    frames = image_files(folder)
    if not frames:
        raise ValueError(f"no frames in {folder}")
    frame_numbers = list(range(len(frames)))
    if "frame_index" in capture:
        with (capture["_base"] / capture["frame_index"]).open(newline="", encoding="utf-8-sig") as index:
            reader = csv.DictReader(index, strict=True)
            try:
                if not reader.fieldnames or any(reader.fieldnames.count(field) != 1 for field in ("file", "vi_retrace")):
                    raise ValueError("capture index requires one file column and one vi_retrace column")
                by_file = {}
                for row in reader:
                    if None in row or row["file"] is None or row["vi_retrace"] is None:
                        raise ValueError(f"incomplete capture index row {reader.line_num}")
                    if re.fullmatch(r"-?[0-9]+", row["vi_retrace"].strip()) is None:
                        raise ValueError(f"invalid retrace on capture index row {reader.line_num}")
                    if row["file"] in by_file:
                        raise ValueError(f"capture index lists the same frame twice on row {reader.line_num}")
                    try:
                        by_file[row["file"]] = int(row["vi_retrace"])
                    except ValueError as error:
                        raise ValueError(f"invalid retrace on capture index row {reader.line_num}") from error
            except csv.Error as error:
                raise ValueError(f"malformed capture index CSV: {error}") from error
        if by_file.keys() != {frame.name for frame in frames}:
            raise ValueError("capture index does not match its frames")
        frames.sort(key=lambda frame: by_file[frame.name])
        frame_numbers = [by_file[frame.name] for frame in frames]
        if len(set(frame_numbers)) != len(frame_numbers):
            raise ValueError("capture index assigns multiple frames to the same retrace")
        if any(b != a + 1 for a, b in zip(frame_numbers, frame_numbers[1:])):
            raise ValueError("capture has missing retraces; frame-accurate timing cannot be established")
    else:
        frames = order_unindexed_frames(frames)
    if any(value < 0 for value in frame_numbers):
        raise ValueError("negative capture frame index")
    capture["_video"] = frames, frame_numbers
    return capture["_video"]


def video_event(capture, spec):
    from PIL import Image
    desired_occurrence = occurrence(spec)
    frames, frame_numbers = video_frames(capture)
    roi = spec["roi"]
    if not isinstance(roi, (list, tuple)) or len(roi) != 4 or any(isinstance(v, bool) or not isinstance(v, int) for v in roi):
        raise ValueError("roi must be four integers: x, y, width, height")
    x, y, width, height = roi
    if min(x, y) < 0 or min(width, height) <= 0:
        raise ValueError("invalid roi bounds")
    rgb = spec["rgb"]
    if (not isinstance(rgb, (list, tuple)) or len(rgb) != 3
            or any(isinstance(v, bool) or not isinstance(v, int) or not 0 <= v <= 255 for v in rgb)):
        raise ValueError("rgb must have three values from 0 to 255")
    distance = number(spec.get("max_channel_error", 16), "colour tolerance")
    fraction = number(spec.get("min_fraction", .5), "pixel fraction")
    if fraction <= 0 or fraction > 1 or distance > 255:
        raise ValueError("pixel fraction or colour tolerance out of range")
    start, end = search_window(spec)
    tolerance = math.floor(distance)
    required = math.ceil(fraction * width * height)
    origin = capture.get("video_start_seconds", 0)
    first = max(0, bisect_left(frame_numbers, (start - origin) * capture["_fps"]) - 1)
    last = bisect_left(frame_numbers, (end - origin) * capture["_fps"])

    def samples():
        for index in range(first, last):
            try:
                with Image.open(frames[index]) as image:
                    if x + width > image.width or y + height > image.height:
                        raise ValueError(f"roi outside frame {frames[index]}")
                    crop = image.crop((x, y, x + width, y + height)).convert("RGB")
                    channels = iter(crop.tobytes())
                    matching = sum(max(abs(channel - wanted) for channel, wanted in zip(pixel, rgb)) <= tolerance
                                   for pixel in zip(channels, channels, channels, strict=True))
            except Image.DecompressionBombError as error:
                raise ValueError(f"frame {frames[index]} exceeds the image size limit") from error
            yield origin + Fraction(frame_numbers[index], 1) / capture["_fps"], matching >= required

    return onset(samples(), start, desired_occurrence, stable_windows(spec), f"video event {spec['name']}")


def audio_event(capture, spec):
    desired_occurrence = occurrence(spec)
    threshold = number(spec.get("rms", .05), "audio threshold")
    if threshold <= 0 or threshold > 1:
        raise ValueError("audio threshold must be greater than zero and at most full scale")
    scaled_energy = (threshold * 32768) ** 2
    start, end = search_window(spec)
    path = capture["_base"] / capture["audio"]
    try:
        source = wave.open(str(path), "rb")
    except EOFError as error:
        raise ValueError(f"truncated WAV header in {path}") from error
    with source:
        if source.getsampwidth() != 2 or source.getcomptype() != "NONE":
            raise ValueError("audio must be uncompressed 16-bit PCM WAV")
        rate, channels = source.getframerate(), source.getnchannels()
        channel = spec.get("channel")
        if channel is not None and (type(channel) is not int or not 0 <= channel < channels):
            raise ValueError(f"audio channel must be a zero-based index below {channels}")
        window_ms = number(spec.get("window_ms", 5), "audio window")
        if window_ms <= 0 or window_ms > 1000:
            raise ValueError("audio window must be greater than zero and at most 1000 ms")
        window = max(1, round(window_ms * rate / 1000))
        # Keep the RMS grid tied to sample zero. The search bounds select window
        # timestamps without discarding samples from a qualifying window.
        origin = capture.get("audio_start_seconds", 0)
        begin = max(0, ((start - origin) * rate // window - 1) * window)
        total = source.getnframes()
        stop = min(total, math.ceil((end - origin) * rate))
        source.setpos(min(begin, total))

        def samples():
            for sample in range(begin, stop, window):
                count = min(window, total - sample)
                raw = source.readframes(count)
                if len(raw) != count * channels * 2:
                    raise ValueError(f"truncated PCM audio at frame {sample}")
                values = struct.unpack(f"<{len(raw) // 2}h", raw)
                if channel is not None:
                    values = values[channel::channels]
                yield origin + Fraction(sample, rate), sum(value * value for value in values) >= scaled_energy * len(values)

        return onset(samples(), start, desired_occurrence, stable_windows(spec), f"audio event {spec['name']}")


def event_time(capture, name, detectors):
    manual = annotated(capture, name)
    if manual is not None:
        return manual
    if name not in detectors:
        raise ValueError(f"missing event {name}; provide an annotation or detector")
    spec = detectors[name]
    if spec.get("source") == "video":
        return video_event(capture, spec)
    if spec.get("source") == "audio":
        return audio_event(capture, spec)
    raise ValueError(f"unknown detector source for {name}")


def compare(reference, candidate, config):
    config = object_value(config, "timing checks")
    hz = number(config.get("logic_hz", 60), "logic_hz")
    if hz <= 0:
        raise ValueError("logic_hz must be positive")
    specs = config.get("events", [])
    if not isinstance(specs, list):
        raise ValueError("event detectors must be a list")
    detectors = {}
    for position, spec in enumerate(specs, 1):
        spec = object_value(spec, f"event detector {position}")
        name = spec.get("name")
        if not isinstance(name, str) or not name.strip():
            raise ValueError(f"event detector {position} needs a name")
        if name in detectors:
            raise ValueError("duplicate event detectors")
        detectors[name] = spec
    intervals = config.get("intervals", [])
    if not isinstance(intervals, list):
        raise ValueError("intervals must be a list")
    if not intervals:
        raise ValueError("at least one interval is required")
    prepared = []
    names = {}
    labels = set()
    for position, interval in enumerate(intervals, 1):
        interval = object_value(interval, f"interval {position}")
        start, end = interval.get("from"), interval.get("to")
        if any(not isinstance(name, str) or not name.strip() for name in (start, end)):
            raise ValueError(f"interval {position} needs named from and to events")
        name = interval.get("name", f"{start} -> {end}")
        if not isinstance(name, str) or not name.strip():
            raise ValueError(f"interval {position} needs a nonempty display name")
        if name in labels:
            raise ValueError(f"duplicate interval name: {name}")
        labels.add(name)
        tolerance = number(interval.get("tolerance_frames", 0), "frame tolerance")
        prepared.append((name, start, end, tolerance))
        names.update(dict.fromkeys((start, end)))
    times = [{name: event_time(capture, name, detectors) for name in names} for capture in (reference, candidate)]
    results = []
    for name, start, end, tolerance in prepared:
        durations = [timing[end] - timing[start] for timing in times]
        if min(durations) < 0:
            raise ValueError(f"reversed interval {start} -> {end}")
        delta = (durations[1] - durations[0]) * hz
        results.append({"name": name,
                        "reference_frames": float(durations[0] * hz), "candidate_frames": float(durations[1] * hz),
                        "delta_frames": float(delta), "delta_ms": float(delta * 1000 / hz),
                        "tolerance_frames": float(tolerance), "passed": abs(delta) <= tolerance})
    events = {name: {"reference_seconds": float(times[0][name]), "candidate_seconds": float(times[1][name])} for name in names}
    return {"passed": all(item["passed"] for item in results), "logic_hz": float(hz), "events": events, "intervals": results}


def write_report(path, report):
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, prefix=f".{path.name}.", suffix=".tmp",
                                         encoding="utf-8", delete=False) as output:
            temporary = Path(output.name)
            json.dump(report, output, indent=2)
            output.write("\n")
        temporary.replace(path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def capture_assets(metadata):
    try:
        data = json.loads(metadata.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError):
        return
    if not isinstance(data, dict):
        return
    base = metadata.resolve().parent
    for key in ("audio", "frame_index"):
        if isinstance(data.get(key), str) and data[key]:
            yield base / data[key]
    folder = data.get("frames")
    if isinstance(folder, str) and folder:
        folder = base / folder
        if folder.is_dir():
            yield from image_files(folder)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--checks", type=Path, required=True)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.out:
        try:
            target = args.out.resolve()
            inputs = (args.reference, args.candidate, args.checks)
            if any(item.resolve() == target or (target.exists() and item.exists() and target.samefile(item)) for item in inputs):
                raise ValueError("the timing report must have a separate path from the input metadata")
            if target.exists():
                assets = (asset for metadata in (args.reference, args.candidate) for asset in capture_assets(metadata))
                if any(asset.resolve() == target or (asset.exists() and target.samefile(asset)) for asset in assets):
                    raise ValueError("the timing report must have a separate path from capture media")
        except (OSError, RuntimeError, ValueError) as error:
            print(f"timing check: {error}", file=sys.stderr)
            return 2
    try:
        report = compare(load_capture(args.reference), load_capture(args.candidate), json.loads(args.checks.read_text(encoding="utf-8-sig")))
        if args.out:
            write_report(args.out, report)
        for item in report["intervals"]:
            print(f"{'PASS' if item['passed'] else 'FAIL'} {item['name']}: {item['delta_frames']:+.3f} frames ({item['delta_ms']:+.3f} ms)")
        return 0 if report["passed"] else 1
    except (OverflowError, ValueError, KeyError, TypeError, OSError, ImportError, wave.Error) as error:
        if args.out:
            try:
                write_report(args.out, {"passed": False, "error": str(error), "intervals": []})
            except OSError as write_error:
                print(f"timing report could not be written: {write_error}", file=sys.stderr)
        print(f"timing check: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
