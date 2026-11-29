#!/usr/bin/env python3
"""g15: sample GLTest bottom-screen screenshots and judge the 12 cells
against tmp/g15-design.md §3 expected patterns.

Surface: 320x202 GL, 4 cols x 3 rows, cell 80x67 (GLTest.java:296,298).
Screenshot is 320x240; the GL surface offset (status+title bar) is detected
by finding the first row where the top-left cell region is red (cell 1).
"""
import sys
from PIL import Image

def load(p):
    return Image.open(p).convert("RGB")

def find_offset(im):
    # cell 1 = solid red; scan column x=40 (cell1 mid) downward for red
    for y in range(im.size[1]):
        r, g, b = im.getpixel((40, y))
        if r > 180 and g < 90 and b < 90:
            return y
    return None

CW, CH = 80, 67

def cell_px(im, off, col, row, dx, dy):
    return im.getpixel((col * CW + dx, off + row * CH + dy))

def sample_cell(im, off, col, row, name):
    """Sample: center, 4 corners inset 8px (avoids label box at top-left)."""
    # label box occupies dx 2..24, dy 2..22 of each cell (label(): x-2,y-2,22,20)
    pts = {
        "C": (40, 34),
        "TL": (32, 6), "TR": (74, 6),
        "BL": (6, 62), "BR": (74, 62),
        "ML": (6, 34), "MR": (74, 34),
        "TM": (40, 6), "BM": (40, 62),
    }
    out = {}
    for k, (dx, dy) in pts.items():
        out[k] = cell_px(im, off, col, row, dx, dy)
    print("%s (%d,%d): %s" % (name, col, row,
          " ".join("%s=%s" % (k, v) for k, v in out.items())))
    return out

def main(path):
    im = load(path)
    print("file: %s size=%s" % (path, im.size))
    off = find_offset(im)
    print("surface y-offset: %s" % off)
    if off is None:
        print("!! cell 1 red not found -- screenshot may not show GLTest")
        # dump some rows anyway
        for y in range(0, im.size[1], 20):
            print(y, [im.getpixel((x, y)) for x in (10, 90, 170, 250)])
        return 1
    names = ["1", "2", "3", "4", "5", "6", "7", "8", "9", "A", "B", "C"]
    for i, n in enumerate(names):
        col, row = i % 4, i // 4
        sample_cell(im, off, col, row, "cell " + n)
    return 0

if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1] if len(sys.argv) > 1 else
                          "g15-70s-bottom.png"))
