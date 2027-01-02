#!/usr/bin/env python3
"""Compare our renderer with Dolphin's on the same frames, pixel for pixel.

    tools/check/picture_check.py --game <build>/mkdd --disc <extracted disc>
                                 --dolphin <dolphin-emu-nogui> --dolphin-user <dir>
                                 [--save <user folder>] [--out <dir>] [--slow] [--only name,...]
                                 [--colour console|true|both]

For each scene in picture_scenes.json (beside this script), the game runs
headless from a fresh save (or, for scenes marked "needs_save", a copy of
the saves in --save: a user folder with a profile in it, such as your own
qilin/mkdd; it's only read), driven there by the scene's scripted input, and
captures one frame as a Dolphin FIFO log (MKDD_DFF). Both renderers then
draw that log from the same start (an empty EFB, the log's registers and
memory): ours with `mkdd --render-dff`, Dolphin with its FIFO player, each
at the console's resolution with the console's copy filter, and the two
pictures are compared as they are, with no resampling. Each scene is compared
in the console's 18-bit colour and in true colour (Dolphin's "Force 24-Bit
Color", our `true_color`), or one of them (--colour).

A scene passes when the share of pixels more than 8 of 255 off in any channel
is within its `max_over8`, and the share more than 48 off within `max_over48`
(percent; the pictures are otherwise expected to be equal but for rounding in
filtering, which differs from one GPU to the next).

A frame that samples a texture the GPU copied from the picture in an earlier
frame is drawn by both from what RAM held there (the log has no such copy),
so it still compares, but neither picture is the game's: choose scenes drawn
afresh each frame where there is a choice.

The out folder gets each scene's log, both pictures, a difference picture,
and report.html with them side by side. The exit code is 0 when every scene
passes, 1 when one fails, 2 when one couldn't be captured or rendered.

Needs Python 3 with Pillow, the game built from your own disc, and a Dolphin
build. The tool makes a temporary Dolphin profile for each render, taking the
graphics preferences from --dolphin-user before applying the settings required
for the comparison (Vulkan, frame dumps and the copy filter).
Nothing here is run by CI: it needs the disc.
"""
import argparse
from contextlib import contextmanager
import html
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from urllib.parse import quote

from PIL import Image, ImageChops

HERE = Path(__file__).resolve().parent


def stop(proc):
    if proc.poll() is None:
        try:
            proc.terminate()
        except ProcessLookupError:
            return
        try:
            proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=2)


CARD_FOLDERS = ("card-a", "card-b")  # the memory cards in the user folder (mkdd/src/card.cpp)


@contextmanager
def staged_log(destination):
    with tempfile.TemporaryDirectory(prefix=".picture-log-", dir=destination.parent) as stage:
        path = Path(stage) / destination.name
        try:
            with path.open("wb") as log:
                yield log
        finally:
            if path.exists():
                path.replace(destination)


def completed_index(path):
    try:
        with path.open("rb") as source:
            size = source.seek(0, os.SEEK_END)
            source.seek(max(0, size - 128))
            tail = source.read()
    except FileNotFoundError:
        return False
    lines = tail.splitlines()
    return tail.endswith(b"\n") and bool(lines) and re.fullmatch(rb"xfb (?:0x)?[0-9a-fA-F]+(?: [^\r\n]+)?", lines[-1]) is not None


