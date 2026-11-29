/* etctest.c - self-checking GPU path test that runs as a plain binary in the
 * guest (pushed over the console UART, run from /data) and prints ASCII.
 *
 * Why an FBO: while Android is up, SurfaceFlinger owns the display and a
 * second process drawing into the shim's screen target is never visible, and
 * glReadPixels of the screen target is not reliable from here.  Rendering into
 * a texture-backed framebuffer and reading *that* exercises the same texture
 * upload / TEV / raster path an app uses, with a result we can print.
 *
 * Cases:
 *   1. ETC1 320x240 (thirds + top quarter + corner markers) drawn 1:1
 *   2. RGBA8 512x1024 odd-shape texture (diagonal bars) drawn 1:1 -- the shape
 *      class that 12j's list still has open (1024x512 / 512x1024 / 256x512)
 *   3. scissor clipping (two 48x48 boxes: bottom-left white, top-left green)
 *   4. PVRTC1 64x64, 4bpp then 2bpp, 8 probes at the offline-verified region
 *      centres (tmp/pvrtc/verify.py PROBES, verbatim - the 2bpp boundary
 *      blend differs between shim and refdec at 0fa338e, so only the centres
 *      where both decoders agree with the intent are judged)
 *   5. texture-arena OOM baseline: upload RGBA8 until the shim's arena
 *      refuses, then check (a) GL_OUT_OF_MEMORY drains cleanly through
 *      glGetError, (b) textures resident BEFORE the OOM still render their
 *      known colours, (c) glDeleteTextures of a chunk + one fresh upload
 *      succeeds (arena reclaimed).  Baseline probe only - no eviction.
 *      Run as `etctest 5` (or `etctest oom`); deliberately NOT in `all`
 *      because it exhausts the arena.
 *   6. the same clean-failure checks WITH LRU eviction engaged: the
 *      texture cache directory is set (case 5 leaves it unset on purpose),
 *      so every upload is disk-backed and evictable; after the arena
 *      fills, keep uploading WITHOUT deleting anything and require (a) the
 *      [NOVA] LRU evict pass to free storage so new uploads succeed,
 *      (b) an evicted resident to lazy-reload and still render its
 *      original colour, (c) all of case 5's clean-failure checks to hold.
 *      Run as `etctest 6` (or `etctest oom2`); also NOT in `all`.
 *
 * usage: etctest [1|2|3|4|5|6|all]
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <3ds.h>
#include <citro3d.h>
#include <GL/gl.h>
#include <NovaGL.h>
#include "pvrtc_enc.h"

/* NovaGL.h defines only the 4bpp PVRTC tokens (0x8C00/0x8C02); the 2bpp one
 * needs a local define (verified against state.c COMPRESSED_TEXTURE_FORMATS). */
#ifndef GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG
#define GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG 0x8C01
#endif

#define FB_W 320
#define FB_H 240

typedef struct { float x, y, z, u, v; unsigned int color; } Vertex;

static unsigned int make_color(unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
	return (a << 24) | (b << 16) | (g << 8) | r;
}

static GLuint make_fbo(int w, int h, GLuint *tex_out)
{
	GLuint fbo = 0, tex = 0;
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	printf("etctest: fbo=%u tex=%u status=%04X err=%d\n", fbo, tex,
	       (unsigned) glCheckFramebufferStatus(GL_FRAMEBUFFER), (int) glGetError());
	*tex_out = tex;
	return fbo;
}

static void draw_quad(GLuint texid, float u1, float v1)
{
	Vertex quad[4] = {
		{ -1.0f, 1.0f, 0.0f, 0.0f, 0.0f, make_color(255, 255, 255, 255) },
		{ 1.0f, 1.0f, 0.0f, u1, 0.0f, make_color(255, 255, 255, 255) },
		{ -1.0f, -1.0f, 0.0f, 0.0f, v1, make_color(255, 255, 255, 255) },
		{ 1.0f, -1.0f, 0.0f, u1, v1, make_color(255, 255, 255, 255) },
	};
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, texid);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glVertexPointer(3, GL_FLOAT, sizeof(Vertex), &quad[0].x);
	glTexCoordPointer(2, GL_FLOAT, sizeof(Vertex), &quad[0].u);
	glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(Vertex), &quad[0].color);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
}

static char classify(unsigned char r, unsigned char g, unsigned char b)
{
	const int hi = 140, lo = 40;
	if (r > hi && g > hi && b > hi) return 'W';
	if (r > hi && g > hi) return 'Y';
	if (g > hi && b > hi) return 'C';
	if (r > hi && b > hi) return 'M';
	if (r > 110 && r > g + 40) return 'R';
	if (g > 110 && g > b + 40) return 'G';
	if (b > 110 && b > r + 40) return 'B';
	if (r < lo && g < lo && b < lo) return '.';
	if (r < lo && g < lo) return 'b';
	if (g < lo && b < lo) return 'r';
	if (r < lo && b < lo) return 'g';
	return '-';
}

static void dump_rgba(const char *tag, const unsigned char *px, int w, int h)
{
	int x, y;
	printf("etctest: [%s] %dx%d readback (GL row 0 = bottom)\n", tag, w, h);
	for (y = h - 1; y >= 0; y -= 6) {
		char line[200];
		int k = 0;
		for (x = 0; x < w; x += 4) {
			const unsigned char *p = px + ((size_t) y * w + x) * 4;
			line[k++] = classify(p[0], p[1], p[2]);
		}
		line[k] = 0;
		printf("|%s|\n", line);
	}
}

/* ---- case 1: ETC1 320x240 pattern ------------------------------------- */
static void put_block(unsigned char *dst, unsigned char r, unsigned char g, unsigned char b)
{
	/* ETC1 blocks are 64-bit words whose LOW 32 bits are the per-texel
	 * modulation indices and whose HIGH 32 bits are the base-colour header
	 * (R1R2 in the most significant byte, then G1G2, B1B2, then
	 * table1/table2/diff/flip in the least significant byte).  Stored on a
	 * little-endian machine that means: bytes 0..3 = indices, bytes 4..7 =
	 * header.  The old code wrote the header FIRST, so every decoder read
	 * "individual mode, colour 0" and the whole texture came out black -
	 * which is also why GLTest cell 7 (same mistake) was black. */
	unsigned char r4 = r >> 4, g4 = g >> 4, b4 = b >> 4;
	dst[0] = dst[1] = dst[2] = dst[3] = 0x00;	/* all modulation indices 0 */
	dst[4] = 0x00;			/* table 0/0, individual mode, no flip */
	dst[5] = (unsigned char) ((b4 << 4) | b4);
	dst[6] = (unsigned char) ((g4 << 4) | g4);
	dst[7] = (unsigned char) ((r4 << 4) | r4);
}

static void paint_etc1(unsigned char *tex, int w, int h)
{
	const int bw = w / 4, bh = h / 4;
	int bx, by;
	for (by = 0; by < bh; by++) {
		for (bx = 0; bx < bw; bx++) {
			unsigned char r = 32, g = 32, b = 32;
			if (bx < bw / 3) { r = 200; g = 20; b = 20; }
			else if (bx < 2 * bw / 3) { r = 20; g = 200; b = 20; }
			else { r = 20; g = 20; b = 200; }
			if (by < bh / 4) { r = 220; g = 220; b = 220; }	/* top quarter white */
			if (bx < 2 && by < 2) { r = 230; g = 230; b = 30; }
			else if (bx >= bw - 2 && by < 2) { r = 30; g = 230; b = 230; }
			else if (bx < 2 && by >= bh - 2) { r = 230; g = 30; b = 230; }
			else if (bx >= bw - 2 && by >= bh - 2) { r = 250; g = 250; b = 250; }
			put_block(tex + (by * bw + bx) * 8, r, g, b);
		}
	}
}

