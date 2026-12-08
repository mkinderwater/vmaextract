#!/usr/bin/env python3
"""Rebuild res/vmaextract-app.ico from the 64 unit mark in res/vmaextract-logo.svg.

Optional utility, not part of the build. Needs Pillow. Writes PNG frames at the
same ten sizes LeanMD-app.ico uses.
"""
import io, os, struct, sys
from PIL import Image, ImageDraw

COLOR = (0x00, 0xA5, 0xD9, 255)
# Same shapes as the SVG path, in 64 unit coordinates.
SHAPES = [
    [(28, 6), (36, 6), (36, 28), (46, 28), (32, 42), (18, 28), (28, 28)],   # arrow
    [(6, 34), (14, 34), (14, 50), (50, 50), (50, 34), (58, 34), (58, 58), (6, 58)],  # tray
]
SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]

def render(size):
    ss = 16
    big = Image.new("RGBA", (size * ss, size * ss), (0, 0, 0, 0))
    d = ImageDraw.Draw(big)
    k = size * ss / 64.0
    for poly in SHAPES:
        d.polygon([(x * k, y * k) for x, y in poly], fill=COLOR)
    return big.resize((size, size), Image.LANCZOS)

def main(out):
    frames = []
    for s in SIZES:
        b = io.BytesIO()
        render(s).save(b, "PNG", optimize=True)
        frames.append((s, b.getvalue()))
    head = struct.pack("<HHH", 0, 1, len(frames))
    off = 6 + 16 * len(frames)
    dirs, data = b"", b""
    for s, png in frames:
        dirs += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(png), off + len(data))
        data += png
    with open(out, "wb") as f:
        f.write(head + dirs + data)
    render(256).save(os.path.splitext(out)[0] + "-256.png")

if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "res", "vmaextract-app.ico"))
