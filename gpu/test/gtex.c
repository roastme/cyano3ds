/* gtex.c - NovaGL textured quad (glTexImage2D + TEV texture stage). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <3ds.h>
#include <citro3d.h>
#include <GL/gl.h>
#include <NovaGL.h>

typedef struct { float x, y, z, u, v; unsigned int color; } Vertex;

static unsigned int make_color(unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
	return (a << 24) | (b << 16) | (g << 8) | r;
}

static void dump(const u8 *fb, int w, int h)
{
	int x, y;
	for (y = 0; y < h; y += h / 30) {
		char line[80]; int k = 0;
		for (x = 0; x < w; x += w / 60) {
			const u8 *p = fb + (y * w + x) * 3;
			int r = p[2], g = p[1], b = p[0];
			line[k++] = (r > 160 && g > 160) ? 'Y'
				  : (r > 96 && g > 96 && b > 96) ? 'W'
				  : (r > 96 && r > g) ? 'R'
				  : (g > 96 && g > b) ? 'G'
				  : (b > 96) ? 'B' : '.';
		}
		line[k] = 0;
		printf("|%s|\n", line);
	}
}

int main(void)
{
	/* 4x4 checkerboard: two texels red, two texels blue/white */
	unsigned char tex[4 * 4 * 4];
	int i, j;
	Vertex quad[4] = {
		{ -0.9f, 0.9f, 0.0f, 0.0f, 0.0f, make_color(255, 255, 255, 255) },
		{ 0.9f, 0.9f, 0.0f, 1.0f, 0.0f, make_color(255, 255, 255, 255) },
		{ -0.9f, -0.9f, 0.0f, 0.0f, 1.0f, make_color(255, 255, 255, 255) },
		{ 0.9f, -0.9f, 0.0f, 1.0f, 1.0f, make_color(255, 255, 255, 255) },
	};
	Vertex *vbo_data;
	GLuint vbo, texid;
	int eyes;

	setvbuf(stdout, NULL, _IONBF, 0);
	for (j = 0; j < 4; j++)
		for (i = 0; i < 4; i++) {
			unsigned char *p = tex + (j * 4 + i) * 4;
			int on = (i ^ j) & 1;
			p[0] = on ? 255 : 0;   /* R */
			p[1] = 0;
			p[2] = on ? 0 : 255;   /* B */
			p[3] = 255;
		}

	gfxInitDefault();
	nova_init();
	printf("gtex: init done\n");

	vbo_data = (Vertex *)linearAlloc(sizeof(quad));
	memcpy(vbo_data, quad, sizeof(quad));
	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);

	glGenTextures(1, &texid);
	glBindTexture(GL_TEXTURE_2D, texid);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
	printf("gtex: texture uploaded (err=%d)\n", glGetError());

	eyes = novaGetEyeCount();
	for (i = 0; i < eyes; i++) {
		novaBeginEye(i);
		glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		glMatrixMode(GL_PROJECTION);
		glLoadIdentity();
		glOrthof(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f);
		glMatrixMode(GL_MODELVIEW);
		glLoadIdentity();
		glDisable(GL_DEPTH_TEST);
		glEnable(GL_TEXTURE_2D);
		glBindTexture(GL_TEXTURE_2D, texid);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		glBindBuffer(GL_ARRAY_BUFFER, vbo);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glEnableClientState(GL_COLOR_ARRAY);
		glVertexPointer(3, GL_FLOAT, sizeof(Vertex), (void *)0);
		glTexCoordPointer(2, GL_FLOAT, sizeof(Vertex), (void *)(3 * 4));
		glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(Vertex), (void *)(5 * 4));
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glDisableClientState(GL_VERTEX_ARRAY);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisableClientState(GL_COLOR_ARRAY);
		printf("gtex: drawn (err=%d)\n", glGetError());
	}
	novaSwapBuffers();
	printf("gtex: swapped\n");
	{
		u16 w = 0, h = 0;
		u8 *fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &w, &h);
		printf("gtex: fb %p %ux%u\n", (void *)fb, w, h);
		if (fb)
			dump(fb, 240, 400);
	}
	nova_fini();
	printf("gtex: done\n");
	return 0;
}
