#!/usr/bin/env python3
"""PVRTC1 encoder for the etctest PVRTC case (2026-11-15).

Generates real PVRTC1 blobs (4bpp and 2bpp) for a pattern laid out exactly like
test/etctest.c case 1 (thirds + top quarter + 2x2-word corner markers), in
SCREEN space (row 0 = top of the etctest FBO dump).

Encoding rules are taken from the driver's own decoder, vendor/shim/pvrtc.c
(reference-exact vs Imagination's decoder, 13a):
  * word = 8 bytes: modulation u32 LE, colour u32 LE
  * colour = (B16 << 16) | A16; opaque endpoints: bit15/bit31 set
      A16: R5@10-14, G5@5-9, B4@1-4, mode@0   (B is 4 bits in A!)
      B16: R5@10-14, G5@5-9, B5@0-4
  * modulation_data = 0 and mode = 0  =>  mv = 0  =>  m = 0  =>  every
    texel = interpolated endpoint A (endpoint B never read), so solid
    blocks are exact and only boundaries blend (bilinear 2x2-word upsample).
  * words are stored in pvrtc_twiddle() order (Morton, copied verbatim).

Because etctest's draw_quad maps v=0 to the TOP of the window and the decoder
writes word row words_y-1 into buffer row 0 (which lands at v=0), screen row r
corresponds to file word row (words_y - 1 - r): the pattern is stored FLIPPED.

PVRTC1 requires power-of-two dimensions (the reference decoder asserts
isPowerOf2), so sizes are PoT: 64x64 for the GLTest cells, 256x256 for
the etctest FBO case.

usage: enc.py OUTDIR [W H]   ->  pvrtc4-<W>.bin/.pvr pvrtc2-<W>.bin/.pvr
"""
import os
import struct
import sys

W = H = 64


def twiddle(x_size, y_size, x_pos, y_pos):
    """Verbatim port of shim/pvrtc.c pvrtc_twiddle()."""
    min_dim, max_value, twiddled = x_size, y_pos, 0
    src_bit, dst_bit, shift = 1, 1, 0
    if y_size < x_size:
        min_dim = y_size
        max_value = x_pos
    while src_bit < min_dim:
        if y_pos & src_bit:
            twiddled |= dst_bit
        if x_pos & src_bit:
            twiddled |= (dst_bit << 1)
        src_bit <<= 1
        dst_bit <<= 2
        shift += 1
    max_value >>= shift
    twiddled |= (max_value << (2 * shift))
    return twiddled


def q5(v):
    """8-bit -> 5-bit endpoint (round to nearest)."""
    return max(0, min(31, (v * 31 + 127) // 255))


def pattern_color(w, h, wx, wy, words_x, words_y, ww, wh):
    """Colour of word (wx, wy) where wy is the SCREEN row (0 = top).

    Mirrors paint_etc1() in test/etctest.c at word granularity: three vertical
    thirds, white top quarter, 2x2-word corner markers (yellow, cyan,
    magenta, white).
    """
    cx = wx * ww + ww // 2          # word centre, screen texels
    cy = wy * wh + wh // 2
    r, g, b = 32, 32, 32
    if cx < w / 3:
        r, g, b = 200, 20, 20
    elif cx < 2 * w / 3:
        r, g, b = 20, 200, 20
    else:
        r, g, b = 20, 20, 200
    if cy < h / 4:
        r, g, b = 220, 220, 220
    if wx < 2 and wy < 2:
        r, g, b = 230, 230, 30
    elif wx >= words_x - 2 and wy < 2:
        r, g, b = 30, 230, 230
    elif wx < 2 and wy >= words_y - 2:
        r, g, b = 230, 30, 230
    elif wx >= words_x - 2 and wy >= words_y - 2:
        r, g, b = 250, 250, 250
    return r, g, b


def encode(width, height, two_bpp):
    ww = 8 if two_bpp else 4          # word width in texels
    wh = 4                            # word height in texels
    words_x = width // ww
    words_y = height // wh
    buf = bytearray(words_x * words_y * 8)
    for wy_screen in range(words_y):
        for wx in range(words_x):
            # screen row -> file row: decoder puts file word row words_y-1 at
            # buffer row 0, and etctest's quad shows buffer row 0 at the top.
            wy = words_y - 1 - wy_screen
            r, g, b = pattern_color(width, height, wx, wy_screen,
                                    words_x, words_y, ww, wh)
            r5, g5, b5 = q5(r), q5(g), q5(b)
            b4 = b5 >> 1               # A holds blue as 4 bits; 0/31 exact
            a16 = 0x8000 | (r5 << 10) | (g5 << 5) | (b4 << 1) | 0  # mode=0
            b16 = 0x8000 | (r5 << 10) | (g5 << 5) | b5
            colour = (b16 << 16) | a16
            off = twiddle(words_x, words_y, wx, wy) * 8
            struct.pack_into("<II", buf, off, 0, colour)   # modulation=0
    return bytes(buf)


def wrap_pvr(blob, width, height, two_bpp):
    """Minimal PVR v2 container readable by tmp/pvr-test/{pvrdec,refdec}."""
    hdr = bytearray(52)
    struct.pack_into("<IIII", hdr, 0, 52, height, width, 1)
    struct.pack_into("<I", hdr, 0x10, 0x18 if two_bpp else 0x19)
    hdr[0x2C:0x30] = b"PVR!"
    return bytes(hdr) + blob


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    w = int(sys.argv[2]) if len(sys.argv) > 2 else W
    h = int(sys.argv[3]) if len(sys.argv) > 3 else H
    assert w > 0 and (w & (w - 1)) == 0 and (h & (h - 1)) == 0, \
        "PVRTC needs power-of-two dimensions"
    os.makedirs(out, exist_ok=True)
    for two_bpp in (False, True):
        tag = "pvrtc2" if two_bpp else "pvrtc4"
        blob = encode(w, h, two_bpp)
        expect = (w * h // 4) if two_bpp else (w * h // 2)
        assert len(blob) == expect, (tag, len(blob), expect)
        open(os.path.join(out, "%s-%d.bin" % (tag, w)), "wb").write(blob)
        open(os.path.join(out, "%s-%d.pvr" % (tag, w)), "wb").write(
            wrap_pvr(blob, w, h, two_bpp))
        print("%s-%d: %d bytes" % (tag, w, len(blob)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
