#!/usr/bin/env python3
"""Build a personal APK from an Android kit, desktop kit, and player's disc."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


def run(args, **kwargs):
    print("Running:", args[0], flush=True)
    subprocess.run([str(a) for a in args], check=True, **kwargs)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("disc", type=Path, help="your USA GM4E01 revision 0 .iso/.gcm/.ciso")
    p.add_argument("--tools", required=True, type=Path, help="kit/ from the matching desktop download")
    p.add_argument("--work", required=True, type=Path, help="a new, writable folder for the Android project")
    p.add_argument("--jobs", type=int, default=2, help="parallel compiles (about 2.4 GB RAM each; default 2)")
    p.add_argument("--ndk", type=Path, help="optional standalone NDK r29 folder (otherwise SDK Manager's NDK)")
    a = p.parse_args()
    kit = Path(__file__).resolve().parent
    tools, disc, work = a.tools.resolve(), a.disc.resolve(), a.work.resolve()
    if not disc.is_file() or disc.suffix.lower() not in (".iso", ".gcm", ".ciso"):
        p.error("choose your disc image (.iso, .gcm or .ciso)")
    if a.jobs < 1:
        p.error("--jobs must be at least 1")
    if work.exists():
        p.error("--work must be a new folder, so an existing project is never overwritten")
    suffix = ".exe" if os.name == "nt" else ""
    executables = [tools / (n + suffix) for n in ("qilin", "qilin-disc", "qilin-dsp")]
    if any(not x.is_file() for x in executables):
        p.error("--tools must contain qilin, qilin-disc and qilin-dsp from the desktop kit")
    if (tools / "VERSION").read_text().strip() != (kit / "VERSION").read_text().strip():
        p.error("the desktop and Android kits must have the same version")
    # Validate the supported build before lifting or compiling anything.
    identified = subprocess.run([str(executables[0]), "identify", str(disc), "--json", "--build", "Mario Kart: Double Dash!! (USA)"],
                                capture_output=True, text=True, encoding="utf-8")
    result = json.loads(identified.stdout)
    if identified.returncode != 0 or not result.get("ok"):
        p.error(result.get("message", "this is not the supported disc"))
    shutil.copytree(kit, work)
    generated = work / "generated"
    generated.mkdir()
    dol = work / "main.dol"
    run([executables[1], "dol", disc, dol])
    run([executables[0], "lift", dol, "-o", generated, "--plan", work / "plan.tsv", "--files", "32"])
    run([executables[2], "lift", dol, "-o", generated / "dsp_ucode.cpp"])
    env = os.environ.copy()
    env["CMAKE_BUILD_PARALLEL_LEVEL"] = str(a.jobs)
    gradle = work / ("gradlew.bat" if os.name == "nt" else "gradlew")
    if os.name != "nt":
        gradle.chmod(0o755)
    version = (work / "VERSION").read_text().strip()
    command = [gradle, "--no-daemon", "--max-workers", str(a.jobs), "-PqilinVersion=" + version]
    if a.ndk:
        command.append("-PqilinNdk=" + str(a.ndk.resolve()))
    run(command + ["assembleDebug"], cwd=work, env=env)
    apk = work / "app/build/outputs/apk/debug/app-debug.apk"
    if not apk.is_file():
        raise RuntimeError("Gradle returned successfully but did not produce the APK")
    print(f"\nYour personal APK: {apk}\nInstall it on your device, then import the same disc image in the app.")
    print("Keep the APK and generated sources private: they contain code from your disc.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError, RuntimeError) as e:
        sys.exit(str(e))