def capture(scene, args, out):
    """Run the game until it has written the scene's log."""
    dff = out / f"{scene['name']}.dff"
    prims = out / f"{scene['name']}.dff.prims"  # written after the log, so the log is whole by then
    with tempfile.TemporaryDirectory(prefix="picture_check_save_") as temporary, \
            tempfile.TemporaryDirectory(prefix=".picture-capture-", dir=out) as stage:
        save = Path(temporary)
        staged = Path(stage) / dff.name
        staged_index = Path(stage) / prims.name
        if scene.get("needs_save"):
            # This game's saves are its memory cards: card-a, and card-b when one is in (mkdd/src/card.cpp).
            for card in CARD_FOLDERS:
                if (Path(args.save) / card).is_dir():
                    shutil.copytree(Path(args.save) / card, save / card)
            ini = Path(args.save) / "mkdd.ini"
            if ini.exists():
                shutil.copyfile(ini, save / "mkdd.ini")
        env = {key: value for key, value in os.environ.items() if not key.startswith("MKDD_")}
        env.update(scene.get("env", {}))
        env.update({"MKDD_SAVE_DIR": str(save), "MKDD_DFF": f"{staged.resolve()}@{scene['seconds']}"})
        log_path = out / f"{scene['name']}.game.log"
        with staged_log(log_path) as log:
            try:
                proc = subprocess.Popen([args.game, "--headless", args.disc], env=env, stdout=log,
                                        stderr=subprocess.STDOUT)
            except OSError as error:
                return None, f"could not start the game: {error}"
            deadline = time.monotonic() + args.timeout
            try:
                while time.monotonic() < deadline:
                    exit_code = proc.poll()
                    if staged.is_file() and staged.stat().st_size > 0 and completed_index(staged_index):
                        break
                    if exit_code is not None:
                        return None, f"the game stopped (exit {exit_code}) before capturing; see {log_path.name}"
                    time.sleep(max(0, min(0.5, deadline - time.monotonic())))
                else:
                    return None, f"no capture within {args.timeout} s; see {log_path.name}"
            finally:
                stop(proc)
        try:
            publish_pair(staged_index, prims, staged, dff)
        except OSError as error:
            return None, f"could not publish the capture: {error}"
        return dff, None


def publish_pair(first, first_output, second, second_output):
    """Publish two staged files, restoring the first output if the second cannot be replaced."""
    previous = first.parent / "previous-output"
    if first_output.exists() or first_output.is_symlink():
        shutil.copy2(first_output, previous, follow_symlinks=False)
    first.replace(first_output)
    try:
        second.replace(second_output)
    except OSError:
        if previous.exists() or previous.is_symlink():
            previous.replace(first_output)
        else:
            first_output.unlink()
        raise


def publish_picture(staged, output, image_format):
    with Image.open(staged, formats=[image_format]) as decoded:
        decoded.load()
    staged.replace(output)


def render_ours(dff, args, out, name, true_colour):
    """Our renderer's picture of the log, at the console's resolution."""
    ppm = out / f"{name}.ours.ppm"
    env = {key: value for key, value in os.environ.items() if not key.startswith("MKDD_")}
    if true_colour:
        env["MKDD_TRUE_COLOR"] = "1"
    log_path = out / f"{name}.ours.log"
    with tempfile.TemporaryDirectory(prefix=".picture-", dir=out) as temporary, staged_log(log_path) as log:
        staged = Path(temporary) / ppm.name
        try:
            code = subprocess.run([args.game, "--render-dff", str(dff), str(staged), "1"], env=env, stdout=log,
                                  stderr=subprocess.STDOUT, timeout=args.timeout).returncode
        except subprocess.TimeoutExpired:
            return None, f"our renderer took over {args.timeout} s; see {log_path.name}"
        except OSError as error:
            return None, f"could not start our renderer: {error}"
        if code != 0:
            return None, f"our renderer stopped (exit {code}); see {log_path.name}"
        try:
            publish_picture(staged, ppm, "PPM")
        except (OSError, ValueError, Image.DecompressionBombError) as error:
            return None, f"our renderer did not publish a readable picture: {error}; see {log_path.name}"
        return ppm, None


