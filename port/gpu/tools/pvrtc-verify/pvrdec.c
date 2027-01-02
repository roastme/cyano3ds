/* pvrdec.c - host test harness: decode an Angry Birds .pvr with our own
 * nova_pvrtc_decompress() and dump PPM / raw RGBA for comparison.
 *
 * container (see 2026-11-12k):  52-byte header, format = flags & 0xFF at 0x10
 *   0x18 = PVRTC2, 0x19 = PVRTC4, 0x36 = ETC1 (not decoded here)
 *   plus 0x10..0x13 = RGBA4444/5551/8888/RGB565 raw.
 *
 * usage: pvrdec IN.pvr OUT.ppm [OUT.raw]
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

int nova_pvrtc_decompress(const void *comp, int is_2bpp,
			  unsigned int width, unsigned int height, unsigned char *out_rgba);

static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24; }

int main(int argc, char **argv)
{
	FILE *f;
	uint8_t *buf, *rgba;
	long size;
	uint32_t w, h, fmt, mips;
	int is2;

	if (argc < 3) { fprintf(stderr, "usage: %s IN.pvr OUT.ppm [OUT.raw]\n", argv[0]); return 2; }
	f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 1; }
	fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
	buf = malloc((size_t) size);
	if (fread(buf, 1, (size_t) size, f) != (size_t) size) { fprintf(stderr, "short read\n"); return 1; }
	fclose(f);
	if (size < 52 || memcmp(buf + 44, "PVR!", 4) != 0) {
		fprintf(stderr, "%s: not a PVR v2 container\n", argv[1]);
		return 1;
	}
	h = u32(buf + 0x04); w = u32(buf + 0x08); mips = u32(buf + 0x0c);
	fmt = u32(buf + 0x10) & 0xFF;
	printf("%s: %ux%u fmt=0x%02X mips=%u size=%ld\n", argv[1], w, h, fmt, mips, size);
	if (fmt != 0x18 && fmt != 0x19) { fprintf(stderr, "not PVRTC (fmt 0x%02X)\n", fmt); return 1; }
	is2 = (fmt == 0x18);

	rgba = calloc((size_t) w * h, 4);
	if (!nova_pvrtc_decompress(buf + 52, is2, w, h, rgba)) { fprintf(stderr, "decode failed\n"); return 1; }

	f = fopen(argv[2], "wb");
	fprintf(f, "P6\n%u %u\n255\n", w, h);
	for (uint32_t y = 0; y < h; y++)		/* decoder output is bottom-up */
		for (uint32_t x = 0; x < w; x++) {
			const uint8_t *p = rgba + ((size_t)(h - 1 - y) * w + x) * 4;
			fwrite(p, 1, 3, f);
		}
	fclose(f);

	if (argc > 3) {
		/* bottom-up rows, exactly what glTexImage2D would receive */
		f = fopen(argv[3], "wb");
		fwrite(rgba, 1, (size_t) w * h * 4, f);
		fclose(f);
	}
	free(rgba);
	free(buf);
	return 0;
}
