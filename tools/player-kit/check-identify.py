#!/usr/bin/env python3
"""Check the packaged recompiler's response to an unreadable disc."""
import json
from pathlib import Path
import sys


def main():
    if len(sys.argv) != 3:
        sys.exit("Usage: check-identify.py <exit-status> <stdout.json>")
    status, output = sys.argv[1:]
    if status != "2":
        sys.exit(f"qilin identify exited {status}, expected 2 for an unreadable disc.")
    try:
        result = json.loads(Path(output).read_text(encoding="utf-8"))
    except (ValueError, OSError) as error:
        sys.exit(f"qilin identify did not return one JSON object: {error}")
    if (not isinstance(result, dict) or result.get("ok") is not False or
            result.get("checked") is not False or
            any(not isinstance(result.get(key), str) for key in ("title", "id", "version", "message")) or
            not result["message"].strip()):
        sys.exit("qilin identify did not return the expected unreadable-disc response.")


if __name__ == "__main__":
    main()
