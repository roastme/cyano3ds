#!/usr/bin/env python3
"""Decode the 3Beans top-screen fbcon console from a 400x480 screenshot PNG.

Cyano3DS boots with `fbcon=font:VGA8x8`, so the kernel console / initramfs
messages on the top screen form an 8x8 glyph grid (50 x 30 characters).  Linux's
8x8 font table is already in this repo (port/userland/tests/font8x8.h), so the
console can be recovered with stdlib only -- no external OCR dependency.

Usage: ocr_top.py PNG [OUT.txt]
"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_shot import BPP, HEIGHT, WIDTH, decode_png

FONT_H = Path(__file__).resolve().parents[2] / 'port/userland/tests/font8x8.h'
MAX_DIST = 8  # tolerated bit errors per 8x8 glyph (anti-aliasing / subpixel shift)


def load_font():
    body = FONT_H.read_text().split('font8x8[2048] = {', 1)[1]
    vals = [int(h, 16) for h in re.findall(r'0x([0-9A-Fa-f]{2})', body)]
    if len(vals) != 2048:
        raise ValueError(f'expected 2048 bytes in {FONT_H}, got {len(vals)}')
    return [tuple(vals[i * 8:(i + 1) * 8]) for i in range(256)]


def top_text(path, font=None):
    """Return the decoded top-screen console text (empty string when black)."""
    rows = decode_png(path)
    glyphs = font or load_font()
    lines = []
    for y in range(0, HEIGHT // 2 - 7, 8):
        line = []
        for x in range(0, WIDTH - 7, 8):
            bits = []
            for r in range(8):
                row = rows[y + r]
                b = 0
                for c in range(8):
                    if any(row[(x + c) * BPP:(x + c) * BPP + 3]):
                        b |= 0x80 >> c
                bits.append(b)
            best, dist = 0, 64
            for g, pattern in enumerate(glyphs):
                d = sum((bits[r] ^ pattern[r]).bit_count() for r in range(8))
                if d < dist:
                    best, dist = g, d
                    if d == 0:
                        break
            line.append(chr(best) if 32 <= best < 127 and dist <= MAX_DIST else ' ')
        lines.append(''.join(line).rstrip())
    while lines and not lines[0]:
        lines.pop(0)
    while lines and not lines[-1]:
        lines.pop()
    return '\n'.join(lines)


def main(argv):
    args = list(argv[1:])
    if len(args) not in (1, 2):
        print('usage: ocr_top.py PNG [OUT.txt]', file=sys.stderr)
        return 2
    try:
        text = top_text(args[0])
    except (OSError, ValueError, KeyError) as e:
        print(f'ocr-top: {e}', file=sys.stderr)
        return 2
    if len(args) == 2:
        Path(args[1]).write_text(text + ('\n' if text else ''))
    else:
        print(text)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