static void case_etc1(void)
{
	static unsigned char tex[320 * 240 / 2];
	static unsigned char px[FB_W * FB_H * 4];
	GLuint fbo, ctex, tid = 0;

	paint_etc1(tex, 320, 240);
	fbo = make_fbo(FB_W, FB_H, &ctex);
	glViewport(0, 0, FB_W, FB_H);
	glMatrixMode(GL_PROJECTION); glLoadIdentity();
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);

	glGenTextures(1, &tid);
	glBindTexture(GL_TEXTURE_2D, tid);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_ETC1_RGB8_OES, 320, 240, 0, 320 * 240 / 2, tex);
	printf("etctest: [etc1] upload err=%d\n", (int) glGetError());
	draw_quad(tid, 1.0f, 1.0f);
	printf("etctest: [etc1] drawn err=%d\n", (int) glGetError());

	memset(px, 0, sizeof(px));
	glReadPixels(0, 0, FB_W, FB_H, GL_RGBA, GL_UNSIGNED_BYTE, px);
	printf("etctest: [etc1] read err=%d\n", (int) glGetError());
	dump_rgba("etc1", px, FB_W, FB_H);

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &ctex);
}

/* ---- case 2: RGBA8 odd-shape upload (512x1024) ------------------------ */
static void case_oddshape(void)
{
	static unsigned char src[512 * 1024 * 4];
	static unsigned char px[256 * 512 * 4];
	GLuint fbo, ctex, tid = 0;
	int x, y;

	/* vertical-horizontal gradient with a white diagonal: a row/column stride
	 * error turns it into bands or a shear, which the ASCII dump shows. */
	for (y = 0; y < 1024; y++) {
		for (x = 0; x < 512; x++) {
			unsigned char *p = src + ((size_t) y * 512 + x) * 4;
			p[0] = (unsigned char) (x * 255 / 511);
			p[1] = (unsigned char) (y * 255 / 1023);
			p[2] = (unsigned char) (((x >> 5) + (y >> 5)) & 1 ? 200 : 20);
			p[3] = 255;
			if (abs(x * 2 - y) < 12) { p[0] = p[1] = p[2] = 255; }
		}
	}

	/* draw the 512x1024 texture into a 256x512 FBO so the whole surface is
	 * covered 1:1 with no clipping */
	fbo = make_fbo(256, 512, &ctex);
	glViewport(0, 0, 256, 512);
	glMatrixMode(GL_PROJECTION); glLoadIdentity();
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);

	glGenTextures(1, &tid);
	glBindTexture(GL_TEXTURE_2D, tid);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 512, 1024, 0, GL_RGBA, GL_UNSIGNED_BYTE, src);
	printf("etctest: [odd512x1024] upload err=%d\n", (int) glGetError());
	draw_quad(tid, 1.0f, 1.0f);
	printf("etctest: [odd512x1024] drawn err=%d\n", (int) glGetError());

	memset(px, 0, sizeof(px));
	glReadPixels(0, 0, 256, 512, GL_RGBA, GL_UNSIGNED_BYTE, px);
	printf("etctest: [odd512x1024] read err=%d\n", (int) glGetError());
	{
		/* print a coarse grid of "is the blue checker where it should be" */
		int gx, gy;
		printf("etctest: [odd512x1024] checker (1 = blue) + white diagonal (X)\n");
		for (gy = 0; gy < 32; gy++) {
			char line[80];
			int k = 0;
			for (gx = 0; gx < 32; gx++) {
				const unsigned char *p = px + (((size_t) (511 - gy * 16) * 256) + gx * 8) * 4;
				int blue = p[2] > 120 && p[2] > p[0] + 60;
				int white = p[0] > 220 && p[1] > 220 && p[2] > 220;
				line[k++] = white ? 'X' : blue ? '#' : '.';
			}
			line[k] = 0;
			printf("|%s|\n", line);
		}
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &ctex);
}

/* ---- case 3: scissor clipping (GLTest cell C) --------------------------
 * Cell C on the Android side came out with its scissored pass covering the
 * whole band, which can mean either "glScissor ignored" or "box in the wrong
 * place".  This case draws into an FBO (no tilt / present involved) so it
 * separates the two: pass 1 puts a white rect in the BOTTOM-left of GL
 * coordinates, pass 2 a green rect in the TOP-left.  Both are 48x48, so the
 * ASCII map shows position, size and y-orientation at once.
 */
static void draw_solid_quad(float r, float g, float b, float a)
{
	Vertex quad[4] = {
		{ -1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 0 },
		{  1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 0 },
		{ -1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0 },
		{  1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0 },
	};
	glDisable(GL_TEXTURE_2D);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(3, GL_FLOAT, sizeof(Vertex), &quad[0].x);
	glColor4f(r, g, b, a);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glDisableClientState(GL_VERTEX_ARRAY);
}

static void case_scissor(void)
{
	static unsigned char px[FB_W * FB_H * 4];
	GLuint fbo, ctex;

	fbo = make_fbo(FB_W, FB_H, &ctex);
	glViewport(0, 0, FB_W, FB_H);
	glMatrixMode(GL_PROJECTION); glLoadIdentity();
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_BLEND);
	glDisable(GL_DEPTH_TEST);

	/* pass 1: WHITE box at (8,8) 48x48 in GL window coords (y up) */
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST);
	glScissor(8, 8, 48, 48);
	printf("etctest: [scissor] pass1 white box=(8,8,48,48) err=%d\n", (int) glGetError());
	draw_solid_quad(1, 1, 1, 1);
	glDisable(GL_SCISSOR_TEST);

	/* pass 2: green box at (8, H-56) 48x48, i.e. the TOP-left */
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST);
	glScissor(8, FB_H - 56, 48, 48);
	printf("etctest: [scissor] pass2 green box=(8,%d,48,48) err=%d\n",
	       FB_H - 56, (int) glGetError());
	draw_solid_quad(0, 1, 0, 1);
	glDisable(GL_SCISSOR_TEST);

	memset(px, 0, sizeof(px));
	glReadPixels(0, 0, FB_W, FB_H, GL_RGBA, GL_UNSIGNED_BYTE, px);
	printf("etctest: [scissor] read err=%d\n", (int) glGetError());
	dump_rgba("scissor", px, FB_W, FB_H);

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &ctex);
}

/* ---- case 4: PVRTC1 64x64 (4bpp + 2bpp) ------------------------------ */
/* Probe table copied VERBATIM from tmp/pvrtc/verify.py (PROBES): the 8
 * region centres per bpp that offline verification proved
 * intent == ours == refdec for a 64x64 texture.  Moving a probe or resizing
 * the texture invalidates that proof - re-run verify.py first. */
static const struct { const char *name; int tx, ty; } pvrtc_probes[8] = {
	{ "white-quarter", 32,  8 },
	{ "red-third",     10, 32 },
	{ "green-third",   32, 32 },
	{ "blue-third",    52, 32 },
	{ "yellow-TL",      4,  4 },
	{ "cyan-TR",       58,  4 },
	{ "magenta-BL",     4, 59 },
	{ "white-BR",      58, 59 },
};

