"""Stage and publish the output files of analysis tools."""
import os
from pathlib import Path
import shutil
import tempfile


def check_output_paths(outputs, inputs):
    reserved = [Path(path) for path in inputs if path]
    for path in outputs:
        if not path:
            continue
        target = Path(path)
        for source in reserved:
            if target.resolve() == source.resolve() or (target.exists() and source.exists() and target.samefile(source)):
                raise ValueError(f"{target}: output overlaps {source}")
        reserved.append(target)


def publish_outputs(targets):
    for path, _ in targets:
        if path.is_symlink() or (path.exists() and not path.is_file()):
            raise ValueError(f"{path}: output must be a regular file")
    staged = []
    backups = {}
    published = []
    try:
        for path, text in targets:
            path.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=path.parent, prefix=path.name + ".", suffix=".tmp",
                                             encoding="utf-8", newline="\n", mode="w", delete=False) as file:
                staged.append((Path(file.name), path))
                file.write(text)
                file.flush()
                os.fsync(file.fileno())
            if path.exists():
                with tempfile.NamedTemporaryFile(dir=path.parent, prefix=path.name + ".", suffix=".backup",
                                                 delete=False) as file:
                    backups[path] = Path(file.name)
                shutil.copy2(path, backups[path])
                shutil.copymode(path, staged[-1][0])
        for temporary, path in staged:
            temporary.replace(path)
            published.append(path)
    except OSError as error:
        rollback_errors = []
        for path in reversed(published):
            backup = backups.get(path)
            try:
                if backup:
                    backup.replace(path)
                else:
                    path.unlink()
            except OSError as rollback_error:
                rollback_errors.append(f"{path}: {rollback_error}")
                if backup:
                    rollback_errors.append(f"previous output is preserved at {backup}")
                    del backups[path]
        if rollback_errors:
            raise OSError(f"{error}. Could not roll back: {', '.join(rollback_errors)}") from error
        raise
    finally:
        for temporary, _ in staged:
            temporary.unlink(missing_ok=True)
        for backup in backups.values():
            backup.unlink(missing_ok=True)
