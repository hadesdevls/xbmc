#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Hades
"""make-shapes.py [--check]: draws the shapes of system/hades/shapes that the player information alone has (the others are
those of the skin LibreELEC Hades). The build does not run it: the pictures are in the tree, white; the pages give each its
colour.

tab-first.png, tab-last.png  the ground of the first and of the last tab, round on its outer side, border="22"
thin.png                     a line with round ends that says how full something is, border="3"
place.png                    where the film is, on the graph of its light: 12x138 of 1080p, drawn at twice that"""
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "..", "system", "hades", "shapes")
FINE = 8  # each pixel is looked at in so many places, across and down


def png(width, height, inside):
    """A white picture whose alpha is how much of each pixel is inside of the shape."""
    rows = b""
    for y in range(height):
        rows += b"\0"
        for x in range(width):
            many = sum(1 for j in range(FINE) for i in range(FINE)
                       if inside(x + (i + 0.5) / FINE, y + (j + 0.5) / FINE))
            rows += b"\xff\xff\xff" + bytes([round(255 * many / (FINE * FINE))])

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def round_box(width, height, radius, left=True, right=True):
    def inside(x, y):
        dx = max(radius - x if left else 0, x - (width - radius) if right else 0, 0)
        dy = max(radius - y, y - (height - radius), 0)
        return dx * dx + dy * dy <= radius * radius
    return inside


def place(x, y):
    return (x - 12) ** 2 + (y - 11) ** 2 <= 100 or (abs(x - 12) <= 1.5 and y >= 11)


SHAPES = {
    "tab-first.png": png(52, 52, round_box(52, 52, 22, right=False)),
    "tab-last.png": png(52, 52, round_box(52, 52, 22, left=False)),
    "thin.png": png(16, 6, round_box(16, 6, 3)),
    "place.png": png(24, 276, place),
}
if len(sys.argv) > 1 and sys.argv[1] != "--check":
    sys.exit(__doc__)
stale = []
for name, data in SHAPES.items():
    path = os.path.join(OUT, name)
    old = open(path, "rb").read() if os.path.isfile(path) else None
    if old != data:
        stale.append(name)
        if len(sys.argv) < 2:
            with open(path, "wb") as f:
                f.write(data)
print("make-shapes: %d shapes; stale: %s" % (len(SHAPES), " ".join(stale) or "none"))
sys.exit(1 if stale and len(sys.argv) > 1 else 0)