def set_ini(path, values):
    """Set keys in a Dolphin .ini file ({section: {key: value}}), keeping the rest of it."""
    lines = path.read_text(encoding="utf-8-sig").splitlines() if path.exists() else []
    for section, keys in values.items():
        starts = [i for i, line in enumerate(lines) if line.strip() == f"[{section}]"]
        if not starts:
            lines.append(f"[{section}]")
            starts = [len(lines) - 1]
        for start in reversed(starts):
            end = next((i for i in range(start + 1, len(lines)) if re.fullmatch(r"\[[^\[\]]+\]", lines[i].strip())), len(lines))
            for key, value in keys.items():
                matches = [i for i in range(start + 1, end) if lines[i].partition("=")[0].strip() == key]
                if not matches:
                    lines.insert(end, f"{key} = {value}")
                    end += 1
                else:
                    for index in matches:
                        lines[index] = f"{key} = {value}"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def render_dolphin(dff, args, out, name, true_colour):
    """Dolphin's picture of the log: its first frame dump."""
    with tempfile.TemporaryDirectory(prefix="picture_check_dolphin_") as temporary:
        user = Path(temporary)
        config = user / "Config"
        config.mkdir()
        source = Path(args.dolphin_user) / "Config" / "GFX.ini"
        gfx = config / "GFX.ini"
        if source.is_file():
            shutil.copyfile(source, gfx)
        set_ini(config / "Dolphin.ini", {"Core": {"GFXBackend": "Vulkan"},
                                         "Interface": {"UsePanicHandlers": "False"},
                                         "Movie": {"DumpFrames": "True", "DumpFramesSilent": "True"}})
        set_ini(gfx, {
            "Settings": {"DumpFramesAsImages": "True", "InternalResolution": "1",
                         "FrameDumpsResolutionType": "2"},  # the picture as drawn, not as shown
            "Enhancements": {"ForceTrueColor": "True" if true_colour else "False",
                             "DisableCopyFilter": "False"},
            "Hacks": {"ImmediateXFBEnable": "True"}})  # a frame for each copy to the screen
        frames = user / "Dump" / "Frames"
        frames.mkdir(parents=True)
        first = frames / "framedump_1.png"
        png = out / f"{name}.dolphin.png"
        log_path = out / f"{name}.dolphin.log"
        with staged_log(log_path) as log, \
                tempfile.TemporaryDirectory(prefix=".picture-", dir=out) as staging:
            staged = Path(staging) / png.name
            try:
                proc = subprocess.Popen([args.dolphin, "-u", str(user), "-p", "headless", "-e", str(dff)],
                                        stdout=log, stderr=subprocess.STDOUT)
            except OSError as error:
                return None, f"could not start Dolphin: {error}"
            deadline = time.monotonic() + args.timeout
            unreadable = None
            try:
                while time.monotonic() < deadline:
                    exit_code = proc.poll()
                    if first.is_file():
                        try:
                            shutil.copyfile(first, staged)
                            # A live writer can leave readable pixels before finishing the PNG.
                            with Image.open(staged, formats=["PNG"]) as decoded:
                                decoded.verify()
                        except (OSError, ValueError, SyntaxError, Image.DecompressionBombError) as error:
                            unreadable = error
                        else:
                            try:
                                publish_picture(staged, png, "PNG")
                            except (OSError, ValueError, Image.DecompressionBombError) as error:
                                return None, f"Dolphin did not publish a readable picture: {error}; see {log_path.name}"
                            return png, None
                    if exit_code is not None:
                        if unreadable is not None:
                            return None, f"Dolphin did not publish a readable picture: {unreadable}; see {log_path.name}"
                        return None, f"Dolphin stopped (exit {exit_code}) without a frame; see {log_path.name}"
                    time.sleep(max(0, min(0.5, deadline - time.monotonic())))
                if unreadable is not None:
                    return None, f"no readable picture from Dolphin within {args.timeout} s ({unreadable}); see {log_path.name}"
                return None, f"no frame from Dolphin within {args.timeout} s; see {log_path.name}"
            finally:
                stop(proc)


def compare(ours_path, theirs_path, out, name):
    """The shares of pixels (percent) equal, more than 8 off and more than 48 off in any channel."""
    try:
        with Image.open(ours_path) as first, Image.open(theirs_path) as second:
            ours, theirs = first.convert("RGB"), second.convert("RGB")
    except (OSError, Image.DecompressionBombError) as error:
        return None, f"could not read the comparison pictures: {error}"
    if ours.size != theirs.size:
        return None, f"the pictures' sizes differ: ours {ours.size[0]}x{ours.size[1]}, Dolphin's {theirs.size[0]}x{theirs.size[1]}"
    diff = ImageChops.difference(ours, theirs)
    worst = ImageChops.lighter(ImageChops.lighter(diff.getchannel(0), diff.getchannel(1)), diff.getchannel(2))
    hist, n = worst.histogram(), ours.size[0] * ours.size[1]
    try:
        with tempfile.TemporaryDirectory(prefix=".picture-comparison-", dir=out) as temporary:
            ours_output, diff_output = out / f"{name}.ours.png", out / f"{name}.diff.png"
            staged_ours, staged_diff = Path(temporary) / ours_output.name, Path(temporary) / diff_output.name
            ours.save(staged_ours)
            diff.point(lambda v: min(255, v * 16)).save(staged_diff)
            publish_pair(staged_ours, ours_output, staged_diff, diff_output)
    except OSError as error:
        return None, f"could not save the comparison pictures: {error}"
    return (hist[0] / n * 100, sum(hist[9:]) / n * 100, sum(hist[49:]) / n * 100), None


