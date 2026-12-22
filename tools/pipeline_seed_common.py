"""Make a checked C++ pipeline seed from one or more renderer journals."""
import argparse
from pathlib import Path
import re
import struct
import sys

from shader_build_common import write_generated

GX_HEADER = struct.Struct("<8sII")
RR7_HEADER = struct.Struct("<8sIIQ")
RR7_KEY_BYTES = 64
# The stored gx::PipelineKey fields, with the limits enforced by queue_remembered().
GX_KEY_FIELDS = (
    ("topology", 2), ("blend", 1), ("source blend factor", 18), ("destination blend factor", 18),
    ("source alpha blend factor", 18), ("destination alpha blend factor", 18), ("blend operation", 4),
    ("alpha blend operation", 4), ("write mask", 15), ("logic operation", 16), ("depth output", 2),
    ("vertex layout", 2), ("clipping flag", 1),
)


def fnv64(data):
    value = 0xCBF29CE484222325
    for byte in data:
        value = ((value ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return value


def gx_records(data, path, shape, recover=False, derive=False):
    if len(data) < GX_HEADER.size:
        raise ValueError(f"{path}: pipeline journal header is incomplete")
    magic, key_bytes, words = GX_HEADER.unpack_from(data)
    if magic != b"POPKEYS1":
        raise ValueError(f"{path}: invalid pipeline journal signature")
    # Journals written before the clipping flag joined the key (12 bytes) are taken with the flag
    # clear, as those builds drew: a run's old pipelines.keys still seeds this build.
    legacy = key_bytes == len(GX_KEY_FIELDS) - 1 and shape[0] == len(GX_KEY_FIELDS) and words == shape[1]
    if (key_bytes, words) != shape and not legacy:
        raise ValueError(f"{path}: pipeline key layout is {key_bytes}/{words}, expected {shape[0]}/{shape[1]}")
    offset = GX_HEADER.size
    result = []
    while offset < len(data):
        kind = data[offset]
        size = 1 + key_bytes + (words * 4 if kind == 1 else 0)
        issue = None
        if kind > 1 or size > len(data) - offset:
            issue = f"{path}: incomplete or invalid pipeline record at byte {offset}"
        elif key_bytes in (len(GX_KEY_FIELDS), len(GX_KEY_FIELDS) - 1):
            for byte, (field, maximum) in zip(range(offset + 1, offset + 1 + key_bytes), GX_KEY_FIELDS):
                if data[byte] > maximum:
                    issue = f"{path}: invalid {field} in pipeline record at byte {offset}"
                    break
        if issue:
            if not recover:
                raise ValueError(issue)
            print(f"{issue}; using the complete prefix", file=sys.stderr)
            break
        record = data[offset:offset + size]
        if legacy:
            record = record[:1 + key_bytes] + b"\x00" + record[1 + key_bytes:]
        # A specialised pipeline's draws used the ubershader's pipeline for the same key until it was
        # ready, and that one is compiled on the drawing thread when it isn't known: seed it too.
        if kind == 1 and derive:
            result.append(b"\x00" + record[1:1 + shape[0]])
        result.append(record)
        offset += size
    return result


def rr7_records(data, path, version):
    if len(data) < RR7_HEADER.size:
        raise ValueError(f"{path}: pipeline journal header is incomplete")
    magic, actual_version, count, checksum = RR7_HEADER.unpack_from(data)
    if magic != b"RR7PKEYS":
        raise ValueError(f"{path}: invalid pipeline journal signature")
    if version != actual_version:
        raise ValueError(f"{path}: pipeline key version is {actual_version}, expected {version}")
    body = data[RR7_HEADER.size:]
    if len(body) != count * RR7_KEY_BYTES or fnv64(body) != checksum:
        raise ValueError(f"{path}: incomplete or damaged pipeline journal")
    return [body[i:i + RR7_KEY_BYTES] for i in range(0, len(body), RR7_KEY_BYTES)]


def read_seed(path):
    text = path.read_text(encoding="utf-8-sig")
    match = re.fullmatch(r"(?:\s*//[^\n]*\n)*\s*static const unsigned char kPipelineSeed\[\]\s*=\s*"
                         r"\{((?:\s*0x[0-9a-fA-F]{2}\s*,)+)\s*\};\s*", text)
    if not match:
        raise ValueError(f"{path}: invalid generated pipeline seed")
    return bytes(int(word, 16) for word in re.findall(r"0x([0-9a-fA-F]{2})", match[1]))


def version_from(header):
    match = re.search(r"\bkPipelineKeyVersion\s*=\s*(\d+)\s*;", header.read_text(encoding="utf-8"))
    if not match:
        raise ValueError(f"{header}: no pipeline key version")
    return int(match[1])


def main(*, gx_shape=None, version_header=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="validate an existing seed")
    parser.add_argument("--empty", action="store_true", help="explicitly generate a seed with no pipelines")
    if gx_shape is not None:
        parser.add_argument("--recover-prefix", action="store_true", help="use the complete prefix of a damaged journal")
    parser.add_argument("seed", type=Path, help="generated header")
    parser.add_argument("journals", type=Path, nargs="*", help="renderer journal files")
    args = parser.parse_args()
    recover = getattr(args, "recover_prefix", False)
    if (args.check or args.empty) and (args.journals or recover or (args.check and args.empty)):
        parser.error("--check and --empty each take one seed and cannot be combined")
    if not (args.check or args.empty or args.journals):
        parser.error("supply at least one journal or use --empty")
    try:
        version = version_from(version_header) if version_header is not None else None
        if gx_shape is not None:
            def read_records(data, path, derive=False):
                return gx_records(data, path, gx_shape, recover, derive)
        else:
            def read_records(data, path, derive=False):
                return rr7_records(data, path, version)
        if args.check:
            records = read_records(read_seed(args.seed), args.seed)
            if len(set(records)) != len(records):
                raise ValueError(f"{args.seed}: the generated seed contains duplicate pipeline records")
            print(f"{args.seed}: {len(records)} pipelines")
            return 0
        unique = {}
        output = args.seed.resolve()
        for path in args.journals:
            if path.resolve() == output or (output.exists() and path.exists() and output.samefile(path)):
                raise ValueError(f"{path}: the seed output must be separate from the source journal")
            for record in read_records(path.read_bytes(), path, True):
                unique.setdefault(record, None)
        if not unique and not args.empty:
            raise ValueError("the journals contain no complete pipelines; use --empty to replace the seed")
        body = b"".join(unique)
        if gx_shape is not None:
            blob = GX_HEADER.pack(b"POPKEYS1", *gx_shape) + body
            columns = 24
            uber = sum(record[0] == 0 for record in unique)
            detail = f"({uber} of the ubershader's, {len(unique) - uber} specialised). The renderer compiles them as the game starts."
        else:
            blob = RR7_HEADER.pack(b"RR7PKEYS", version, len(unique), fnv64(body)) + body
            columns = 16
            detail = f"({len(unique)}), as pipelines.keys holds them. The renderer makes them ahead as the game starts."
        lines = ["// Generated by tools/make_pipeline_seed.py: the pipelines seen while making this build",
                 f"// {detail}", "static const unsigned char kPipelineSeed[] = {"]
        for i in range(0, len(blob), columns):
            lines.append("    " + ", ".join(f"0x{byte:02x}" for byte in blob[i:i + columns]) + ",")
        lines.append("};")
        write_generated(args.seed, lines)
    except (OSError, RuntimeError, ValueError) as error:
        print(f"make_pipeline_seed: {error}", file=sys.stderr)
        return 1
    print(f"{args.seed}: {len(unique)} pipelines, {len(blob)} bytes")
    return 0
