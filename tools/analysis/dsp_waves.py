#!/usr/bin/env python3
"""List the waves of a JAudio archive (GCKart.baa) and decode one, as a reference.

  dsp_waves.py <GCKart.baa>                         every wave: archive, index, format, rate, place
  dsp_waves.py <GCKart.baa> --decode FILE.aw INDEX --waves <AudioRes/Waves> --dol <main.dol> -o out.wav
                                                    decode one with this script's own decoder

A .baa holds wave systems (WSYS); each names .aw files (WINF) and, per wave,
its format (0 ADPCM of 4 bits in 9-byte frames of 16 samples, 1 ADPCM of 2
bits in 5-byte frames, 2 PCM8, 3 PCM16), root key, sample rate, the offset
and length of its bytes in the .aw, loop flag and points, sample count and
the two history samples at the loop. The listing's numbers are what
mkdd_dsp_check takes (--aw, --offset, --bytes, --format, --samples, --loop).

The decoder is the published one for this ADPCM ("AFC"): a frame's first byte
is scale (high nibble) and predictor (low nibble); each sample is
nibble << scale plus (c0 * last + c1 * before) >> 11, with sixteen fixed
coefficient pairs (taken from the DOL, where JAudio keeps them for the DSP). It does what the DSP microcode does before resampling, so
its output compares with mkdd_dsp_check's at pitch 0x1000 only up to that
resampler's filter. Output is game data: write it outside the repository.
"""
import argparse
import math
import os
from pathlib import Path
import struct
import sys
import tempfile
import wave

import gcdol
from analysis_output import check_output_paths

ADPCM_FILTER = 0x80328E60  # GM4E01 rev 0


def read_coefs(dol_path):
    table = gcdol.Dol(dol_path).bytes(ADPCM_FILTER, 64)
    if table is None:
        raise ValueError("the coefficient table is not in this DOL")
    return tuple(struct.iter_unpack(">hh", table))


FORMATS = ["adpcm4", "adpcm2", "pcm8", "pcm16"]
FRAME_LAYOUT = ((9, 16), (5, 16), (1, 1), (2, 1))


def waves(baa):
    out = []
    at = baa.find(b"WSYS")
    while at >= 0:
        if at + 20 > len(baa):
            raise ValueError(f"truncated WSYS header at 0x{at:x}")
        length = struct.unpack_from(">I", baa, at + 4)[0]
        if length < 20 or length > len(baa) - at:
            raise ValueError(f"invalid WSYS size at 0x{at:x}")
        block = memoryview(baa)[at:at + length]

        def require(offset, size, label):
            if offset > len(block) or size > len(block) - offset:
                raise ValueError(f"{label} is outside WSYS at 0x{at:x}")

        def offsets(offset, count, label):
            require(offset, count * 4, label)
            return (value for value, in struct.iter_unpack(">I", block[offset:offset + count * 4]))

        winf = struct.unpack_from(">I", block, 0x10)[0]
        require(winf, 8, "WINF header")
        if block[winf:winf + 4] != b"WINF":
            raise ValueError(f"missing WINF marker in WSYS at 0x{at:x}")
        groups = struct.unpack_from(">I", block, winf + 4)[0]
        for group in offsets(winf + 8, groups, "WINF group table"):
            require(group, 0x74, "wave group header")
            name, terminator, _ = bytes(block[group:group + 0x70]).partition(b"\0")
            if not name or not terminator:
                raise ValueError(f"invalid wave group name in WSYS at 0x{at:x}")
            name = name.decode("ascii")
            count = struct.unpack_from(">I", block, group + 0x70)[0]
            for i, e in enumerate(offsets(group + 0x74, count, "wave entry table")):
                require(e, 0x24, "wave entry")
                fmt, key = block[e + 1], block[e + 2]
                rate, offset, size, loop, start, end, samples = struct.unpack_from(">fIIIIII", block, e + 4)
                last, before = struct.unpack_from(">hh", block, e + 0x20)
                out.append(dict(file=name, index=i, format=fmt, key=key, rate=rate, offset=offset, bytes=size,
                                loop=loop != 0, loop_start=start, loop_end=end, samples=samples, last=last, before=before))
        at = baa.find(b"WSYS", at + length)
    return out


def clamp(v):
    return -32768 if v < -32768 else 32767 if v > 32767 else v


