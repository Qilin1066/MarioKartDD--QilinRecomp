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
import html
import json
import math
import os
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
        proc.terminate()
        try:
            proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=2)


CARD_FOLDERS = ("card-a", "card-b")  # the memory cards in the user folder (mkdd/src/card.cpp)


def completed_index(path):
    try:
        with path.open("rb") as source:
            size = source.seek(0, os.SEEK_END)
            source.seek(max(0, size - 128))
            tail = source.read()
    except FileNotFoundError:
        return False
    return tail.endswith(b"\n") and tail.splitlines()[-1].startswith(b"xfb ")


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
        env = dict(os.environ)
        env.update(scene.get("env", {}))
        env.update({"MKDD_SAVE_DIR": str(save), "MKDD_DFF": f"{staged.resolve()}@{scene['seconds']}"})
        with (out / f"{scene['name']}.game.log").open("w") as log:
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
                        return None, f"the game stopped (exit {exit_code}) before capturing; see {log.name}"
                    time.sleep(max(0, min(0.5, deadline - time.monotonic())))
                else:
                    return None, f"no capture within {args.timeout} s; see {log.name}"
            finally:
                stop(proc)
        previous_index = Path(stage) / "previous.prims"
        try:
            if prims.exists() or prims.is_symlink():
                shutil.copy2(prims, previous_index, follow_symlinks=False)
            staged_index.replace(prims)
            try:
                staged.replace(dff)
            except OSError:
                if previous_index.exists() or previous_index.is_symlink():
                    previous_index.replace(prims)
                else:
                    prims.unlink()
                raise
        except OSError as error:
            return None, f"could not publish the capture: {error}"
        return dff, None


def publish_picture(staged, output, image_format):
    with Image.open(staged, formats=[image_format]) as decoded:
        decoded.load()
    staged.replace(output)


def render_ours(dff, args, out, name, true_colour):
    """Our renderer's picture of the log, at the console's resolution."""
    ppm = out / f"{name}.ours.ppm"
    env = dict(os.environ)
    env.pop("MKDD_TRUE_COLOR", None)
    env.pop("MKDD_SCALE", None)
    if true_colour:
        env["MKDD_TRUE_COLOR"] = "1"
    with tempfile.TemporaryDirectory(prefix=".picture-", dir=out) as temporary, (out / f"{name}.ours.log").open("w") as log:
        staged = Path(temporary) / ppm.name
        try:
            code = subprocess.run([args.game, "--render-dff", str(dff), str(staged), "1"], env=env, stdout=log,
                                  stderr=subprocess.STDOUT, timeout=args.timeout).returncode
        except subprocess.TimeoutExpired:
            return None, f"our renderer took over {args.timeout} s; see {log.name}"
        except OSError as error:
            return None, f"could not start our renderer: {error}"
        if code != 0:
            return None, f"our renderer stopped (exit {code}); see {log.name}"
        try:
            publish_picture(staged, ppm, "PPM")
        except (OSError, ValueError, Image.DecompressionBombError) as error:
            return None, f"our renderer did not publish a readable picture: {error}; see {log.name}"
        return ppm, None


def set_ini(path, values):
    """Set keys in a Dolphin .ini file ({section: {key: value}}), keeping the rest of it."""
    lines = path.read_text(encoding="utf-8-sig").splitlines() if path.exists() else []
    for section, keys in values.items():
        start = next((i for i, l in enumerate(lines) if l.strip() == f"[{section}]"), None)
        if start is None:
            lines.append(f"[{section}]")
            start = len(lines) - 1
        end = next((i for i in range(start + 1, len(lines)) if lines[i].strip().startswith("[")), len(lines))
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
        with (out / f"{name}.dolphin.log").open("w") as log:
            try:
                proc = subprocess.Popen([args.dolphin, "-u", str(user), "-p", "headless", "-e", str(dff)],
                                        stdout=log, stderr=subprocess.STDOUT)
            except OSError as error:
                return None, f"could not start Dolphin: {error}"
            deadline = time.monotonic() + args.timeout
            try:
                while time.monotonic() < deadline:
                    exit_code = proc.poll()
                    if first.is_file() and (exit_code == 0 or (frames / "framedump_2.png").is_file()):
                        png = out / f"{name}.dolphin.png"
                        with tempfile.TemporaryDirectory(prefix=".picture-", dir=out) as temporary:
                            staged = Path(temporary) / png.name
                            try:
                                shutil.copyfile(first, staged)
                                publish_picture(staged, png, "PNG")
                            except (OSError, ValueError, Image.DecompressionBombError) as error:
                                return None, f"Dolphin did not publish a readable picture: {error}; see {log.name}"
                        return png, None
                    if exit_code is not None:
                        return None, f"Dolphin stopped (exit {exit_code}) without a frame; see {log.name}"
                    time.sleep(max(0, min(0.5, deadline - time.monotonic())))
                return None, f"no frame from Dolphin within {args.timeout} s; see {log.name}"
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
        ours.save(out / f"{name}.ours.png")
        diff.point(lambda v: min(255, v * 16)).save(out / f"{name}.diff.png")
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
    for name in names:
        if (name.endswith((" ", ".")) or any(ord(ch) < 32 or ch in '/\\:*?"<>|' for ch in name)
                or name.split(".", 1)[0].upper() in reserved):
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
    has_save = save and (Path(save) / CARD_FOLDERS[0]).is_dir()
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
    ap.add_argument("--game", required=True, help="the mkdd executable")
    ap.add_argument("--disc", required=True, help="the extracted disc's folder (sys/, files/)")
    ap.add_argument("--dolphin", required=True, help="dolphin-emu-nogui")
    ap.add_argument("--dolphin-user", required=True, help="a Dolphin user folder to copy graphics preferences from")
    ap.add_argument("--out", default="picture-check", help="where the pictures and report go")
    ap.add_argument("--save", help="a user folder with a save (its card-a/ and card-b/ are copied for scenes that need one)")
    ap.add_argument("--scenes", default=str(HERE / "picture_scenes.json"))
    ap.add_argument("--only", help="comma-separated scene names")
    ap.add_argument("--slow", action="store_true", help="include scenes marked slow")
    ap.add_argument("--colour", choices=("console", "true", "both"), default="both",
                    help="the console's 18-bit colour, true colour, or each in turn")
    ap.add_argument("--timeout", type=int, default=900, help="seconds for each capture and each render")
    args = ap.parse_args()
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
    (out / "report.html").write_text(encoding="utf-8", data="<!DOCTYPE html><meta charset=utf-8><title>Picture check</title>"
                                     "<style>body{font-family:sans-serif;background:#222;color:#eee}img{width:32%;margin:2px}</style>"
                                     "<h1>Ours, Dolphin's, and the difference (x16)</h1>" + "".join(rows))
    print(f"report: {out / 'report.html'}")
    return worst_code


if __name__ == "__main__":
    sys.exit(main())
