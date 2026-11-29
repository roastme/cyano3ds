/* etc1exp.c - figure out in which order the guest's "ETC1" payload arrives.
 *
 * Input: the PICA texture storage as it sits in FCRAM (dumped with b3ctl),
 * which is what the driver wrote after nova_etc1_retile().  We reconstruct the
 * app's source payload (inverse of that permutation) and then decode it under
 * different block orders, writing one PPM per hypothesis.
 *
 * usage: etc1exp STORAGE.bin WIDTH [outprefix]
 *   outprefix-lin.ppm    source blocks in raster order  (what the driver assumes)
 *   outprefix-morton.ppm source blocks in Morton order   (if the iOS->Android
 *                                                         shim re-encoded PVRTC
 *                                                         block order)
 *   outprefix-raw.ppm    storage as-is, read linearly    (the old memcpy bug)
 *   outprefix-store.ppm  storage read with its own tiling (must look correct)
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

static const int etc1_mod[8][4] = {
	{ 2, 8, -2, -8 }, { 5, 17, -5, -17 }, { 9, 29, -9, -29 }, { 13, 42, -13, -42 },
	{ 18, 60, -18, -60 }, { 24, 80, -24, -80 }, { 33, 106, -33, -106 }, { 47, 183, -47, -183 }
};

static int clampi(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static void decode_block(const uint8_t *b, uint8_t px[4][4][3])
{
	const int diff = (b[3] & 2) != 0, flip = (b[3] & 1) != 0;
	int c[2][3], k, x, y;
	if (diff) {
		for (k = 0; k < 3; k++) {
			int base = b[k] >> 3, d = b[k] & 7;
			if (d > 3) d -= 8;
			int c2 = (base + d) & 31;
			c[0][k] = (base << 3) | (base >> 2);
			c[1][k] = (c2 << 3) | (c2 >> 2);
		}
	} else {
		for (k = 0; k < 3; k++) { c[0][k] = (b[k] >> 4) * 17; c[1][k] = (b[k] & 15) * 17; }
	}
	const int table[2] = { (b[3] >> 5) & 7, (b[3] >> 2) & 7 };
	const uint32_t bits = (uint32_t) b[4] << 24 | (uint32_t) b[5] << 16 | (uint32_t) b[6] << 8 | b[7];
	for (y = 0; y < 4; y++) {
		for (x = 0; x < 4; x++) {
			const int sub = flip ? (y >= 2) : (x >= 2);
			const int kk = x * 4 + y;
			const int idx = (((bits >> (kk + 16)) & 1) << 1) | ((bits >> kk) & 1);
			const int m = etc1_mod[table[sub]][idx];
			px[y][x][0] = (uint8_t) clampi(c[sub][0] + m);
			px[y][x][1] = (uint8_t) clampi(c[sub][1] + m);
			px[y][x][2] = (uint8_t) clampi(c[sub][2] + m);
		}
	}
}

static void write_ppm(const char *path, const uint8_t *rgb, int w, int h)
{
	FILE *f = fopen(path, "wb");
	fprintf(f, "P6\n%d %d\n255\n", w, h);
	fwrite(rgb, 1, (size_t) w * h * 3, f);
	fclose(f);
}

/* storage is top-down (row 0 = top image row); the source is bottom-up */
static void blit_block(uint8_t *rgb, int w, int h, int bx, int by, const uint8_t blk[4][4][3])
{
	int x, y;
	for (y = 0; y < 4; y++) {
		int py = by * 4 + y;
		if (py >= h) continue;
		for (x = 0; x < 4; x++) {
			int px = bx * 4 + x;
			if (px >= w) continue;
			uint8_t *d = rgb + ((size_t) py * w + px) * 3;
			d[0] = blk[y][x][0]; d[1] = blk[y][x][1]; d[2] = blk[y][x][2];
		}
	}
}