def select_scenes(scenes, only, slow, save):
    if not isinstance(scenes, list) or any(not isinstance(scene, dict) for scene in scenes):
        raise ValueError("picture scenes must be a list of objects")
    names = [scene.get("name") for scene in scenes]
    if any(not isinstance(name, str) or not name.strip() for name in names):
        raise ValueError("picture scene names must be nonempty strings")
    for scene in scenes:
        for flag in ("slow", "needs_save"):
            if flag in scene and not isinstance(scene[flag], bool):
                raise ValueError(f"{scene['name']}: {flag} must be a boolean")
    # The names become file stems for captures, logs, and pictures, also on Windows.
    reserved = {"CON", "PRN", "AUX", "NUL", *(f"{prefix}{i}" for prefix in ("COM", "LPT") for i in range(1, 10))}
    reserved.update(f"{prefix}{i}" for prefix in ("COM", "LPT") for i in "¹²³")
    for name in names:
        if (name.endswith((" ", ".")) or any(ord(ch) < 32 or ch in '/\\:*?"<>|' for ch in name)
                or name.split(".", 1)[0].rstrip().upper() in reserved):
            raise ValueError(f"picture scene name is not a file name: {name!r}")
    if len({name.casefold() for name in names}) != len(names):
        raise ValueError("picture scene names must be distinct, including case")
    if only is not None:
        wanted = {name.strip() for name in only.split(",") if name.strip()}
        unknown = sorted(wanted - set(names))
        if unknown:
            raise ValueError("unknown picture scenes: " + ", ".join(unknown))
        scenes = [scene for scene in scenes if scene["name"] in wanted]
    elif not slow:
        scenes = [scene for scene in scenes if not scene.get("slow")]
    if not scenes:
        raise ValueError("no picture scenes selected")
    has_save = save and any((Path(save) / card).is_dir() for card in CARD_FOLDERS)
    skipped = [scene for scene in scenes if scene.get("needs_save") and not has_save]
    if len(skipped) == len(scenes) or (only is not None and skipped):
        names = ", ".join(scene["name"] for scene in skipped)
        raise ValueError(f"picture scenes require --save with a user profile: {names}")
    return [scene for scene in scenes if scene not in skipped], skipped


def check_scene_settings(scene):
    for field in ("seconds", "max_over8", "max_over48"):
        value = scene.get(field)
        if (isinstance(value, bool) or not isinstance(value, (int, float))
                or (isinstance(value, float) and not math.isfinite(value))
                or value < 0 or (field != "seconds" and value > 100)):
            raise ValueError(f"{scene['name']}: invalid {field}")
    env = scene.get("env", {})
    if not isinstance(env, dict) or any(not isinstance(key, str) or not key or "=" in key or "\0" in key
                                        or not isinstance(value, str) or "\0" in value for key, value in env.items()):
        raise ValueError(f"{scene['name']}: env must map environment names to text")


