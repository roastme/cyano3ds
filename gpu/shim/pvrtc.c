/*
 * pvrtc.c - PVRTC1 (4bpp and 2bpp) decompressor for NovaGL's Android path.
 *
 * The PICA200 has no PVRTC sampler, so glCompressedTexImage2D decodes PVRTC to
 * RGBA8 on the CPU and re-enters glTexImage2D.  The public NovaGL checkout
 * omits pvrtc.c: shim/nova_stubs.c answered "not PVRTC" for every upload, which
 * made every real PVRTC texture fail with GL_OUT_OF_MEMORY, and Angry Birds'
 * in-game skies/grounds are all PVRTC4.
 *
 * This is a C port of Imagination Technologies' reference implementation,
 * "framework/PVRCore/texture/PVRTDecompress.cpp" from the PowerVR Native SDK
 * (Copyright (c) Imagination Technologies Limited; MIT licence).  It is a
 * deliberately literal translation - including the array index order of
 * modulationValues[16][8] and the transposed write in the 4bpp pixel loop -
 * because every one of those quirks is load-bearing for the final image: a
 * decoded surface is byte-identical to the reference decoder for the assets in
 * tmp/pvr/ (checked with tmp/pvr-test/refdec).
 *
 * What PVRTC4 actually is, for the next person:
 *   - two 32-bit words per 4x4 block: modulation data, then colour data;
 *   - the colour word holds two endpoints, A (low half) and B (high half),
 *     5:5:4 RGB + 4-bit alpha in "opaque" mode (bit 15 set) or 4:4:3 + 3-bit
 *     alpha otherwise; the block's 2-bit modulation index selects a point on
 *     the A-B line, with per-pixel weights {0,3,5,8} or {0,4,4,8} depending on
 *     the mode bit, and index 2 of the latter punches alpha through;
 *   - block (bx,by) is NOT at raster position bx+by*words_x in the payload:
 *     the blocks are stored in Morton (Z-order) order, see pvrtc_twiddle();
 *   - the endpoints are bilinearly blended across each 2x2 group of blocks
 *     before the index blend, which is what keeps PVRTC block boundaries
 *     smooth instead of quad-like.
 *
 * Deliberate differences from the reference:
 *   - output is bottom-up (row 0 = bottom of the image) because the caller
 *     feeds it straight to glTexImage2D, and GL treats the first supplied row
 *     as y=0;
 *   - width/height may be smaller than 4 or not a multiple of the word size:
 *     the surface is decoded at max(round-up, format minimum) and cropped, like
 *     PVRTDecompressPVRTC's temporary buffer;
 *   - no C++ containers and no heap allocation.
 */

#include <stdint.h>
#include <string.h>

#define PVRTC_MIN_DIM_4BPP 8
#define PVRTC_MIN_DIM_2BPP 16

typedef struct { uint8_t red, green, blue, alpha; } pvrtc_pixel32;
typedef struct { int32_t red, green, blue, alpha; } pvrtc_pixel128;
typedef struct { uint32_t modulation_data, color_data; } pvrtc_word;

/* Endpoint unpacking: 5-bit RGB and 4-bit alpha in both modes (the transparent
 * mode's 3-bit fields are widened the way the hardware does it, by replicating
 * the top bit). */
static pvrtc_pixel32 pvrtc_color_a(uint32_t color_data)
{
	pvrtc_pixel32 c;
	if (color_data & 0x8000u) {
		c.red = (uint8_t)((color_data & 0x7c00u) >> 10);
		c.green = (uint8_t)((color_data & 0x3e0u) >> 5);
		c.blue = (uint8_t)(color_data & 0x1eu) | (uint8_t)((color_data & 0x1eu) >> 4);
		c.alpha = 0xf;
	} else {
		c.red = (uint8_t)((color_data & 0xf00u) >> 7) | (uint8_t)((color_data & 0xf00u) >> 11);
		c.green = (uint8_t)((color_data & 0xf0u) >> 3) | (uint8_t)((color_data & 0xf0u) >> 7);
		c.blue = (uint8_t)((color_data & 0xeu) << 1) | (uint8_t)((color_data & 0xeu) >> 2);
		c.alpha = (uint8_t)((color_data & 0x7000u) >> 11);
	}
	return c;
}

