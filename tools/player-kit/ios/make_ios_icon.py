#!/usr/bin/env python3
# Writes the iPadOS and iOS app's icon (the iOS kit's
# xcode/Assets.xcassets/AppIcon.appiconset/AppIcon.png): the launcher's
# artwork (launcher/make_icon.py: the deep blue gradient and the light play
# triangle), as one opaque 1024-pixel square, which the system rounds itself.
# Antialiased by 3x3 supersampling.
#   python3 tools/player-kit/ios/make_ios_icon.py <out.png>
from bisect import bisect_left
import os
import struct
import sys
import zlib

sys.dont_write_bytecode = True  # no __pycache__ beside the sources
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "launcher"))
import make_icon  # noqa: E402

SIZE = 1024
N = 3


def render():
    samples = [(p + (sub + 0.5) / N) / SIZE for p in range(SIZE) for sub in range(N)]
    triangle_start = bisect_left(samples, make_icon.TRIANGLE_LEFT)
    marked = bytes(make_icon.MARK)
    rows = []
    for py in range(SIZE):
        t = py / (SIZE - 1)
        base = [round(make_icon.TOP[i] + (make_icon.BOTTOM[i] - make_icon.TOP[i]) * t) for i in range(3)]
        plain = bytes(base)
        marks = [0] * SIZE
        for y in samples[py * N:(py + 1) * N]:
            end = make_icon.triangle_sample_end(samples, triangle_start, y)
            make_icon.add_samples(marks, triangle_start, end, N)
        row = bytearray([0])  # PNG filter: none
        for mark in marks:
            if not mark:
                row += plain
            elif mark == N * N:
                row += marked
            else:
                f = mark / (N * N)
                row += bytes(round(base[i] + (make_icon.MARK[i] - base[i]) * f) for i in range(3))
        rows.append(bytes(row))
    return b"".join(rows)


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: make_ios_icon.py <out.png>")

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", SIZE, SIZE, 8, 2, 0, 0, 0)  # 8-bit RGB: no alpha
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(render(), 9)) + chunk(b"IEND", b"")
    with open(sys.argv[1], "wb") as f:
        f.write(data)
    print(f"{sys.argv[1]}: {len(data)} bytes")


if __name__ == "__main__":
    main()