static uint32_t twiddle(uint32_t xs, uint32_t ys, uint32_t xp, uint32_t yp)
{
	uint32_t min_dim = xs, max_value = yp, t = 0, src = 1, dst = 1;
	int shift = 0;
	if (ys < xs) { min_dim = ys; max_value = xp; }
	while (src < min_dim) {
		if (yp & src) t |= dst;
		if (xp & src) t |= (dst << 1);
		src <<= 1; dst <<= 2; shift++;
	}
	return t | ((max_value >> shift) << (2 * shift));
}

int main(int argc, char **argv)
{
	FILE *f;
	uint8_t *store, *src, *rgb;
	long size;
	int w, h, bw, bh, x, y;

	if (argc < 3) { fprintf(stderr, "usage: %s STORAGE.bin WIDTH [prefix]\n", argv[0]); return 2; }
	w = atoi(argv[2]); h = w;
	const char *prefix = argc > 3 ? argv[3] : "/tmp/etc1";

	f = fopen(argv[1], "rb");
	fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
	store = malloc((size_t) size);
	if (fread(store, 1, (size_t) size, f) != (size_t) size) return 1;
	fclose(f);

	bw = w / 4; bh = h / 4;
	src = calloc((size_t) bw * bh, 8);
	rgb = calloc((size_t) w * h, 3);

	/* inverse of nova_etc1_retile(): dst(dby, sbx) -> src(sbx, sby) */
	{
		int pot_tw = w / 8, pot_bh = h / 4;
		for (int sby = 0; sby < bh; sby++) {
			for (int sbx = 0; sbx < bw; sbx++) {
				int dby = pot_bh - 1 - sby;
				size_t off = (size_t) (((dby >> 1) * pot_tw + (sbx >> 1)) * 4 + ((dby & 1) * 2 + (sbx & 1))) * 8;
				memcpy(src + ((size_t) sby * bw + sbx) * 8, store + off, 8);
			}
		}
	}
	/* the recovered source should start with the byte pattern the driver logged */

	/* A: source blocks in raster order, bottom-up (driver's assumption) */
	for (y = 0; y < h; y++) memset(rgb + (size_t) y * w * 3, 0, (size_t) w * 3);
	for (int by = 0; by < bh; by++) {
		for (int bx = 0; bx < bw; bx++) {
			uint8_t blk[4][4][3];
			decode_block(src + ((size_t) by * bw + bx) * 8, blk);
			blit_block(rgb, w, h, bx, bh - 1 - by, blk);	/* source row 0 = bottom */
		}
	}
	{
		char p[512]; snprintf(p, sizeof(p), "%s-lin.ppm", prefix); write_ppm(p, rgb, w, h);
	}

	/* B: source blocks in Morton order, bottom-up */
	memset(rgb, 0, (size_t) w * h * 3);
	for (y = 0; y < bh; y++) {
		for (x = 0; x < bw; x++) {
			uint8_t blk[4][4][3];
			size_t idx = (size_t) twiddle((uint32_t) bw, (uint32_t) bh, (uint32_t) x, (uint32_t) y);
			decode_block(src + idx * 8, blk);
			blit_block(rgb, w, h, x, bh - 1 - y, blk);
		}
	}
	{
		char p[512]; snprintf(p, sizeof(p), "%s-morton.ppm", prefix); write_ppm(p, rgb, w, h);
	}

	/* C: storage bytes read as linear blocks (the old memcpy behaviour) */
	memset(rgb, 0, (size_t) w * h * 3);
	for (y = 0; y < bh; y++) {
		for (x = 0; x < bw; x++) {
			uint8_t blk[4][4][3];
			decode_block(store + ((size_t) y * bw + x) * 8, blk);
			blit_block(rgb, w, h, x, y, blk);
		}
	}
	{
		char p[512]; snprintf(p, sizeof(p), "%s-raw.ppm", prefix); write_ppm(p, rgb, w, h);
	}

	free(src); free(rgb); free(store);
	return 0;
}