static pvrtc_pixel32 pvrtc_color_b(uint32_t color_data)
{
	pvrtc_pixel32 c;
	if (color_data & 0x80000000u) {
		c.red = (uint8_t)((color_data & 0x7c000000u) >> 26);
		c.green = (uint8_t)((color_data & 0x3e00000u) >> 21);
		c.blue = (uint8_t)((color_data & 0x1f0000u) >> 16);
		c.alpha = 0xf;
	} else {
		c.red = (uint8_t)(((color_data & 0xf000000u) >> 23) | ((color_data & 0xf000000u) >> 27));
		c.green = (uint8_t)(((color_data & 0xf00000u) >> 19) | ((color_data & 0xf00000u) >> 23));
		c.blue = (uint8_t)(((color_data & 0xf0000u) >> 15) | ((color_data & 0xf0000u) >> 19));
		c.alpha = (uint8_t)((color_data & 0x70000000u) >> 27);
	}
	return c;
}

static void pvrtc_interpolate(pvrtc_pixel32 P, pvrtc_pixel32 Q, pvrtc_pixel32 R, pvrtc_pixel32 S,
			      pvrtc_pixel128 *out, int bpp)
{
	int word_w = (bpp == 2) ? 8 : 4;
	int word_h = 4;
	pvrtc_pixel128 hP = { P.red, P.green, P.blue, P.alpha };
	pvrtc_pixel128 hQ = { Q.red, Q.green, Q.blue, Q.alpha };
	pvrtc_pixel128 hR = { R.red, R.green, R.blue, R.alpha };
	pvrtc_pixel128 hS = { S.red, S.green, S.blue, S.alpha };
	pvrtc_pixel128 qp, sr;
	int x, y;

	qp.red = hQ.red - hP.red; qp.green = hQ.green - hP.green;
	qp.blue = hQ.blue - hP.blue; qp.alpha = hQ.alpha - hP.alpha;
	sr.red = hS.red - hR.red; sr.green = hS.green - hR.green;
	sr.blue = hS.blue - hR.blue; sr.alpha = hS.alpha - hR.alpha;

	hP.red *= word_w; hP.green *= word_w; hP.blue *= word_w; hP.alpha *= word_w;
	hR.red *= word_w; hR.green *= word_w; hR.blue *= word_w; hR.alpha *= word_w;

	for (y = 0; y < word_h; y++) {
		pvrtc_pixel128 res, dy;
		res.red = 4 * hP.red; res.green = 4 * hP.green;
		res.blue = 4 * hP.blue; res.alpha = 4 * hP.alpha;
		dy.red = hR.red - hP.red; dy.green = hR.green - hP.green;
		dy.blue = hR.blue - hP.blue; dy.alpha = hR.alpha - hP.alpha;
		for (x = 0; x < word_w; x++) {
			pvrtc_pixel128 *p = &out[y * word_w + x];
			if (bpp == 2) {
				p->red = (res.red >> 7) + (res.red >> 2);
				p->green = (res.green >> 7) + (res.green >> 2);
				p->blue = (res.blue >> 7) + (res.blue >> 2);
				p->alpha = (res.alpha >> 5) + (res.alpha >> 1);
			} else {
				p->red = (res.red >> 6) + (res.red >> 1);
				p->green = (res.green >> 6) + (res.green >> 1);
				p->blue = (res.blue >> 6) + (res.blue >> 1);
				p->alpha = (res.alpha >> 4) + res.alpha;
			}
			res.red += dy.red; res.green += dy.green;
			res.blue += dy.blue; res.alpha += dy.alpha;
		}
		hP.red += qp.red; hP.green += qp.green; hP.blue += qp.blue; hP.alpha += qp.alpha;
		hR.red += sr.red; hR.green += sr.green; hR.blue += sr.blue; hR.alpha += sr.alpha;
	}
}

