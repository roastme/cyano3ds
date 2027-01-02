/* pvrtc_enc.h - PVRTC1 encoder for the etctest PVRTC case (2026-11-15).
 *
 * Generates a real PVRTC1 blob (4bpp or 2bpp) for a pattern laid out exactly
 * like paint_etc1() in etctest.c case 1: three vertical thirds, white top
 * quarter, 2x2-word corner markers - expressed in SCREEN space (row 0 = the
 * first line dump_rgba() prints), because the driver's decoder + the test's
 * draw_quad() show file word row (words_y-1) at the top.
 *
 * Encoding rules are taken from the driver's own decoder, shim/pvrtc.c
 * (reference-exact vs Imagination's PVRTDecompress.cpp, 2026-11-13a):
 *   - word = 8 bytes: modulation u32 LE, colour u32 LE
 *   - colour = (B16 << 16) | A16, opaque endpoints: bit15/bit31 set
 *       A16: R5@10-14, G5@5-9, B4@1-4, mode@0   (B is 4 bits in A!)
 *       B16: R5@10-14, G5@5-9, B5@0-4
 *   - modulation = 0 and mode = 0  =>  m = 0  =>  every texel equals the
 *     interpolated endpoint A, so solid regions are exact and only word
 *     boundaries blend (bilinear 2x2-word upsample).
 *   - words are stored in pvrtc_twiddle() (Morton) order.
 *
 * The same algorithm lives in python in tmp/pvrtc/enc.py; the outputs are
 * cross-checked byte-for-byte by tmp/pvrtc/enc_check.c, and the python blobs
 * were verified byte-exact against Imagination's reference decoder (4bpp) and
 * with byte-exact interiors (2bpp) before shipping - see tmp/pvrtc/verify.py.
 *
 * PVRTC1 requires power-of-two dimensions (the reference asserts it).
 */
#ifndef PVRTC_ENC_H
#define PVRTC_ENC_H

#include <stdint.h>
#include <string.h>

/* Verbatim port of shim/pvrtc.c pvrtc_twiddle(). */
static uint32_t pvrtc_twiddle(uint32_t x_size, uint32_t y_size,
                              uint32_t x_pos, uint32_t y_pos)
{
	uint32_t min_dim = x_size, max_value = y_pos, twiddled = 0;
	uint32_t src_bit = 1, dst_bit = 1;
	int shift = 0;

	if (y_size < x_size) {
		min_dim = y_size;
		max_value = x_pos;
	}
	while (src_bit < min_dim) {
		if (y_pos & src_bit) twiddled |= dst_bit;
		if (x_pos & src_bit) twiddled |= (dst_bit << 1);
		src_bit <<= 1;
		dst_bit <<= 2;
		shift++;
	}
	max_value >>= shift;
	twiddled |= (max_value << (2 * shift));
	return twiddled;
}

static int pvrtc_q5(int v)
{
	int q = (v * 31 + 127) / 255;
	return q < 0 ? 0 : (q > 31 ? 31 : q);
}

/* Colour of word (wx, wy_screen) - same macro pattern as paint_etc1(),
 * evaluated at the word centre in texel space. */
static void pvrtc_pattern_color(int w, int h, int wx, int wy,
                                int words_x, int words_y, int ww, int wh,
                                int *r, int *g, int *b)
{
	int cx = wx * ww + ww / 2;
	int cy = wy * wh + wh / 2;

	*r = 32; *g = 32; *b = 32;
	if (cx * 3 < w) {
		*r = 200; *g = 20; *b = 20;
	} else if (cx * 3 < 2 * w) {
		*r = 20; *g = 200; *b = 20;
	} else {
		*r = 20; *g = 20; *b = 200;
	}
	if (cy * 4 < h) { *r = 220; *g = 220; *b = 220; }
	if (wx < 2 && wy < 2) {
		*r = 230; *g = 230; *b = 30;
	} else if (wx >= words_x - 2 && wy < 2) {
		*r = 30; *g = 230; *b = 230;
	} else if (wx < 2 && wy >= words_y - 2) {
		*r = 230; *g = 30; *b = 230;
	} else if (wx >= words_x - 2 && wy >= words_y - 2) {
		*r = 250; *g = 250; *b = 250;
	}
}

/* Fill dst with a w*h PVRTC1 blob (w*h/2 bytes at 4bpp, w*h/4 at 2bpp).
 * dst must hold w*h/2 bytes (the 4bpp size, which is >= the 2bpp size). */
static void paint_pvrtc(unsigned char *dst, int w, int h, int two_bpp)
{
	int ww = two_bpp ? 8 : 4;         /* word width in texels */
	int wh = 4;                       /* word height in texels */
	int words_x = w / ww;
	int words_y = h / wh;
	int wy_screen, wx;

	memset(dst, 0, (size_t) words_x * (size_t) words_y * 8);
	for (wy_screen = 0; wy_screen < words_y; wy_screen++) {
		for (wx = 0; wx < words_x; wx++) {
			/* screen row -> file row: shim/pvrtc.c maps file word row
			 * words_y-1 to buffer row 0, and draw_quad()/dump_rgba()
			 * show buffer row 0 first (top of the screen / first ASCII
			 * line), so the pattern is stored vertically flipped. */
			int wy = words_y - 1 - wy_screen;
			int r, g, b, r5, g5, b5, b4;
			uint32_t a16, b16, colour;
			uint32_t off;

			pvrtc_pattern_color(w, h, wx, wy_screen, words_x, words_y,
			                    ww, wh, &r, &g, &b);
			r5 = pvrtc_q5(r);
			g5 = pvrtc_q5(g);
			b5 = pvrtc_q5(b);
			b4 = b5 >> 1;              /* A holds blue as 4 bits; 0/31 exact */
			a16 = 0x8000u | ((uint32_t) r5 << 10) | ((uint32_t) g5 << 5)
			      | ((uint32_t) b4 << 1) | 0u;   /* mode bit = 0 */
			b16 = 0x8000u | ((uint32_t) r5 << 10) | ((uint32_t) g5 << 5)
			      | (uint32_t) b5;
			colour = (b16 << 16) | a16;
			off = pvrtc_twiddle((uint32_t) words_x, (uint32_t) words_y,
			                    (uint32_t) wx, (uint32_t) wy) * 8u;
			/* modulation = 0 (LE), colour (LE) */
			dst[off + 0] = dst[off + 1] = dst[off + 2] = dst[off + 3] = 0;
			dst[off + 4] = (unsigned char) (colour & 0xff);
			dst[off + 5] = (unsigned char) ((colour >> 8) & 0xff);
			dst[off + 6] = (unsigned char) ((colour >> 16) & 0xff);
			dst[off + 7] = (unsigned char) ((colour >> 24) & 0xff);
		}
	}
}

#endif /* PVRTC_ENC_H */