/* Expected class at a probe: same intent computation as verify.py's
 * intent_cls() = classify(pattern_color(word of that texel)). */
static char pvrtc_intent(int two_bpp, int tx, int ty)
{
	int ww = two_bpp ? 8 : 4;
	int words_x = 64 / ww, words_y = 64 / 4;
	int r, g, b;

	pvrtc_pattern_color(64, 64, tx / ww, ty / 4, words_x, words_y, ww, 4,
	                    &r, &g, &b);
	return classify((unsigned char) r, (unsigned char) g, (unsigned char) b);
}

/* Upload + draw + read back one 64x64 PVRTC texture into a 64x64 FBO (1:1,
 * NEAREST + CLAMP_TO_EDGE), dump the ASCII map and probe the 8 region
 * centres.  Returns the number of failed probes. */
static int run_pvrtc(int two_bpp)
{
	static unsigned char tex[64 * 64 / 2];	/* 4bpp size covers 2bpp too */
	static unsigned char px[64 * 64 * 4];
	const char *tag = two_bpp ? "pvrtc2" : "pvrtc4";
	int fmt = two_bpp ? GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG
	                   : GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG;
	int size = two_bpp ? 64 * 64 / 4 : 64 * 64 / 2;
	GLuint fbo, ctex, tid = 0;
	int fails = 0, i;

	paint_pvrtc(tex, 64, 64, two_bpp);
	fbo = make_fbo(64, 64, &ctex);
	glViewport(0, 0, 64, 64);
	glMatrixMode(GL_PROJECTION); glLoadIdentity();
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);

	glGenTextures(1, &tid);
	glBindTexture(GL_TEXTURE_2D, tid);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glCompressedTexImage2D(GL_TEXTURE_2D, 0, fmt, 64, 64, 0, size, tex);
	printf("etctest: [%s] upload err=%d size=%d\n", tag,
	       (int) glGetError(), size);
	draw_quad(tid, 1.0f, 1.0f);
	printf("etctest: [%s] drawn err=%d\n", tag, (int) glGetError());

	memset(px, 0, sizeof(px));
	glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
	printf("etctest: [%s] read err=%d\n", tag, (int) glGetError());
	dump_rgba(tag, px, 64, 64);

	/* dump_rgba prints GL row h-1 first (= screen top), and screen row ty
	 * is GL row (63 - ty): same offset verify.py uses for its PPM. */
	for (i = 0; i < 8; i++) {
		int tx = pvrtc_probes[i].tx, ty = pvrtc_probes[i].ty;
		const unsigned char *p = px + (((size_t) (63 - ty) * 64) + tx) * 4;
		char want = pvrtc_intent(two_bpp, tx, ty);
		char got = classify(p[0], p[1], p[2]);
		int ok = (want == got);

		fails += !ok;
		printf("etctest: [%s] probe %-14s (%2d,%2d) want=%c got=%c %s\n",
		       tag, pvrtc_probes[i].name, tx, ty, want, got,
		       ok ? "OK" : "FAIL");
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &ctex);
	glDeleteTextures(1, &tid);
	return fails;
}

static void case_pvrtc(void)
{
	const char *ext = (const char *) glGetString(GL_EXTENSIONS);
	int has_ext = (ext != NULL) &&
	              (strstr(ext, "GL_IMG_texture_compression_pvrtc") != NULL);
	int f4, f2;

	printf("etctest: [pvrtc] ext GL_IMG_texture_compression_pvrtc=%s%s\n",
	       has_ext ? "yes" : "no", ext ? "" : " (glGetString=NULL)");
	f4 = run_pvrtc(0);
	f2 = run_pvrtc(1);
	printf("etctest: [pvrtc] SUMMARY ext=%s 4bpp probes %d/8 "
	       "2bpp probes %d/8 => %s\n",
	       has_ext ? "yes" : "no", 8 - f4, 8 - f2,
	       (has_ext && f4 == 0 && f2 == 0) ? "PASS" : "FAIL");
}

/* ---- case 5: texture-arena OOM baseline ----------------------------- */
/* The shim's linear heap (the driver's 32 MiB arena minus the 64 KiB
 * command buffer) is first-fit, 0x1000-aligned, and never evicts: every
 * texture stays resident until the process exits.  This case finds the
 * cliff and characterises the failure mode, nothing else:
 *   phase 1  pre-OOM residents (64x64 marker, 512x512 probe) rendered
 *            into a 64x64 FBO as a colour baseline;
 *   phase 2  upload 512x512 RGBA8 (1 MiB alloc each) with a 64x64
 *            (16 KiB) texture every 4th slot until even the small upload
 *            reports GL_OUT_OF_MEMORY - gaps gone, not just big blocks;
 *            the shim's own "pica-shim: OOM alloc" stderr lines (captured
 *            with this output) give exact alloc sizes + lo/hi;
 *   phase 3  (a) glGetError must return GL_OUT_OF_MEMORY once, drain to
 *            GL_NO_ERROR, report a FRESH OOM on the next failing upload;
 *            glGenTextures keeps working (name table != arena) and its
 *            exhaustion branch is probed too: id 0 + OOM, clean recovery
 *            after glDeleteTextures;
 *   phase 4  (b) re-render both pre-OOM residents: centre colours must be
 *            unchanged (no corruption of already-resident textures);
 *   phase 5  (c) glDeleteTextures of half the stress textures, then one
 *            fresh 512x512 must upload OK (deferred-free GC + emergency
 *            reclaim give the bytes back) and render its own colour,
 *            while untouched residents stay correct.
 *
 * Failure pictures the prints are meant to separate: a wedge (case never
 * finishes / readback hangs), corruption (resident centre colour changes),
 * a sticky error (glGetError never returns to GL_NO_ERROR), or a reclaim
 * that doesn't reclaim (fresh upload still OOMs). */
#define OOM_W 512
#define OOM_H 512
#define OOM_SW 64
#define OOM_MAX_TEX 512

static unsigned char oom_big[OOM_W * OOM_H * 4];
static unsigned char oom_new[OOM_W * OOM_H * 4];
static unsigned char oom_small[OOM_SW * OOM_SW * 4];
static unsigned char oom_px[OOM_SW * OOM_SW * 4];
static GLuint oom_stress[OOM_MAX_TEX];
static long long oom_bytes[OOM_MAX_TEX];
static GLuint oom_names[NOVA_MAX_TEXTURES];

static int oom_pass, oom_fail;

static void oom_check(int ok, const char *what)
{
	if (ok) oom_pass++;
	else oom_fail++;
	printf("etctest: [oom] check %s => %s\n", what, ok ? "PASS" : "FAIL");
}

/* All three images are deliberately NON-uniform: texture.c collapses a
 * uniform upload to an 8x8 solid stub (is_texture_solid), which would burn
 * no arena at all and make the stress vacuous. */
static void oom_paint_big(unsigned char *p) /* blue field, red centre square */
{
	int x, y;
	for (y = 0; y < OOM_H; y++) {
		for (x = 0; x < OOM_W; x++) {
			unsigned char *q = p + ((size_t) y * OOM_W + x) * 4;
			int red = (x >= 128 && x < 384 && y >= 128 && y < 384);
			q[0] = red ? 200 : 30;
			q[1] = 30;
			q[2] = red ? 30 : 200;
			q[3] = 255;
		}
	}
}

