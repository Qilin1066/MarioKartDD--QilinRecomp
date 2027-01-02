#!/usr/bin/env python3
"""Publish two staged release artifacts and restore the first if the second fails."""
import os
from pathlib import Path
import stat
import sys


def exists(path):
    return path.exists() or path.is_symlink()


def same_file(path, original):
    try:
        return os.path.samestat(path.lstat(), original)
    except OSError:
        return False


def main():
    if len(sys.argv) != 6:
        sys.exit("Usage: publish-pair.py <new-first> <first> <new-second> <second> <backup>")
    new_first, first, new_second, second, backup = map(Path, sys.argv[1:])
    paths = new_first, first, new_second, second, backup
    if len({os.path.normcase(str(path.resolve())) for path in paths}) != len(paths):
        sys.exit("Release staging, destinations and backup must use distinct paths.")
    if exists(backup):
        sys.exit(f"An existing release backup must be resolved first: {backup}")
    staged = {}
    for artifact in (new_first, new_second):
        try:
            info = artifact.lstat()
        except FileNotFoundError:
            sys.exit(f"Missing staged release artifact: {artifact}")
        if not stat.S_ISREG(info.st_mode) or not info.st_size:
            sys.exit(f"Empty or invalid staged release artifact: {artifact}")
        staged[artifact] = info
    if os.path.samestat(staged[new_first], staged[new_second]):
        sys.exit("The staged artifacts are two names for the same file.")

    for source, destination in ((new_first, first), (new_second, second)):
        if exists(destination):
            info = destination.lstat()
            if not stat.S_ISREG(info.st_mode):
                sys.exit(f"Release destination is not a regular file: {destination}")
            if any(os.path.samestat(info, original) for original in staged.values()):
                sys.exit(f"Release destination aliases a staged artifact: {destination}")
        if staged[source].st_dev != destination.parent.stat().st_dev:
            sys.exit(f"Stage {source} on the release destination's filesystem before publishing.")
    if first.parent.stat().st_dev != backup.parent.stat().st_dev:
        sys.exit("The release backup must be on the first destination's filesystem.")

    try:
        if exists(first):
            first.replace(backup)
        new_first.replace(first)
        new_second.replace(second)
    except (OSError, KeyboardInterrupt) as error:
        if not same_file(second, staged[new_second]):
            try:
                first_is_new = same_file(first, staged[new_first])
                if exists(backup):
                    if exists(first) and not first_is_new:
                        raise OSError("The first release destination changed during publication.")
                    backup.replace(first)
                elif first_is_new:
                    first.unlink()
            except OSError as recovery_error:
                print(f"Could not restore the first release artifact: {recovery_error}", file=sys.stderr)
            sys.exit(f"Could not publish both release artifacts: {error}")

    try:
        backup.unlink(missing_ok=True)
    except OSError as error:
        print(f"Both release artifacts were published, but the previous copy remains at {backup}: {error}", file=sys.stderr)


if __name__ == "__main__":
    main()
