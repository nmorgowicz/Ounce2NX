#!/usr/bin/env python3
"""Wrap a PNG image (up to 256x256) in a Windows .ico container (stdlib only).

usage: scripts/make-win-icon.py <input.png> <output.ico>
"""
import os
import struct
import sys


def png_to_ico(src, dst):
    with open(src, "rb") as f:
        data = f.read()
    if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
        sys.exit("make-win-icon: %s is not a valid PNG" % src)
    w, h = struct.unpack(">II", data[16:24])
    if w == 0 or h == 0 or w > 256 or h > 256:
        sys.exit("make-win-icon: %s is %dx%d (need 1..256)" % (src, w, h))
    # ICONDIR (6 bytes) + ICONDIRENTRY (16 bytes) + raw PNG bytes (Vista+ ICO).
    header = struct.pack("<HHH", 0, 1, 1)
    entry = struct.pack(
        "<BBBBHHII",
        0 if w == 256 else w,
        0 if h == 256 else h,
        0,
        0,
        1,
        32,
        len(data),
        22,
    )
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    with open(dst, "wb") as f:
        f.write(header + entry + data)


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: make-win-icon.py <input.png> <output.ico>")
    png_to_ico(sys.argv[1], sys.argv[2])


if __name__ == "__main__":
    main()
