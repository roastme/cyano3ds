/* enc_check.c - host harness: prove the SHIPPED C encoder (test/pvrtc_enc.h)
 * produces byte-identical blobs to the python encoder (tmp/pvrtc/enc.py)
 * whose output was verified against Imagination's reference decoder.
 *
 * usage: enc_check OUTDIR [W H]   -> writes pvrtc4-c.bin / pvrtc2-c.bin and
 *                                     exits 1 on mismatch with pvrtc{4,2}-W.bin
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pvrtc_enc.h"

static unsigned char *read_file(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	unsigned char *buf;
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	*len = (size_t) ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = malloc(*len);
	if (fread(buf, 1, *len, f) != *len) { fclose(f); free(buf); return NULL; }
	fclose(f);
	return buf;
}

static int check(const char *out_dir, int w, int h, int two_bpp)
{
	char path_py[512], path_c[512];
	size_t need_py, len_py;
	unsigned char *py, *c;
	const char *tag = two_bpp ? "pvrtc2" : "pvrtc4";
	int bad = 0;

	snprintf(path_py, sizeof path_py, "%s/%s-%d.bin", out_dir, tag, w);
	snprintf(path_c, sizeof path_c, "%s/%s-c.bin", out_dir, tag);
	py = read_file(path_py, &len_py);
	if (!py) { fprintf(stderr, "missing %s\n", path_py); return 1; }
	need_py = two_bpp ? (size_t) w * h / 4 : (size_t) w * h / 2;
	if (len_py != need_py) {
		fprintf(stderr, "%s python size %zu != %zu\n", tag, len_py, need_py);
		free(py);
		return 1;
	}
	c = malloc(need_py);
	paint_pvrtc(c, w, h, two_bpp);
	if (memcmp(c, py, need_py) != 0) {
		size_t i, first = 0;
		for (i = 0; i < need_py; i++) if (c[i] != py[i]) { first = i; break; }
		fprintf(stderr, "FAIL %s-%d: C != python, first diff at byte %zu "
		        "(c=%02x py=%02x)\n", tag, w, first, c[first], py[first]);
		bad = 1;
	} else {
		printf("OK   %s-%d: C encoder byte-identical to python (%zu bytes)\n",
		       tag, w, need_py);
	}
	{
		FILE *f = fopen(path_c, "wb");
		if (f) { fwrite(c, 1, need_py, f); fclose(f); }
	}
	free(c);
	free(py);
	return bad;
}

int main(int argc, char **argv)
{
	const char *out_dir = argc > 1 ? argv[1] : ".";
	int w = argc > 2 ? atoi(argv[2]) : 64;
	int h = argc > 3 ? atoi(argv[3]) : 64;
	int bad = 0;

	bad |= check(out_dir, w, h, 0);
	bad |= check(out_dir, w, h, 1);
	return bad;
}