/* The reference stores into modulationValues[y + offsetY][x + offsetX] and
 * reads back with modulationValues[xPos][yPos]; both orders are kept. */
static void pvrtc_unpack_modulations(const pvrtc_word *word, int off_x, int off_y,
				     int32_t mv[16][8], int32_t mm[16][8], int bpp)
{
	uint32_t mode = word->color_data & 0x1u;
	uint32_t bits = word->modulation_data;
	int x, y;

	if (bpp == 2) {
		if (mode) {
			if (bits & 0x1u) {
				mode = (bits & (0x1u << 20)) ? 3u : 2u;
				if (bits & (0x1u << 21)) bits |= (0x1u << 20);
				else bits &= ~(0x1u << 20);
			}
			if (bits & 0x2u) bits |= 0x1u;
			else bits &= ~0x1u;

			for (y = 0; y < 4; y++) {
				for (x = 0; x < 8; x++) {
					mm[y + off_y][x + off_x] = (int32_t) mode;
					if (((x ^ y) & 1) == 0) {
						mv[y + off_y][x + off_x] = (int32_t) (bits & 3u);
						bits >>= 2;
					}
				}
			}
		} else {
			for (y = 0; y < 4; y++) {
				for (x = 0; x < 8; x++) {
					mm[y + off_y][x + off_x] = 0;
					mv[y + off_y][x + off_x] = (bits & 1u) ? 3 : 0;
					bits >>= 1;
				}
			}
		}
		return;
	}

	if (mode) {
		for (y = 0; y < 4; y++) {
			for (x = 0; x < 4; x++) {
				int32_t v = (int32_t) (bits & 3u);
				/* 2 means "punch through alpha", carried as 2+10 */
				if (v == 1) v = 4;
				else if (v == 2) v = 14;
				else if (v == 3) v = 8;
				mv[y + off_y][x + off_x] = v;
				bits >>= 2;
			}
		}
	} else {
		for (y = 0; y < 4; y++) {
			for (x = 0; x < 4; x++) {
				int32_t v = (int32_t) (bits & 3u) * 3;
				if (v > 3) v -= 1;
				mv[y + off_y][x + off_x] = v;
				bits >>= 2;
			}
		}
	}
}

static int32_t pvrtc_modulation_value(int32_t mv[16][8], int32_t mm[16][8], int x, int y, int bpp)
{
	static const int32_t rep[4] = { 0, 3, 5, 8 };

	if (bpp == 4) return mv[x][y];
	if (mm[x][y] == 0) return rep[mv[x][y]];
	if (((x ^ y) & 1) == 0) return rep[mv[x][y]];
	if (mm[x][y] == 1)
		return (rep[mv[x][y - 1]] + rep[mv[x][y + 1]] +
			rep[mv[x - 1][y]] + rep[mv[x + 1][y]] + 2) / 4;
	if (mm[x][y] == 2)
		return (rep[mv[x - 1][y]] + rep[mv[x + 1][y]] + 1) / 2;
	return (rep[mv[x][y - 1]] + rep[mv[x][y + 1]] + 1) / 2;
}

/* One 2x2 word group -> a 4x4 (4bpp) / 8x4 (2bpp) pixel grid.  P is the
 * top-left word of the group, Q its right neighbour, R the one below, S the
 * diagonal.  The 4bpp write index is [y + x*wordHeight] on purpose. */
