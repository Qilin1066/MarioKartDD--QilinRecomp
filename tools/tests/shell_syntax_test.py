"""Parse every shell script in the repository with sh -n and bash -n.

The scripts run as /bin/sh (dash, or bash in POSIX mode) when started
directly, and as bash when a player types `bash tools/<script>.sh`: bash
reads a quote inside ${...} as opening one even within double quotes, which
once broke a build script under bash only (Simpsons Road Rage's). A script
whose first line names bash is read by bash alone (dash would refuse what
bash allows it). Files shared with the other ports (tools/shared/manifest.json,
where there is one) are checked in their master's repository, not here.
Skipped (exit 77) when no available shell can read any of the scripts.
"""
import json
import pathlib
import shutil
import subprocess
import sys

root = pathlib.Path(__file__).resolve().parents[2]


def shared_paths():
    manifest = root / "tools" / "shared" / "manifest.json"
    if not manifest.is_file():
        return []
    groups = json.loads(manifest.read_text(encoding="utf-8")).get("groups", {})
    return [p for group in groups.values() for p in group.get("paths", [])]


def listed_scripts():
    # The scripts git knows (no build folders' copies); where git can't say
    # (a source archive), the ones under tools/ and at the top.
    try:
        out = subprocess.run(["git", "-C", str(root), "ls-files", "-z", "--", "*.sh"],
                             capture_output=True, timeout=60, check=True).stdout
        names = [n for n in out.decode("utf-8").split("\0") if n]
        if names:
            return names
    except (OSError, subprocess.SubprocessError):
        pass
    found = list(root.glob("*.sh")) + list(root.glob("tools/**/*.sh"))
    return [p.relative_to(root).as_posix() for p in found]


def candidates(shell):
    yield shutil.which(shell)
    # On Windows, Git's own sh and bash (Git\usr\bin), found from git.exe
    # (Git\cmd or Git\bin) when they aren't on PATH, as from a PowerShell.
    git = shutil.which("git")
    if git:
        top = pathlib.Path(git).resolve().parent.parent
        yield str(top / "usr" / "bin" / f"{shell}.exe")


def find_shell(shell):
    for path in candidates(shell):
        # (Windows' System32\bash.exe is WSL's launcher, which fails without WSL.)
        if not path or not pathlib.Path(path).is_file():
            continue
        try:
            if subprocess.run([path, "-c", "true"], capture_output=True, timeout=60).returncode == 0:
                return path
        except (OSError, subprocess.TimeoutExpired):
            continue
    return None


def main():
    shared = shared_paths()
    scripts = sorted(
        name for name in listed_scripts()
        if not name.startswith("third_party/") and (root / name).is_file()
        and not any(name == p or (p.endswith("/") and name.startswith(p)) for p in shared))

    shells = {}
    for shell in ("sh", "bash"):
        path = find_shell(shell)
        if path:
            shells[shell] = path
    failed = []
    checked = 0
    for name in scripts:
        with open(root / name, "rb") as f:
            first = f.readline()
        readers = ["bash"] if first.startswith(b"#!") and b"bash" in first else ["sh", "bash"]
        readers = [shell for shell in readers if shell in shells]
        if not readers:
            continue
        checked += 1
        for shell in readers:
            result = subprocess.run([shells[shell], "-n", (root / name).as_posix()],
                                    capture_output=True, text=True, timeout=30)
            if result.returncode != 0:
                failed.append(f"{name} ({shell}): {result.stderr.strip()}")
    for line in failed:
        print(line)
    if not checked:
        print("no scripts could be parsed by an available shell: skipped")
        return 77
    print(f"{checked}/{len(scripts)} scripts, {len(shells)} available shells: {'failed' if failed else 'parsed'}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