static void oom_paint_small(unsigned char *p) /* green, black corner texel */
{
	int i;
	for (i = 0; i < OOM_SW * OOM_SW; i++) {
		p[4 * i + 0] = 30;
		p[4 * i + 1] = 200;
		p[4 * i + 2] = 30;
		p[4 * i + 3] = 255;
	}
	p[0] = p[1] = p[2] = 0;
}

static void oom_paint_fresh(unsigned char *p) /* blue field, yellow corner */
{
	int i;
	for (i = 0; i < OOM_W * OOM_H; i++) {
		p[4 * i + 0] = 30;
		p[4 * i + 1] = 30;
		p[4 * i + 2] = 200;
		p[4 * i + 3] = 255;
	}
	p[0] = 255;
	p[1] = 255;
	p[2] = 0;
}

/* glGen + bind + NEAREST + glTexImage2D, returning the id and the error this
 * call produced (callers must leave glGetError drained between attempts, as
 * every existing case does). */
static GLuint oom_upload(const unsigned char *px, int w, int h, GLenum *err_out)
{
	GLuint t = 0;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA,
	             GL_UNSIGNED_BYTE, px);
	*err_out = glGetError();
	return t;
}

/* Draw `tex` 1:1 into the case's 64x64 FBO and classify the centre pixel.
 * Prints GL errors like the other cases; returns the classify() char, so a
 * stale/black readback ('.'), a clear-colour miss or a colour swap is all
 * visible in one letter. */
static char oom_render_probe(GLuint fbo, GLuint tex, const char *tag)
{
	GLenum e_draw, e_read;
	const unsigned char *p;
	char cls;

	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glViewport(0, 0, OOM_SW, OOM_SW);
	glMatrixMode(GL_PROJECTION); glLoadIdentity();
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	draw_quad(tex, 1.0f, 1.0f);
	e_draw = glGetError();
	memset(oom_px, 0, sizeof(oom_px));
	glReadPixels(0, 0, OOM_SW, OOM_SW, GL_RGBA, GL_UNSIGNED_BYTE, oom_px);
	e_read = glGetError();
	p = oom_px + ((size_t) (OOM_SW / 2) * OOM_SW + OOM_SW / 2) * 4;
	cls = classify(p[0], p[1], p[2]);
	printf("etctest: [oom] render %s drawn err=%d read err=%d "
	       "centre=(%u,%u,%u) cls=%c\n",
	       tag, (int) e_draw, (int) e_read, p[0], p[1], p[2], cls);
	return cls;
}