def wave_size(fmt, samples):
    if not isinstance(fmt, int) or fmt not in range(len(FORMATS)):
        raise ValueError(f"unsupported wave format {fmt}")
    if not isinstance(samples, int) or samples < 0:
        raise ValueError("the sample count must be a nonnegative integer")
    frame_bytes, frame_samples = FRAME_LAYOUT[fmt]
    return ((samples + frame_samples - 1) // frame_samples) * frame_bytes


def decode_blocks(chunks, fmt, samples, coefs):
    if not samples:
        return
    frame_bytes, frame_samples = FRAME_LAYOUT[fmt]
    if fmt >= 2:
        for chunk in chunks:
            if fmt == 2:
                yield [(b - 256 if b > 127 else b) << 8 for b in chunk]
            else:
                yield struct.unpack(f">{len(chunk) // 2}h", chunk)
        return
    last = before = 0
    if len(coefs) != 16:
        raise ValueError("ADPCM requires sixteen coefficient pairs")
    bits = 4 if fmt == 0 else 2
    per_byte, sign = 8 // bits, 1 << (bits - 1)
    for chunk in chunks:
        pcm = []
        for offset in range(0, len(chunk), frame_bytes):
            scale, predictor = chunk[offset] >> 4, chunk[offset] & 15
            c0, c1 = coefs[predictor]
            count = min(samples, frame_samples)
            for i in range(count):
                shift = 8 - bits * (i % per_byte + 1)
                nibble = (chunk[offset + 1 + i // per_byte] >> shift) & (2 * sign - 1)
                if nibble >= sign:
                    nibble -= 2 * sign
                delta = nibble << (scale + 4 - bits)
                value = clamp(delta + ((c0 * last + c1 * before) >> 11))
                before, last = last, value
                pcm.append(value)
            samples -= count
        yield pcm


def decode(data, fmt, samples, coefs=()):
    required = wave_size(fmt, samples)
    if len(data) < required:
        raise ValueError("wave data is too short for the declared sample count")
    return [sample for block in decode_blocks((data[:required],), fmt, samples, coefs) for sample in block]


def read_blocks(file, length, frame_bytes):
    block_size = frame_bytes * 2048
    while length:
        size = min(length, block_size)
        data = file.read(size)
        if len(data) != size:
            raise ValueError("wave file became shorter while reading")
        yield data
        length -= size


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("baa")
    ap.add_argument("--decode", nargs=2, metavar=("FILE", "INDEX"))
    ap.add_argument("--waves", help="the folder with the .aw files")
    ap.add_argument("--dol", help="main.dol: the ADPCM coefficients are read from it")
    ap.add_argument("-o", "--output")
    a = ap.parse_args()
    if not a.decode and (a.waves or a.dol or a.output):
        ap.error("--waves, --dol and -o are used only with --decode")
    if a.decode and (not a.waves or not a.output):
        ap.error("--decode requires --waves and -o")
    all_waves = waves(Path(a.baa).read_bytes())
    if not a.decode:
        for w in all_waves:
            print("%-26s %4d %-6s key %3d %7.0f Hz --offset %d --bytes %d --format %d --samples %d%s" % (
                w["file"], w["index"], FORMATS[w["format"]] if w["format"] < len(FORMATS) else "unknown",
                w["key"], w["rate"], w["offset"], w["bytes"], w["format"],
                w["samples"], " --loop %d %d" % (w["loop_start"], w["loop_end"]) if w["loop"] else ""))
        return
    name, index = a.decode[0], int(a.decode[1])
    if index < 0:
        raise ValueError("the wave index must be nonnegative")
    matches = [w for w in all_waves if w["file"] == name and w["index"] == index]
    if not matches:
        raise ValueError(f"wave {name} #{index} was not found")
    if len(matches) > 1:
        raise ValueError(f"wave {name} #{index} matches more than one entry")
    w = matches[0]
    if not math.isfinite(w["rate"]) or not 1 <= w["rate"] <= 0xFFFFFFFF // 2:
        raise ValueError("invalid PCM output sample rate")
    if any(c in name for c in '/\\:<>|?*"') or name.endswith((".", " ")) or any(ord(c) < 32 for c in name):
        raise ValueError("wave name is not a filename")
    wave_folder = Path(a.waves).resolve(strict=True)
    source = (wave_folder / name).resolve(strict=True)
    if not source.is_relative_to(wave_folder):
        raise ValueError("wave file points outside --waves")
    coefs = ()
    if w["format"] in (0, 1):
        if not a.dol:
            raise ValueError("--dol is required for ADPCM")
        coefs = read_coefs(a.dol)
    target = Path(a.output)
    try:
        check_output_paths((target,), (a.baa, source, a.dol))
    except ValueError as error:
        raise ValueError(f"the output path refers to an input file: {error}") from error
    samples = w["samples"]
    required = wave_size(w["format"], samples)
    if required > w["bytes"]:
        raise ValueError("wave data is too short for the declared sample count")
    if samples > (0xFFFFFFFF - 36) // 2:
        raise ValueError("the waveform is too large for a standard PCM WAV")
    target.parent.mkdir(parents=True, exist_ok=True)
    temp = None
    try:
        with source.open("rb") as source_file:
            if w["bytes"] > source_file.seek(0, 2) - w["offset"]:
                raise ValueError("declared wave byte range is outside its file")
            source_file.seek(w["offset"])
            with tempfile.NamedTemporaryFile(mode="wb", delete=False, dir=target.parent, suffix=".wav.tmp") as file:
                temp = Path(file.name)
                with wave.open(file, "wb") as output:
                    output.setnchannels(1)
                    output.setsampwidth(2)
                    output.setframerate(round(w["rate"]))
                    output.setnframes(samples)
                    chunks = read_blocks(source_file, required, FRAME_LAYOUT[w["format"]][0])
                    for pcm in decode_blocks(chunks, w["format"], samples, coefs):
                        output.writeframesraw(struct.pack(f"<{len(pcm)}h", *pcm))
                file.flush()
                os.fsync(file.fileno())
        temp.replace(target)
    finally:
        if temp is not None:
            temp.unlink(missing_ok=True)
    print("%s #%d: %d samples at %.0f Hz -> %s" % (w["file"], w["index"], samples, w["rate"], a.output))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, struct.error, wave.Error) as error:
        sys.exit(f"dsp_waves: {error}")
