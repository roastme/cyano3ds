/* gand.c - NovaGL in "Android" configuration: 240x320 portrait target,
 * RGB565 present into the bottom-screen framebuffer, unmodified app GL. */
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

int main(void)
{
	/* four quadrants in *app* space (y up): TL red, TR green, BL blue, BR white */
	Vertex tri[6 * 4];
	int q;
	for (q = 0; q < 4; q++) {
		float x0 = (q & 1) ? 0.0f : -0.95f, x1 = (q & 1) ? 0.95f : 0.0f;
		float y0 = (q & 2) ? 0.0f : -0.95f, y1 = (q & 2) ? 0.95f : 0.0f;
		unsigned int c = q == 0 ? make_color(255, 0, 0, 255)      /* TL red */
			       : q == 1 ? make_color(0, 255, 0, 255)      /* TR green */
			       : q == 2 ? make_color(0, 0, 255, 255)      /* BL blue */
			       : make_color(255, 255, 255, 255);          /* BR white */
		Vertex *v = &tri[q * 6];
		v[0] = (Vertex){ x0, y0, 0, 0, 0, c };
		v[1] = (Vertex){ x1, y0, 0, 0, 0, c };
		v[2] = (Vertex){ x1, y1, 0, 0, 0, c };
		v[3] = (Vertex){ x0, y0, 0, 0, 0, c };
		v[4] = (Vertex){ x1, y1, 0, 0, 0, c };
		v[5] = (Vertex){ x0, y1, 0, 0, 0, c };
	}
	GLuint vbo;
	int x, y, eyes, i;

	setvbuf(stdout, NULL, _IONBF, 0);
	printf("gand: screen %dx%d\n", NOVA_SCREEN_W, NOVA_SCREEN_H);
	gfxInitDefault();
	nova_init();
	printf("gand: init done\n");

	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);

	eyes = novaGetEyeCount();
	for (i = 0; i < eyes; i++) {
		novaBeginEye(i);
		glClearColor(0.1f, 0.1f, 0.3f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		glMatrixMode(GL_PROJECTION);
		glLoadIdentity();
		glOrthof(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f);
		glMatrixMode(GL_MODELVIEW);
		glLoadIdentity();
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_TEXTURE_2D);
		glBindBuffer(GL_ARRAY_BUFFER, vbo);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_COLOR_ARRAY);
		glVertexPointer(3, GL_FLOAT, sizeof(Vertex), (void *)0);
		glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(Vertex), (void *)(5 * 4));
		glDrawArrays(GL_TRIANGLES, 0, 24);
	}
	novaSwapBuffers();
	printf("gand: swapped\n");
	{
		u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
		printf("gand: bottom fb %p (240x320 RGB565 portrait)\n", (void *)fb);
		for (y = 0; y < 320; y += 8) {
			char line[80]; int k = 0;
			for (x = 0; x < 240; x += 4) {
				int r = 0, g = 0, b = 0, j, i2;
				for (j = 0; j < 8; j++)
					for (i2 = 0; i2 < 4; i2++) {
						const u8 *p = fb + ((y + j) * 240 + x + i2) * 2;
						unsigned v = p[0] | (p[1] << 8);
						int rr = (v >> 11) & 0x1F, gg = (v >> 5) & 0x3F, bb = v & 0x1F;
						if (rr > r) r = rr;
						if (gg > g) g = gg;
						if (bb > b) b = bb;
					}
				if (r > 24 && g > 24 && b > 24) line[k++] = 'W';
				else if (r > 12 && r > g && r > b) line[k++] = 'R';
				else if (g > 12 && g > b) line[k++] = 'G';
				else if (b > 12) line[k++] = 'B';
				else line[k++] = '.';
			}
			line[k] = 0;
			printf("|%s|\n", line);
		}
	}
	nova_fini();
	printf("gand: done\n");
	return 0;
}