static void case_oom(void)
{
	GLuint fbo, ctex, marker = 0, probe = 0, fresh = 0;
	GLenum e = GL_NO_ERROR, e2 = GL_NO_ERROR;
	int i, nstress = 0, nbig = 0, nsmall = 0;
	int nbig_b = 0, nsmall_b = 0, nstress_b = 0;
	int first_oom = -1, oom_attempts = 0, small_oom = 0, unexpected = 0;
	int reclaim_err = -1;
	long long bytes_ok = 0, bytes_before_first = 0;
	char base_m = '?', base_p = '?', post_m = '?', post_p = '?', post_n = '?';

	printf("etctest: [oom] start (texture-arena OOM baseline, no eviction)\n");
	oom_pass = oom_fail = 0;
	oom_paint_big(oom_big);
	oom_paint_small(oom_small);
	oom_paint_fresh(oom_new);

	/* phase 1: FBO + residents, rendered BEFORE any stress ---------------- */
	fbo = make_fbo(OOM_SW, OOM_SW, &ctex);
	glViewport(0, 0, OOM_SW, OOM_SW);
	glMatrixMode(GL_PROJECTION); glLoadIdentity();
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);

	marker = oom_upload(oom_small, OOM_SW, OOM_SW, &e);
	printf("etctest: [oom] baseline marker %dx%d upload err=%d id=%u\n",
	       OOM_SW, OOM_SW, (int) e, marker);
	oom_check(e == GL_NO_ERROR && marker != 0, "baseline marker upload succeeds");
	probe = oom_upload(oom_big, OOM_W, OOM_H, &e);
	printf("etctest: [oom] baseline probe %dx%d upload err=%d id=%u\n",
	       OOM_W, OOM_H, (int) e, probe);
	oom_check(e == GL_NO_ERROR && probe != 0, "baseline 1 MiB upload succeeds");
	bytes_ok = (long long) OOM_SW * OOM_SW * 4 + (long long) OOM_W * OOM_H * 4;

	base_m = oom_render_probe(fbo, marker, "baseline-marker");
	base_p = oom_render_probe(fbo, probe, "baseline-probe");
	oom_check(base_m == 'G', "baseline marker centre is G (green)");
	oom_check(base_p == 'R', "baseline probe centre is R (red square)");

	/* phase 2: upload until even 16 KiB is refused ----------------------- */
	for (i = 0; i < OOM_MAX_TEX; i++) {
		int small = (i % 4 == 3);
		int w = small ? OOM_SW : OOM_W, h = small ? OOM_SW : OOM_H;
		long long nb = (long long) w * h * 4;
		GLuint t = oom_upload(small ? oom_small : oom_big, w, h, &e);

		if (e == GL_OUT_OF_MEMORY) {
			oom_attempts++;
			if (first_oom < 0) {
				first_oom = i;
				bytes_before_first = bytes_ok;
				nstress_b = nstress;
				nbig_b = nbig;
				nsmall_b = nsmall;
				printf("etctest: [oom] FIRST OOM at i=%d (%dx%d, %lld B) "
				       "uploaded_ok=%lld B (%d big + %d small)\n",
				       i, w, h, nb, bytes_ok, nbig, nsmall);
			}
			glDeleteTextures(1, &t); /* name only - no storage was made */
			if (small) {
				small_oom = 1;
				printf("etctest: [oom] arena exhausted: even %dx%d (%lld B) "
				       "OOMs after %d failed attempts\n",
				       w, h, nb, oom_attempts);
				break;
			}
		} else if (e != 0) {
			unexpected++;
			printf("etctest: [oom] unexpected err=%d at i=%d %dx%d\n",
			       (int) e, i, w, h);
			glDeleteTextures(1, &t);
		} else {
			oom_stress[nstress] = t;
			oom_bytes[nstress] = nb;
			nstress++;
			bytes_ok += nb;
			if (small) nsmall++; else nbig++;
		}
		if ((i & 7) == 7)
			printf("etctest: [oom] progress i=%d ok=%d bytes=%lld err=%d\n",
			       i, nstress, bytes_ok, (int) e);
	}
	printf("etctest: [oom] loop done: ok=%d (big=%d small=%d) bytes_ok=%lld "
	       "first_oom_i=%d attempts=%d small_oom=%d unexpected=%d\n",
	       nstress, nbig, nsmall, bytes_ok, first_oom, oom_attempts,
	       small_oom, unexpected);
	oom_check(first_oom >= 0, "first arena OOM observed");
	oom_check(small_oom != 0, "arena fully exhausted (16 KiB upload OOMs too)");
	oom_check(unexpected == 0, "no unexpected GL errors during the stress loop");

	/* phase 3 (a): glGetError behaviour after OOM ------------------------ */
	/* The loop reads every failure's error inside oom_upload (one read per
	 * attempt), so a clean state here is correct GL behaviour, not a
	 * missed error: each OOM was reported exactly once and consumed. */
	e = glGetError();
	printf("etctest: [oom] pending err after stress = %d (0x%04X)\n",
	       (int) e, (unsigned) e);
	oom_check(e == GL_NO_ERROR,
	          "stress loop left no residue (every failure was read once)");
	{
		/* First-error hold: two failing uploads with NO read in between
		 * must surface as exactly one GL_OUT_OF_MEMORY, then GL_NO_ERROR.
		 * A queued error would read non-zero twice; a sticky one would
		 * never return to GL_NO_ERROR. */
		GLuint tt[2] = { 0, 0 };
		int k;
		glGetError();
		for (k = 0; k < 2; k++) {
			glGenTextures(1, &tt[k]);
			glBindTexture(GL_TEXTURE_2D, tt[k]);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, OOM_W, OOM_H, 0,
			             GL_RGBA, GL_UNSIGNED_BYTE, oom_big);
		}
		e = glGetError();
		printf("etctest: [oom] hold test: first read after 2 unread failures = %d\n",
		       (int) e);
		oom_check(e == GL_OUT_OF_MEMORY,
		          "two unread failures report one GL_OUT_OF_MEMORY (first-error hold)");
		e = glGetError();
		printf("etctest: [oom] hold test: second read = %d\n", (int) e);
		oom_check(e == GL_NO_ERROR,
		          "second read is clean (nothing queued behind it)");
		glDeleteTextures(2, tt);
	}

	{
		GLuint t = oom_upload(oom_big, OOM_W, OOM_H, &e2);
		printf("etctest: [oom] repeat 1 MiB upload after OOM err=%d id=%u\n",
		       (int) e2, t);
		oom_check(e2 == GL_OUT_OF_MEMORY,
		          "repeat glTexImage2D fails with GL_OUT_OF_MEMORY");
		glDeleteTextures(1, &t);
		e = glGetError();
		oom_check(e == GL_NO_ERROR,
		          "error clears again once the repeat failure is read");
	}
	{
		GLuint t = 0;
		glGenTextures(1, &t);
		e = glGetError();
		printf("etctest: [oom] glGenTextures under arena OOM id=%u err=%d\n",
		       t, (int) e);
		oom_check(t != 0 && e == GL_NO_ERROR,
		          "glGenTextures unaffected by arena OOM (name table is separate)");
		glDeleteTextures(1, &t);
	}
	{
		/* The glGenTextures failure branch itself: exhaust the NAME table
		 * (no arena memory involved) and confirm it fails with id 0 +
		 * GL_OUT_OF_MEMORY, then recovers after glDeleteTextures. */
		int n = 0;
		GLuint t = 0;
		glGetError(); /* start clean */
		while (n < NOVA_MAX_TEXTURES) {
			GLuint x = 0;
			glGenTextures(1, &x);
			if (x == 0)
				break;
			oom_names[n++] = x;
		}
		glGenTextures(1, &t);
		e = glGetError();
		printf("etctest: [oom] name table full: filled=%d next id=%u err=%d\n",
		       n, t, (int) e);
		oom_check(n > 0 && t == 0 && e == GL_OUT_OF_MEMORY,
		          "glGenTextures fails cleanly at name exhaustion (id 0 + OOM)");
		glGetError();
		glDeleteTextures(n, oom_names);
		glGenTextures(1, &t);
		e = glGetError();
		printf("etctest: [oom] after deleting %d names: id=%u err=%d\n",
		       n, t, (int) e);
		oom_check(t != 0 && e == GL_NO_ERROR,
		          "glGenTextures recovers after glDeleteTextures, error clears");
		glDeleteTextures(1, &t);
	}

	/* phase 4 (b): resident textures still render after OOM --------------- */
	post_m = oom_render_probe(fbo, marker, "post-oom-marker");
	post_p = oom_render_probe(fbo, probe, "post-oom-probe");
	printf("etctest: [oom] resident centres: marker %c->%c probe %c->%c\n",
	       base_m, post_m, base_p, post_p);
	oom_check(base_m == 'G' && post_m == 'G',
	          "resident 64x64 marker still renders G after OOM");
	oom_check(base_p == 'R' && post_p == 'R',
	          "resident 512x512 probe still renders R after OOM");

	/* phase 5 (c): delete a chunk, then re-upload must succeed ------------ */
	{
		int chunk = nstress / 2;
		long long chunk_bytes = 0;
		int k;
		if (chunk < 1)
			chunk = nstress;
		for (k = 0; k < chunk; k++)
			chunk_bytes += oom_bytes[k];
		if (chunk > 0)
			glDeleteTextures(chunk, oom_stress);
		printf("etctest: [oom] deleted chunk = %d stress textures (%lld B), "
		       "re-uploading 512x512...\n", chunk, chunk_bytes);
		fresh = oom_upload(oom_new, OOM_W, OOM_H, &e);
		reclaim_err = (int) e;
		printf("etctest: [oom] re-upload after delete err=%d id=%u\n",
		       reclaim_err, fresh);
		oom_check(chunk > 0 && e == GL_NO_ERROR && fresh != 0,
		          "delete + re-upload succeeds (arena reclaimed)");
		post_n = oom_render_probe(fbo, fresh, "post-reclaim-fresh");
		oom_check(post_n == 'B',
		          "reclaimed storage renders the new upload (centre B)");
		{
			char again = oom_render_probe(fbo, marker, "post-reclaim-marker");
			oom_check(again == 'G',
			          "untouched resident marker still G after reclaim");
		}
		e = glGetError();
		oom_check(e == GL_NO_ERROR, "no GL errors left at end of case");
	}

	{
		int ok = (oom_fail == 0);
		printf("etctest: [oom] SUMMARY before_first_oom=%lldB total_ok=%lldB "
		       "resident_tex=%d (big=%d small=%d) final_ok=%d first_oom_i=%d "
		       "attempts=%d resident=%c/%c/%c reclaim_err=%d checks %d/%d => %s\n",
		       bytes_before_first, bytes_ok, nstress_b, nbig_b, nsmall_b, nstress,
		       first_oom, oom_attempts, post_m, post_p, post_n, reclaim_err,
		       oom_pass, oom_pass + oom_fail, ok ? "PASS" : "FAIL");
		printf("RESULT case=oom uploaded_before_oom=%lldB total_ok=%lldB "
		       "big_ok=%d small_ok=%d first_oom_after=%lldB oom_attempts=%d "
		       "resident_render=%c/%c reclaim=%s checks=%d/%d p5=%s\n",
		       bytes_before_first, bytes_ok, nbig, nsmall, bytes_before_first,
		       oom_attempts, post_m, post_p,
		       reclaim_err == 0 ? "ok" : "fail",
		       oom_pass, oom_pass + oom_fail, ok ? "PASS" : "FAIL");
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &ctex);
}