def pictures_html(name):
    filename = quote(name, safe="")
    return (f'<img src="{filename}.ours.png" title="ours"><img src="{filename}.dolphin.png" title="Dolphin">'
            f'<img src="{filename}.diff.png" title="difference x16">')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--game", help="the mkdd executable")
    ap.add_argument("--disc", help="the extracted disc's folder (sys/, files/)")
    ap.add_argument("--dolphin", help="dolphin-emu-nogui")
    ap.add_argument("--dolphin-user", help="a Dolphin user folder to copy graphics preferences from")
    ap.add_argument("--out", default="picture-check", help="where the pictures and report go")
    ap.add_argument("--save", help="a user folder with a save (its card-a/ and card-b/ are copied for scenes that need one)")
    ap.add_argument("--scenes", default=str(HERE / "picture_scenes.json"))
    ap.add_argument("--only", help="comma-separated scene names")
    ap.add_argument("--slow", action="store_true", help="include scenes marked slow")
    ap.add_argument("--colour", choices=("console", "true", "both"), default="both",
                    help="the console's 18-bit colour, true colour, or each in turn")
    ap.add_argument("--timeout", type=int, default=900, help="seconds for each capture and each render")
    ap.add_argument("--list", action="store_true", help="print the selected scenes and exit before running a renderer")
    args = ap.parse_args()
    if not args.list and not all((args.game, args.disc, args.dolphin, args.dolphin_user)):
        ap.error("--game, --disc, --dolphin and --dolphin-user are required to render scenes")
    if args.timeout <= 0:
        ap.error("--timeout must be positive")
    try:
        configured = json.loads(Path(args.scenes).read_text(encoding="utf-8-sig"))["scenes"]
        scenes, skipped = select_scenes(configured, args.only, args.slow, args.save)
        for scene in scenes:
            check_scene_settings(scene)
    except (OSError, KeyError, TypeError, ValueError) as error:
        ap.error(str(error))
    for scene in skipped:
        print(f"{scene['name']}: skipped (needs --save, a user folder with a profile)")
    if args.list:
        for scene in scenes:
            print(f"{scene['name']}\t{scene['seconds']} s")
        return 0
    try:
        out = Path(args.out).resolve()
        out.mkdir(parents=True, exist_ok=True)
    except OSError as error:
        ap.error(f"could not prepare the picture output folder: {error}")
    modes = {"console": [False], "true": [True], "both": [False, True]}[args.colour]
    results, worst_code = [], 0
    for s in scenes:
        print(f"{s['name']}: capturing at {s['seconds']} s of game time...", flush=True)
        try:
            dff, why = capture(s, args, out)
        except OSError as error:
            dff, why = None, f"could not prepare the capture: {error}"
        if dff is None:
            results.append((s, s["name"], None, why)); worst_code = 2
            print(f"  {s['name']}: {why}")
            continue
        for true_colour in modes:
            name = f"{s['name']}.{'true' if true_colour else 'console'}"
            try:
                ours, why = render_ours(dff, args, out, name, true_colour)
                theirs, why2 = (None, None) if ours is None else render_dolphin(dff, args, out, name, true_colour)
            except (OSError, UnicodeError) as error:
                theirs, why, why2 = None, f"could not prepare the renderer: {error}", None
            nums, why3 = (None, None) if theirs is None else compare(ours, theirs, out, name)
            if nums is None:
                why = why or why2 or why3
                results.append((s, name, None, why)); worst_code = 2
                print(f"  {name}: {why}")
                continue
            equal, over8, over48 = nums
            ok = over8 <= s["max_over8"] and over48 <= s["max_over48"]
            results.append((s, name, nums, None if ok else "over the limits"))
            if not ok:
                worst_code = max(worst_code, 1)
            print(f"  {name}: {'ok' if ok else 'FAIL'}: {equal:.2f}% of pixels equal, {over8:.3f}% more than 8 off "
                  f"(at most {s['max_over8']}), {over48:.3f}% more than 48 off (at most {s['max_over48']})", flush=True)
    rows = []
    for s, name, nums, why in results:
        n = html.escape(name)
        verdict = "ok" if why is None else html.escape(why)
        text = "" if nums is None else (f"{nums[0]:.2f}% equal, {nums[1]:.3f}% more than 8 off (≤ {s['max_over8']}), "
                                        f"{nums[2]:.3f}% more than 48 off (≤ {s['max_over48']})")
        imgs = "" if nums is None else pictures_html(name)
        rows.append(f"<h2>{n}: {verdict}</h2><p>{text}</p><p>{imgs}</p>")
    report = out / "report.html"
    summary = out / "report.json"
    try:
        with tempfile.TemporaryDirectory(dir=out) as staging:
            staged_report = Path(staging) / report.name
            staged_summary = Path(staging) / summary.name
            staged_report.write_text(encoding="utf-8", data=(
                "<!DOCTYPE html><meta charset=utf-8><title>Picture check</title>"
                "<style>body{font-family:sans-serif;background:#222;color:#eee}img{width:32%;margin:2px}</style>"
                "<h1>Ours, Dolphin's, and the difference (x16)</h1>" + "".join(rows)
            ))
            staged_summary.write_text(json.dumps({"exit_code": worst_code, "scenes": [
                {"name": name, "equal_percent": nums[0] if nums else None, "over8_percent": nums[1] if nums else None,
                 "over48_percent": nums[2] if nums else None, "problem": why}
                for _, name, nums, why in results]}, indent=2) + "\n", encoding="utf-8")
            publish_pair(staged_report, report, staged_summary, summary)
    except OSError as error:
        print(f"could not publish the picture report {report}: {error}", file=sys.stderr)
        return 2
    print(f"report: {report}")
    return worst_code


if __name__ == "__main__":
    sys.exit(main())
