/* etc1src.c - decode a raw ETC1 payload (what the guest hands the driver) under
 * several block-order hypotheses and write one PPM each, to settle by eye
 * which order the iOS-on-Android shim actually produced.
 *
 * usage: etc1src PAYLOAD.bin WIDTH HEIGHT PREFIX
 *   PREFIX-raster.ppm  blocks raster, source row 0 = bottom (GL order)
 *   PREFIX-top.ppm     blocks raster, source row 0 = top
 *   PREFIX-morton.ppm  blocks in Morton order over the image, row 0 = bottom
 *   PREFIX-trans.ppm   blocks raster transposed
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

static void decode_block(const uint8_t *b, uint8_t px[16][3])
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
	{
		const int table[2] = { (b[3] >> 5) & 7, (b[3] >> 2) & 7 };
		const uint32_t bits = (uint32_t) b[4] << 24 | (uint32_t) b[5] << 16 | (uint32_t) b[6] << 8 | b[7];
		for (y = 0; y < 4; y++) {
			for (x = 0; x < 4; x++) {
				const int sub = flip ? (y >= 2) : (x >= 2);
				const int kk = x * 4 + y;
				const int idx = (((bits >> (kk + 16)) & 1) << 1) | ((bits >> kk) & 1);
				const int m = etc1_mod[table[sub]][idx];
				px[y * 4 + x][0] = (uint8_t) clampi(c[sub][0] + m);
				px[y * 4 + x][1] = (uint8_t) clampi(c[sub][1] + m);
				px[y * 4 + x][2] = (uint8_t) clampi(c[sub][2] + m);
			}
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

static void write_ppm(const char *path, const uint8_t *rgb, int w, int h)
{
	FILE *f = fopen(path, "wb");
	fprintf(f, "P6\n%d %d\n255\n", w, h);
	fwrite(rgb, 1, (size_t) w * h * 3, f);
	fclose(f);
}

/* blit a decoded 4x4 block at block coords (bx,by), row0bottom selected */
static void blit(uint8_t *rgb, int w, int h, int bx, int by, const uint8_t px[16][3], int flip_y)
{
	int x, y;
	for (y = 0; y < 4; y++) {
		int py = flip_y ? (h - 1 - (by * 4 + y)) : (by * 4 + y);
		if (py < 0 || py >= h) continue;
		for (x = 0; x < 4; x++) {
			int px_x = bx * 4 + x;
			if (px_x >= w) continue;
			memcpy(rgb + ((size_t) py * w + px_x) * 3, px[y * 4 + x], 3);
		}
	}
}

int main(int argc, char **argv)
{
	FILE *f;
	uint8_t *src, *rgb;
	long size;
	int w, h, bw, bh, x, y;
	const char *prefix;
	char path[512];

	if (argc < 5) { fprintf(stderr, "usage: %s PAYLOAD W H PREFIX\n", argv[0]); return 2; }
	w = atoi(argv[2]); h = atoi(argv[3]); prefix = argv[4];
	f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 1; }
	fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
	src = malloc((size_t) size);
	if (fread(src, 1, (size_t) size, f) != (size_t) size) return 1;
	fclose(f);
	bw = w / 4; bh = h / 4;
	if ((size_t) bw * bh * 8 > (size_t) size) { fprintf(stderr, "payload too small\n"); return 1; }
	rgb = malloc((size_t) w * h * 3);

	/* raster, GL order (source row 0 = bottom) */
	memset(rgb, 0, (size_t) w * h * 3);
	for (y = 0; y < bh; y++)
		for (x = 0; x < bw; x++) {
			uint8_t px[16][3];
			decode_block(src + ((size_t) y * bw + x) * 8, px);
			blit(rgb, w, h, x, y, px, 0);
		}
	snprintf(path, sizeof(path), "%s-raster.ppm", prefix); write_ppm(path, rgb, w, h);

	/* raster, row 0 = top of the image */
	memset(rgb, 0, (size_t) w * h * 3);
	for (y = 0; y < bh; y++)
		for (x = 0; x < bw; x++) {
			uint8_t px[16][3];
			decode_block(src + ((size_t) y * bw + x) * 8, px);
			blit(rgb, w, h, x, y, px, 1);
		}
	snprintf(path, sizeof(path), "%s-top.ppm", prefix); write_ppm(path, rgb, w, h);

	/* Morton block order */
	memset(rgb, 0, (size_t) w * h * 3);
	for (y = 0; y < bh; y++)
		for (x = 0; x < bw; x++) {
			uint8_t px[16][3];
			uint32_t idx = twiddle((uint32_t) bw, (uint32_t) bh, (uint32_t) x, (uint32_t) y);
			decode_block(src + (size_t) idx * 8, px);
			blit(rgb, w, h, x, y, px, 0);
		}
	snprintf(path, sizeof(path), "%s-morton.ppm", prefix); write_ppm(path, rgb, w, h);

	/* column-major source (block columns one after another) */
	memset(rgb, 0, (size_t) w * h * 3);
	for (y = 0; y < bh; y++)
		for (x = 0; x < bw; x++) {
			uint8_t px[16][3];
			decode_block(src + ((size_t) x * bh + y) * 8, px);
			blit(rgb, w, h, x, y, px, 0);
		}
	snprintf(path, sizeof(path), "%s-colmajor.ppm", prefix); write_ppm(path, rgb, w, h);

	/* source already in PICA tile order (8x8 tiles raster, 4 blocks Z) */
	memset(rgb, 0, (size_t) w * h * 3);
	for (y = 0; y < bh; y++)
		for (x = 0; x < bw; x++) {
			uint8_t px[16][3];
			int dby = bh - 1 - y;		/* storage row 0 = top image row */
			size_t idx = (size_t) (((dby >> 1) * (w / 8) + (x >> 1)) * 4 + ((dby & 1) * 2 + (x & 1)));
			decode_block(src + idx * 8, px);
			blit(rgb, w, h, x, y, px, 0);
		}
	snprintf(path, sizeof(path), "%s-astiled.ppm", prefix); write_ppm(path, rgb, w, h);

	/* transposed raster */
	memset(rgb, 0, (size_t) w * h * 3);
	for (y = 0; y < bh; y++)
		for (x = 0; x < bw; x++) {
			uint8_t px[16][3];
			decode_block(src + ((size_t) y * bw + x) * 8, px);
			/* swap block coords of a square image */
			blit(rgb, w, h, y, x, px, 0);
		}
	snprintf(path, sizeof(path), "%s-trans.ppm", prefix); write_ppm(path, rgb, w, h);

	free(rgb); free(src);
	return 0;
}