/* ---- case 6: texture-arena OOM with LRU eviction engaged ------------- */
/* case_oom2 = case_oom's clean-failure checks PLUS the eviction loop.
 * The one structural difference: the texture cache directory IS set here
 * (case_oom leaves it unset - the baseline must keep measuring the
 * no-eviction behaviour, and with the directory set its repeated stress
 * content would be CACHE-SERVED and no arena would ever fill).  With the
 * directory set every upload is content-hashed to <cache>/rt/<hash>.nsw
 * and becomes LRU-evictable once the async store commits, so:
 *   0  create/wipe the guest cache dir + nova_texture_cache_set_directory;
 *   1  FBO + marker/probe residents (unique content) -> baseline G/R;
 *   2  stress-upload UNIQUE-content 512x512 / 64x64 until even 16 KiB OOMs
 *      (same sizes as case_oom, so the first-OOM byte count is comparable);
 *   3  case_oom's clean-failure checks: no residue, first-error hold,
 *      repeat-OOM, glGenTextures unaffected, name-table exhaustion;
 *   4  residents still render G/R right after the OOM (pre-eviction);
 *   5  EVICTION without a single glDeleteTextures: settle the async RT
 *      stores, age everything past min_age with idle novaSwapBuffers()
 *      (each swap runs nova_mem_tick = spill + LRU evict), then keep
 *      attempting fresh 512x512 uploads - successes counted (evict_ok),
 *      failures counted (oom_after);
 *   6  restore correctness: the LRU-oldest residents evicted in phase 5
 *      must lazy-reload on their next draw and still render their original
 *      colours; the lifetime counters prove evict + restore really ran.
 *
 * Content uniqueness: the RT store hashes every source byte, so repeated
 * content would be served from disk instead of allocating (no OOM, and no
 * eviction to observe).  Every upload is stamped with a unique tag in
 * texel 0; one changed texel keeps the image non-uniform, so
 * is_texture_solid never collapses it to an 8x8 stub.  The cache dir is
 * wiped at case start, so tags are unique across runs as well. */
#define OOM2_CACHE_DIR    "/data/nova-tex-cache"
#define OOM2_IDLE_SWAPS   70   /* >= mem_tick's min_age (60) + margin */
#define OOM2_EVICT_ROUNDS 170
#define OOM2_WANT_OK      16

static unsigned int oom2_ev0, oom2_re0, oom2_rf0, oom2_sp0;
static int oom2_ok, oom2_oom_after, oom2_unexpected_after;
static long long oom2_ok_bytes;
static int oom2_rt_files0, oom2_rt_files1;

static void oom2_stamp(unsigned char *p, unsigned int tag)
{
	p[0] = (unsigned char) (tag >> 24);
	p[1] = (unsigned char) (tag >> 16);
	p[2] = (unsigned char) (tag >> 8);
	p[3] = (unsigned char) tag;
}

static int oom2_count_files(const char *path)
{
	DIR *d = opendir(path);
	struct dirent *e;
	int n = 0;
	if (!d)
		return -1;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] != '.')
			n++;
	}
	closedir(d);
	return n;
}

static void oom2_wipe_files(const char *path)
{
	DIR *d = opendir(path);
	struct dirent *e;
	char p[320];
	if (!d)
		return;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		snprintf(p, sizeof(p), "%s/%s", path, e->d_name);
		unlink(p); /* files only; a leftover subdir fails harmlessly */
	}
	closedir(d);
}

/* Wait until the async RT store stops writing: the .nsw file count under
 * <cache>/rt must hold still across two 0.5 s polls.  Files appear only
 * once the worker's fwrite lands, and nova_rt_store_committed() requires
 * bytes_inflight==0 as well - which follows a moment after the last
 * fclose, covered by the second stable poll. */
static int oom2_wait_rt_stable(int max_ms)
{
	char rt[320];
	int last = -1, stable = 0, waited = 0;
	snprintf(rt, sizeof(rt), "%s/rt", OOM2_CACHE_DIR);
	while (waited < max_ms && stable < 2) {
		int n = oom2_count_files(rt);
		if (n >= 0 && n == last)
			stable++;
		else
			stable = 0;
		last = n;
		usleep(500000);
		waited += 500;
	}
	return last;
}

/* Lifetime counters defined in texture.c (NovaGL.h's novaGetMemStats lives
 * in the checkout's missing mem.c; the counters themselves are plain
 * externs and link fine). */
extern unsigned int nova_stat_tex_evictions;
extern unsigned int nova_stat_tex_restores;
extern unsigned int nova_stat_tex_restore_fails;
extern unsigned int nova_stat_tex_spills;

