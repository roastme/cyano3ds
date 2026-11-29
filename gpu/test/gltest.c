/* gltest.c - NovaGL (GLES1.1) triangle on top of citro3d + /dev/pica. */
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

static void draw_ascii(const u8 *fb, int w, int h, int stride_bytes)
{
	int x, y;
	for (y = 0; y < h; y += h / 30) {
		char line[80]; int k = 0;
		for (x = 0; x < w; x += w / 60) {
			const u8 *p = fb + y * stride_bytes + x * 3;
			int r = p[2], g = p[1], b = p[0];
			line[k++] = (r > 96 && r > g && r > b) ? 'R'
				  : (g > 96 && g > b) ? 'G'
				  : (b > 96) ? 'B'
				  : (r + g + b > 96) ? '#' : '.';
		}
		line[k] = 0;
		printf("|%s|\n", line);
	}
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	Vertex tri[3] = {
		{ 0.0f, 0.8f, 0.0f, 0.0f, 0.0f, make_color(255, 0, 0, 255) },
		{ -0.8f, -0.8f, 0.0f, 0.0f, 0.0f, make_color(0, 255, 0, 255) },
		{ 0.8f, -0.8f, 0.0f, 0.0f, 0.0f, make_color(0, 0, 255, 255) },
	};
	Vertex *vbo_data;
	GLuint vbo;
	int eyes, i;

	printf("gltest: nova_init\n");
	gfxInitDefault();
	nova_init();
	printf("gltest: nova_init done\n");

	vbo_data = (Vertex *)linearAlloc(sizeof(tri));
	memcpy(vbo_data, tri, sizeof(tri));
	printf("gltest: gen buffers\n");
	glGenBuffers(1, &vbo);
	printf("gltest: vbo=%u bind\n", vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	printf("gltest: bufferdata\n");
	glBufferData(GL_ARRAY_BUFFER, sizeof(tri), vbo_data, GL_STATIC_DRAW);
	printf("gltest: bufferdata done\n");

	eyes = novaGetEyeCount();
	printf("gltest: eyes=%d\n", eyes);
	for (i = 0; i < eyes; i++) {
		printf("gltest: begin eye %d\n", i);
		novaBeginEye(i);
		novaSet3DDepth(0.0f);
		glClearColor(0.1f, 0.1f, 0.3f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		printf("gltest: cleared\n");

		glMatrixMode(GL_PROJECTION);
		glLoadIdentity();
		glOrthof(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f);
		glMatrixMode(GL_MODELVIEW);
		glLoadIdentity();

		glDisable(GL_TEXTURE_2D);
		glDisable(GL_DEPTH_TEST);

		glBindBuffer(GL_ARRAY_BUFFER, vbo);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_COLOR_ARRAY);
		glVertexPointer(3, GL_FLOAT, sizeof(Vertex), (void *)0);
		glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(Vertex), (void *)(5 * 4));
		printf("gltest: draw\n");
		glDrawArrays(GL_TRIANGLES, 0, 3);
		printf("gltest: drawn\n");
		glDisableClientState(GL_VERTEX_ARRAY);
		glDisableClientState(GL_COLOR_ARRAY);
	}
	printf("gltest: swap\n");
	novaSwapBuffers();
	printf("gltest: swapped\n");

	{
		u16 w = 0, h = 0;
		u8 *fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &w, &h);
		printf("gltest: fb %p %ux%u\n", (void *)fb, w, h);
		if (fb) {
			printf("gltest: portrait 240x400, stride 720\n");
			draw_ascii(fb, 240, 400, 240 * 3);
		}
	}

	glDeleteBuffers(1, &vbo);
	linearFree(vbo_data);
	nova_fini();
	printf("gltest: done\n");
	return 0;
}