static void pvrtc_get_pixels(const pvrtc_word *P, const pvrtc_word *Q,
			     const pvrtc_word *R, const pvrtc_word *S,
			     pvrtc_pixel32 *out, int bpp)
{
	int32_t mv[16][8], mm[16][8];
	pvrtc_pixel128 up_a[32], up_b[32];
	int word_w = (bpp == 2) ? 8 : 4;
	int word_h = 4;
	int x, y;

	memset(mm, 0, sizeof(mm));
	memset(mv, 0, sizeof(mv));
	pvrtc_unpack_modulations(P, 0, 0, mv, mm, bpp);
	pvrtc_unpack_modulations(Q, word_w, 0, mv, mm, bpp);
	pvrtc_unpack_modulations(R, 0, word_h, mv, mm, bpp);
	pvrtc_unpack_modulations(S, word_w, word_h, mv, mm, bpp);

	pvrtc_interpolate(pvrtc_color_a(P->color_data), pvrtc_color_a(Q->color_data),
			  pvrtc_color_a(R->color_data), pvrtc_color_a(S->color_data), up_a, bpp);
	pvrtc_interpolate(pvrtc_color_b(P->color_data), pvrtc_color_b(Q->color_data),
			  pvrtc_color_b(R->color_data), pvrtc_color_b(S->color_data), up_b, bpp);

	for (y = 0; y < word_h; y++) {
		for (x = 0; x < word_w; x++) {
			int32_t m = pvrtc_modulation_value(mv, mm, x + word_w / 2, y + word_h / 2, bpp);
			int punch = 0;
			pvrtc_pixel128 a = up_a[y * word_w + x], b = up_b[y * word_w + x];
			pvrtc_pixel128 r;

			if (m > 10) { punch = 1; m -= 10; }
			r.red = (a.red * (8 - m) + b.red * m) / 8;
			r.green = (a.green * (8 - m) + b.green * m) / 8;
			r.blue = (a.blue * (8 - m) + b.blue * m) / 8;
			r.alpha = punch ? 0 : (a.alpha * (8 - m) + b.alpha * m) / 8;
			if (bpp == 2) {
				out[y * word_w + x].red = (uint8_t) r.red;
				out[y * word_w + x].green = (uint8_t) r.green;
				out[y * word_w + x].blue = (uint8_t) r.blue;
				out[y * word_w + x].alpha = (uint8_t) r.alpha;
			} else {
				out[y + x * word_h].red = (uint8_t) r.red;
				out[y + x * word_h].green = (uint8_t) r.green;
				out[y + x * word_h].blue = (uint8_t) r.blue;
				out[y + x * word_h].alpha = (uint8_t) r.alpha;
			}
		}
	}
}

/* Morton (Z-order) index of word (x,y) in an x_size*y_size word grid. */
static uint32_t pvrtc_twiddle(uint32_t x_size, uint32_t y_size, uint32_t x_pos, uint32_t y_pos)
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

static uint32_t pvrtc_wrap(uint32_t n, int v) { return (uint32_t) ((v + (int) n) % (int) n); }