static void case_oom2(void)
{
	GLuint fbo, ctex, marker = 0, probe = 0;
	GLenum e = GL_NO_ERROR;
	int i, nstress = 0, nbig = 0, nsmall = 0;
	int first_oom = -1, oom_attempts = 0, small_oom = 0, unexpected = 0;
	long long bytes_ok = 0, bytes_before_first = 0;
	char base_m = '?', base_p = '?', post_m = '?', post_p = '?';
	unsigned int free0 = 0, free1 = 0, free2 = 0;
	char rt_dir[320];

	printf("etctest: [oom2] start (texture-arena OOM + LRU eviction, cache dir SET)\n");
	oom_pass = oom_fail = 0;
	oom2_ok = oom2_oom_after = oom2_unexpected_after = 0;
	oom2_ok_bytes = 0;

	/* phase 0: guest cache dir - exists, wiped, wired into the shim ---- */
	snprintf(rt_dir, sizeof(rt_dir), "%s/rt", OOM2_CACHE_DIR);
	mkdir(OOM2_CACHE_DIR, 0777); /* fine if it already exists */
	mkdir(rt_dir, 0777);
	oom2_wipe_files(OOM2_CACHE_DIR);
	oom2_wipe_files(rt_dir);
	nova_texture_cache_set_directory(OOM2_CACHE_DIR);
	oom2_rt_files0 = oom2_count_files(rt_dir);
	printf("etctest: [oom2] cache dir %s rt_files=%d -> set_directory done\n",
	       OOM2_CACHE_DIR, oom2_rt_files0);
	oom_check(oom2_count_files(OOM2_CACHE_DIR) >= 0,
	          "cache dir exists and is listable in the guest fs");
	oom_check(oom2_rt_files0 == 0,
	          "cache dir wiped (no stale .nsw can CACHE-SERVED this run)");

	oom_paint_big(oom_big);
	oom_paint_small(oom_small);
	oom2_stamp(oom_small, 0x01000001u); /* marker content (tag phase 1) */
	oom2_stamp(oom_big, 0x01000002u);   /* probe content  (tag phase 1) */

	/* phase 1: FBO + residents, rendered BEFORE any stress ------------ */
	fbo = make_fbo(OOM_SW, OOM_SW, &ctex);
	glViewport(0, 0, OOM_SW, OOM_SW);
	glMatrixMode(GL_PROJECTION); glLoadIdentity();
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);

	marker = oom_upload(oom_small, OOM_SW, OOM_SW, &e);
	printf("etctest: [oom2] baseline marker %dx%d upload err=%d id=%u\n",
	       OOM_SW, OOM_SW, (int) e, marker);
	oom_check(e == GL_NO_ERROR && marker != 0, "baseline marker upload succeeds");
	probe = oom_upload(oom_big, OOM_W, OOM_H, &e);
	printf("etctest: [oom2] baseline probe %dx%d upload err=%d id=%u\n",
	       OOM_W, OOM_H, (int) e, probe);
	oom_check(e == GL_NO_ERROR && probe != 0, "baseline 1 MiB upload succeeds");
	bytes_ok = (long long) OOM_SW * OOM_SW * 4 + (long long) OOM_W * OOM_H * 4;

	base_m = oom_render_probe(fbo, marker, "oom2-baseline-marker");
	base_p = oom_render_probe(fbo, probe, "oom2-baseline-probe");
	oom_check(base_m == 'G', "baseline marker centre is G (green)");
	oom_check(base_p == 'R', "baseline probe centre is R (red square)");

	/* phase 2: upload unique-content textures until even 16 KiB OOMs -- */
	for (i = 0; i < OOM_MAX_TEX; i++) {
		int small = (i % 4 == 3);
		int w = small ? OOM_SW : OOM_W, h = small ? OOM_SW : OOM_H;
		long long nb = (long long) w * h * 4;
		unsigned char *px = small ? oom_small : oom_big;
		GLuint t;
		oom2_stamp(px, ((unsigned) (small ? 2 : 3) << 24) | (unsigned) i);
		t = oom_upload(px, w, h, &e);

		if (e == GL_OUT_OF_MEMORY) {
			oom_attempts++;
			if (first_oom < 0) {
				first_oom = i;
				bytes_before_first = bytes_ok;
				printf("etctest: [oom2] FIRST OOM at i=%d (%dx%d, %lld B) "
				       "uploaded_ok=%lld B (%d big + %d small)\n",
				       i, w, h, nb, bytes_ok, nbig, nsmall);
			}
			glDeleteTextures(1, &t); /* name only - no storage was made */
			if (small) {
				small_oom = 1;
				printf("etctest: [oom2] arena exhausted: even %dx%d (%lld B) "
				       "OOMs after %d failed attempts\n",
				       w, h, nb, oom_attempts);
				break;
			}
		} else if (e != 0) {
			unexpected++;
			printf("etctest: [oom2] unexpected err=%d at i=%d %dx%d\n",
			       (int) e, i, w, h);
			glDeleteTextures(1, &t);
		} else {
			nstress++;
			bytes_ok += nb;
			if (small) nsmall++; else nbig++;
		}
		if ((i & 7) == 7)
			printf("etctest: [oom2] progress i=%d ok=%d bytes=%lld err=%d\n",
			       i, nstress, bytes_ok, (int) e);
	}
	printf("etctest: [oom2] loop done: ok=%d (big=%d small=%d) bytes_ok=%lld "
	       "first_oom_i=%d attempts=%d small_oom=%d unexpected=%d\n",
	       nstress, nbig, nsmall, bytes_ok, first_oom, oom_attempts,
	       small_oom, unexpected);
	oom_check(first_oom >= 0, "first arena OOM observed");
	oom_check(small_oom != 0, "arena fully exhausted (16 KiB upload OOMs too)");
	oom_check(unexpected == 0, "no unexpected GL errors during the stress loop");

	/* phase 3 (a): the old clean-failure checks ----------------------- */
	e = glGetError();
	printf("etctest: [oom2] pending err after stress = %d (0x%04X)\n",
	       (int) e, (unsigned) e);
	oom_check(e == GL_NO_ERROR,
	          "stress loop left no residue (every failure was read once)");
	{
		GLuint tt[2] = { 0, 0 };
		int k;
		glGetError();
		oom2_stamp(oom_big, 0x04000001u); /* fresh content: must NOT hit
		                                   * the rt store, both must OOM */
		for (k = 0; k < 2; k++) {
			glGenTextures(1, &tt[k]);
			glBindTexture(GL_TEXTURE_2D, tt[k]);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, OOM_W, OOM_H, 0,
			             GL_RGBA, GL_UNSIGNED_BYTE, oom_big);
		}
		e = glGetError();
		printf("etctest: [oom2] hold test: first read after 2 unread failures = %d\n",
		       (int) e);
		oom_check(e == GL_OUT_OF_MEMORY,
		          "two unread failures report one GL_OUT_OF_MEMORY (first-error hold)");
		e = glGetError();
		printf("etctest: [oom2] hold test: second read = %d\n", (int) e);
		oom_check(e == GL_NO_ERROR,
		          "second read is clean (nothing queued behind it)");
		glDeleteTextures(2, tt);
	}
	{
		GLuint t;
		oom2_stamp(oom_big, 0x04000002u);
		t = oom_upload(oom_big, OOM_W, OOM_H, &e);
		printf("etctest: [oom2] repeat 1 MiB upload after OOM err=%d id=%u\n",
		       (int) e, t);
		oom_check(e == GL_OUT_OF_MEMORY,
		          "repeat glTexImage2D fails with GL_OUT_OF_MEMORY");
		glDeleteTextures(1, &t);
		e = glGetError();
		oom_check(e == GL_NO_ERROR,
		          "error clears again once the repeat failure is read");
	}
	{
		GLuint t = 0;
		glGenTextures(1, &t);
		e = glGetError();
		printf("etctest: [oom2] glGenTextures under arena OOM id=%u err=%d\n",
		       t, (int) e);
		oom_check(t != 0 && e == GL_NO_ERROR,
		          "glGenTextures unaffected by arena OOM (name table is separate)");
		glDeleteTextures(1, &t);
	}
	{
		int n = 0;
		GLuint t = 0;
		glGetError();
		while (n < NOVA_MAX_TEXTURES) {
			GLuint x = 0;
			glGenTextures(1, &x);
			if (x == 0)
				break;
			oom_names[n++] = x;
		}
		glGenTextures(1, &t);
		e = glGetError();
		printf("etctest: [oom2] name table full: filled=%d next id=%u err=%d\n",
		       n, t, (int) e);
		oom_check(n > 0 && t == 0 && e == GL_OUT_OF_MEMORY,
		          "glGenTextures fails cleanly at name exhaustion (id 0 + OOM)");
		glGetError();
		glDeleteTextures(n, oom_names);
		glGenTextures(1, &t);
		e = glGetError();
		printf("etctest: [oom2] after deleting %d names: id=%u err=%d\n",
		       n, t, (int) e);
		oom_check(t != 0 && e == GL_NO_ERROR,
		          "glGenTextures recovers after glDeleteTextures, error clears");
		glDeleteTextures(1, &t);
	}

	/* phase 4 (b): residents still render right after the OOM ---------- */
	post_m = oom_render_probe(fbo, marker, "oom2-post-oom-marker");
	post_p = oom_render_probe(fbo, probe, "oom2-post-oom-probe");
	printf("etctest: [oom2] resident centres: marker %c->%c probe %c->%c\n",
	       base_m, post_m, base_p, post_p);
	oom_check(base_m == 'G' && post_m == 'G',
	          "resident 64x64 marker still renders G after OOM");
	oom_check(base_p == 'R' && post_p == 'R',
	          "resident 512x512 probe still renders R after OOM");

	/* phase 5: EVICTION - not one glDeleteTextures of a resident. The
	 * only reclaim paths are novaSwapBuffers -> nova_mem_tick (spill +
	 * LRU evict, min_age 60) and glTexImage2D's OOM retry (min_age 2). */
	free0 = linearSpaceFree();
	oom2_ev0 = nova_stat_tex_evictions;
	oom2_re0 = nova_stat_tex_restores;
	oom2_rf0 = nova_stat_tex_restore_fails;
	oom2_sp0 = nova_stat_tex_spills;
	printf("etctest: [oom2] pre-evict free=%u B evictions=%u restores=%u "
	       "restore_fails=%u spills=%u\n",
	       free0, oom2_ev0, oom2_re0, oom2_rf0, oom2_sp0);

	glBindTexture(GL_TEXTURE_2D, 0); /* unpin: bound textures are not evictable */
	oom2_rt_files1 = oom2_wait_rt_stable(20000);
	printf("etctest: [oom2] rt stores settled: rt_files=%d (was %d)\n",
	       oom2_rt_files1, oom2_rt_files0);
	oom_check(oom2_rt_files1 > oom2_rt_files0,
	          "RT store wrote .nsw files (cache dir writable, stores committed)");

	/* 5a: age every phase-1/2 texture past min_age with idle swaps; the
	 * first freeing pass prints the [NOVA] LRU evict line. */
	for (i = 0; i < OOM2_IDLE_SWAPS; i++)
		novaSwapBuffers();
	printf("etctest: [oom2] after %d idle swaps: free=%u B evictions=%u (+%u)\n",
	       OOM2_IDLE_SWAPS, (unsigned) linearSpaceFree(),
	       nova_stat_tex_evictions, nova_stat_tex_evictions - oom2_ev0);

	/* 5b: keep uploading (unique content), deleting NOTHING; each round
	 * runs one swap (the policy tick) before the attempt. */
	for (i = 0; i < OOM2_EVICT_ROUNDS && oom2_ok < OOM2_WANT_OK; i++) {
		GLuint t;
		novaSwapBuffers();
		oom2_stamp(oom_big, (5u << 24) | (unsigned) i);
		t = oom_upload(oom_big, OOM_W, OOM_H, &e);
		if (e == GL_NO_ERROR && t != 0) {
			oom2_ok++;
			oom2_ok_bytes += (long long) OOM_W * OOM_H * 4;
			printf("etctest: [oom2] post-OOM upload #%d OK id=%u free=%u B "
			       "evictions=%u\n", oom2_ok, t,
			       (unsigned) linearSpaceFree(), nova_stat_tex_evictions);
			glBindTexture(GL_TEXTURE_2D, 0); /* do not pin it for eviction */
		} else if (e == GL_OUT_OF_MEMORY) {
			oom2_oom_after++;
			glDeleteTextures(1, &t); /* name only - no storage was made */
		} else {
			oom2_unexpected_after++;
			printf("etctest: [oom2] unexpected err=%d at round %d\n",
			       (int) e, i);
			glDeleteTextures(1, &t);
		}
	}
	free1 = linearSpaceFree();
	printf("etctest: [oom2] eviction rounds done: ok=%d bytes=%lld oom_after=%d "
	       "unexpected=%d free=%u B evictions=%u (+%u) restores=%u (+%u) "
	       "spills=%u (+%u)\n",
	       oom2_ok, oom2_ok_bytes, oom2_oom_after, oom2_unexpected_after,
	       free1, nova_stat_tex_evictions, nova_stat_tex_evictions - oom2_ev0,
	       nova_stat_tex_restores, nova_stat_tex_restores - oom2_re0,
	       nova_stat_tex_spills, nova_stat_tex_spills - oom2_sp0);
	oom_check(nova_stat_tex_evictions > oom2_ev0,
	          "LRU eviction engaged (evictions counter increased)");
	oom_check(oom2_ok >= 1,
	          "new uploads succeed after eviction without deleting anything");
	oom_check(oom2_unexpected_after == 0,
	          "no unexpected GL errors during the eviction rounds");

	/* phase 6: lazy restore correctness. One idle swap first so any
	 * still-deferred frees are collected (and the tick tops the heap back
	 * above low-water) before the 1 MiB restore allocates. */
	novaSwapBuffers();
	post_p = oom_render_probe(fbo, probe, "oom2-post-evict-probe");
	post_m = oom_render_probe(fbo, marker, "oom2-post-evict-marker");
	free2 = linearSpaceFree();
	printf("etctest: [oom2] restore counters: restores %u -> %u (+%u), "
	       "restore_fails %u -> %u (+%u), free=%u B\n",
	       oom2_re0, nova_stat_tex_restores,
	       nova_stat_tex_restores - oom2_re0, oom2_rf0,
	       nova_stat_tex_restore_fails,
	       nova_stat_tex_restore_fails - oom2_rf0, free2);
	oom_check(post_p == 'R',
	          "evicted probe lazy-reloads and still renders R");
	oom_check(post_m == 'G',
	          "evicted marker lazy-reloads and still renders G");
	oom_check(nova_stat_tex_restores > oom2_re0,
	          "lazy restore actually ran (restores counter increased)");
	oom_check(nova_stat_tex_restore_fails == oom2_rf0,
	          "no restore failures");

	e = glGetError();
	oom_check(e == GL_NO_ERROR, "no GL errors left at end of case");

	{
		int ok = (oom_fail == 0);
		printf("etctest: [oom2] SUMMARY before_first_oom=%lldB total_ok=%lldB "
		       "(big=%d small=%d) first_oom_i=%d attempts=%d small_oom=%d "
		       "unexpected=%d evict_ok=%d evict_ok_bytes=%lldB oom_after=%d "
		       "evictions=+%u restores=+%u restore_fails=+%u spills=+%u "
		       "rt_files=%d resident=%c/%c free %u->%u->%u B checks %d/%d "
		       "=> %s\n",
		       bytes_before_first, bytes_ok, nbig, nsmall, first_oom,
		       oom_attempts, small_oom, unexpected, oom2_ok, oom2_ok_bytes,
		       oom2_oom_after, nova_stat_tex_evictions - oom2_ev0,
		       nova_stat_tex_restores - oom2_re0,
		       nova_stat_tex_restore_fails - oom2_rf0,
		       nova_stat_tex_spills - oom2_sp0, oom2_rt_files1,
		       post_m, post_p, free0, free1, free2,
		       oom_pass, oom_pass + oom_fail, ok ? "PASS" : "FAIL");
		printf("RESULT case=oom2 uploaded_before_oom=%lldB first_oom_after=%lldB "
		       "oom_attempts=%d evict_ok=%d evict_ok_bytes=%lldB oom_after=%d "
		       "evictions=%u restores=%u restore_fails=%u spills=%u "
		       "rt_files=%d restore_probe=%c restore_marker=%c "
		       "free_before=%u free_after=%u checks=%d/%d p6=%s\n",
		       bytes_before_first, bytes_before_first, oom_attempts, oom2_ok,
		       oom2_ok_bytes, oom2_oom_after, nova_stat_tex_evictions,
		       nova_stat_tex_restores, nova_stat_tex_restore_fails,
		       nova_stat_tex_spills, oom2_rt_files1, post_p, post_m,
		       free0, free2, oom_pass, oom_pass + oom_fail,
		       ok ? "PASS" : "FAIL");
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &ctex);
}

int main(int argc, char **argv)
{
	const char *which = argc > 1 ? argv[1] : "all";
	int eyes, i;

	setvbuf(stdout, NULL, _IONBF, 0);
	gfxInitDefault();
	nova_init();
	printf("etctest: init done\n");

	eyes = novaGetEyeCount();
	for (i = 0; i < eyes; i++)
		novaBeginEye(i);

	if (strcmp(which, "all") == 0 || strcmp(which, "1") == 0) case_etc1();
	if (strcmp(which, "all") == 0 || strcmp(which, "2") == 0) case_oddshape();
	if (strcmp(which, "all") == 0 || strcmp(which, "3") == 0) case_scissor();
	if (strcmp(which, "all") == 0 || strcmp(which, "4") == 0) case_pvrtc();
	/* 5/oom is NOT part of "all": it exhausts the texture arena on purpose. */
	if (strcmp(which, "5") == 0 || strcmp(which, "oom") == 0) case_oom();
	/* 6/oom2 likewise: same arena exhaustion, with the eviction path on. */
	if (strcmp(which, "6") == 0 || strcmp(which, "oom2") == 0) case_oom2();

	novaSwapBuffers();
	printf("etctest: done\n");
	return 0;
}