int nova_pvrtc_decompress(const void *comp, int is_2bpp,
			  unsigned int width, unsigned int height, unsigned char *out_rgba)
{
	const uint8_t *src = (const uint8_t *) comp;
	const int bpp = is_2bpp ? 2 : 4;
	const int ww = is_2bpp ? 8 : 4;
	const int wh = 4;
	unsigned int min_dim = is_2bpp ? PVRTC_MIN_DIM_2BPP : PVRTC_MIN_DIM_4BPP;
	unsigned int true_w, true_h;
	uint32_t words_x, words_y;
	int wx, wy;

	if (!comp || !out_rgba || !width || !height) return 0;

	/* 4bpp's smallest surface is 8x8, 2bpp's is 16x8; round up so small mip
	 * levels can still be decoded, then crop. */
	true_w = width < min_dim ? min_dim : (width + (unsigned) ww - 1) & ~((unsigned) ww - 1);
	true_h = height < wh ? (unsigned) wh : (height + (unsigned) wh - 1) & ~((unsigned) wh - 1);
	words_x = true_w / (uint32_t) ww;
	words_y = true_h / (uint32_t) wh;

	for (wy = -1; wy < (int) words_y - 1; wy++) {
		for (wx = -1; wx < (int) words_x - 1; wx++) {
			const int px[4] = { wx, wx + 1, wx, wx + 1 };
			const int py[4] = { wy, wy, wy + 1, wy + 1 };
			pvrtc_word w[4];
			pvrtc_pixel32 pixels[8 * 4];
			int k, x, y;

			for (k = 0; k < 4; k++) {
				size_t o = (size_t) pvrtc_twiddle(words_x, words_y,
						pvrtc_wrap(words_x, px[k]), pvrtc_wrap(words_y, py[k])) * 8u;
				w[k].modulation_data = (uint32_t) src[o + 0] | (uint32_t) src[o + 1] << 8 |
						       (uint32_t) src[o + 2] << 16 | (uint32_t) src[o + 3] << 24;
				w[k].color_data = (uint32_t) src[o + 4] | (uint32_t) src[o + 5] << 8 |
						  (uint32_t) src[o + 6] << 16 | (uint32_t) src[o + 7] << 24;
			}

			pvrtc_get_pixels(&w[0], &w[1], &w[2], &w[3], pixels, bpp);

			/* map the quadrants back to the four blocks (reference
			 * mapDecompressedData()), flipping to GL's bottom-up rows */
			for (y = 0; y < wh / 2; y++) {
				for (x = 0; x < ww / 2; x++) {
					unsigned int bx, by;
					const pvrtc_pixel32 *p;
					uint8_t *d;

					/* P: right-bottom quadrant */
					bx = (unsigned int) pvrtc_wrap(words_x, px[0]) * (unsigned) ww + (unsigned) x + (unsigned) (ww / 2);
					by = (unsigned int) pvrtc_wrap(words_y, py[0]) * (unsigned) wh + (unsigned) y + (unsigned) (wh / 2);
					p = &pixels[y * ww + x];
					if (bx < width && by < height) {
						d = out_rgba + (((size_t) (height - 1 - by) * width) + bx) * 4;
						d[0] = p->red; d[1] = p->green; d[2] = p->blue; d[3] = p->alpha;
					}

					/* Q: left-bottom */
					bx = (unsigned int) pvrtc_wrap(words_x, px[1]) * (unsigned) ww + (unsigned) x;
					by = (unsigned int) pvrtc_wrap(words_y, py[1]) * (unsigned) wh + (unsigned) y + (unsigned) (wh / 2);
					p = &pixels[y * ww + x + ww / 2];
					if (bx < width && by < height) {
						d = out_rgba + (((size_t) (height - 1 - by) * width) + bx) * 4;
						d[0] = p->red; d[1] = p->green; d[2] = p->blue; d[3] = p->alpha;
					}

					/* R: right-top */
					bx = (unsigned int) pvrtc_wrap(words_x, px[2]) * (unsigned) ww + (unsigned) x + (unsigned) (ww / 2);
					by = (unsigned int) pvrtc_wrap(words_y, py[2]) * (unsigned) wh + (unsigned) y;
					p = &pixels[(y + wh / 2) * ww + x];
					if (bx < width && by < height) {
						d = out_rgba + (((size_t) (height - 1 - by) * width) + bx) * 4;
						d[0] = p->red; d[1] = p->green; d[2] = p->blue; d[3] = p->alpha;
					}

					/* S: left-top */
					bx = (unsigned int) pvrtc_wrap(words_x, px[3]) * (unsigned) ww + (unsigned) x;
					by = (unsigned int) pvrtc_wrap(words_y, py[3]) * (unsigned) wh + (unsigned) y;
					p = &pixels[(y + wh / 2) * ww + x + ww / 2];
					if (bx < width && by < height) {
						d = out_rgba + (((size_t) (height - 1 - by) * width) + bx) * 4;
						d[0] = p->red; d[1] = p->green; d[2] = p->blue; d[3] = p->alpha;
					}
				}
			}
		}
	}
	return 1;
}
