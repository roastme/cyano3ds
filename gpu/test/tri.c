/* tri.c - first PICA200 draw through citro3d on Linux (/dev/pica). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <3ds.h>
#include <citro3d.h>

#include "../out/tri_shbin.h"

static C3D_RenderTarget *rt;
static shaderProgram_s prog;
static DVLB_s *dvlb;
static int uloc;

static void put(const char *s) { fputs(s, stdout); fflush(stdout); }

int main(void)
{
	put("tri: start\n");

	if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
		put("tri: C3D_Init failed\n");
		return 1;
	}
	put("tri: C3D_Init ok\n");

	rt = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
	if (!rt) {
		put("tri: RenderTargetCreate failed (VRAM)\n");
		return 1;
	}
	printf("tri: target %p color %p depth %p\n", (void *)rt,
	       rt->frameBuf.colorBuf, rt->frameBuf.depthBuf);

	dvlb = DVLB_ParseFile((u32 *)tri_shbin, tri_shbin_len);
	if (!dvlb) {
		put("tri: DVLB_ParseFile failed\n");
		return 1;
	}
	printf("tri: dvlb %p n=%u dvle0 %p type=%u\n", (void*)dvlb, dvlb->numDVLE,
	       (void*)&dvlb->DVLE[0], dvlb->DVLE[0].type);
	shaderProgramInit(&prog);
	{
		Result r = shaderProgramSetVsh(&prog, &dvlb->DVLE[0]);
		printf("tri: SetVsh -> %ld\n", (long)r);
		if (r) return 1;
	}
	uloc = shaderInstanceGetUniformLocation(prog.vertexShader, "projection");
	printf("tri: projection uniform at %d\n", uloc);

	{
		C3D_AttrInfo *ai = C3D_GetAttrInfo();
		AttrInfo_Init(ai);
		AttrInfo_AddFixed(ai, 0); /* position -> v0 */
		AttrInfo_AddFixed(ai, 1); /* colour   -> v1 */
	}
	C3D_BindProgram(&prog);
	{
		C3D_TexEnv *env = C3D_GetTexEnv(0);
		C3D_TexEnvInit(env);
		C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
		C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
	}
	C3D_FVUnifSet(GPU_VERTEX_SHADER, uloc + 0, 1, 0, 0, 0);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, uloc + 1, 0, 1, 0, 0);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, uloc + 2, 0, 0, 1, 0);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, uloc + 3, 0, 0, 0, 1);

	put("tri: FrameBegin\n");
	if (!C3D_FrameBegin(0)) {
		put("tri: FrameBegin failed\n");
		return 1;
	}
	C3D_FrameDrawOn(rt);
	C3D_RenderTargetClear(rt, C3D_CLEAR_ALL, 0xFF000000, 0);
	put("tri: clear queued\n");

	C3D_ImmDrawBegin(GPU_TRIANGLES);
	/* position (x,y,z,w) then colour as bytes (shader scales by 1/255) */
	C3D_ImmSendAttrib(-0.5f, -0.5f, -0.5f, 1.0f);
	C3D_ImmSendAttrib(255, 0, 0, 255);
	C3D_ImmSendAttrib(0.5f, -0.5f, -0.5f, 1.0f);
	C3D_ImmSendAttrib(0, 255, 0, 255);
	C3D_ImmSendAttrib(0.0f, 0.5f, -0.5f, 1.0f);
	C3D_ImmSendAttrib(0, 0, 255, 255);
	C3D_ImmDrawEnd();
	put("tri: draw queued\n");

	C3D_FrameEnd(0);
	put("tri: FrameEnd done\n");

	{
		u8 *px = (u8 *)rt->frameBuf.colorBuf;
		int x, y, nz = 0;
		printf("tri: buffer %p\n", (void *)px);
		{
			static const int pts[][2] = {{0,0},{239,0},{120,160},{0,319},{239,319},{60,240},{120,80},{180,240}};
			int i;
			for (i = 0; i < 8; i++) {
				u32 *w = (u32 *)(px + (pts[i][1]*240 + pts[i][0])*4);
				printf("tri: px %3d,%3d = %08x\n", pts[i][0], pts[i][1], *w);
			}
			{
				u32 hist[8] = {0}; int hn = 0, k, j;
				for (k = 0; k < 240*320; k++) {
					u32 w = ((u32*)px)[k];
					for (j = 0; j < hn; j++) if (hist[j] == w) break;
					if (j == hn && hn < 8) hist[hn++] = w;
				}
				printf("tri: distinct (first 8):");
				for (j = 0; j < hn; j++) printf(" %08x", hist[j]);
				printf("\n");
			}
		}
		for (y = 0; y < 320; y++)
			for (x = 0; x < 240; x++) {
				u8 *p = px + (y * 240 + x) * 4;
				if (p[0] || p[1] || p[2])
					nz++;
			}
		printf("tri: %d non-zero pixels\n", nz);
		{
			/* try the PICA 8x8 Morton layout as well */
			int W = 240, H = 320;
			printf("tri: unswizzled picture\n");
			for (y = 0; y < H; y += 8) {
				char line[72]; int k = 0;
				for (x = 0; x < W; x += 4) {
					int r = 0, g = 0, b = 0, i, j;
					for (j = 0; j < 8; j++)
						for (i = 0; i < 4; i++) {
							int xx = x + i, yy = y + j;
							u32 ofs = (((yy >> 3) * (W >> 3) + (xx >> 3)) << 6)
								| ((yy << 3) & 0x20) | ((yy << 2) & 0x8) | ((yy << 1) & 0x2)
								| ((xx << 2) & 0x10) | ((xx << 1) & 0x4) | (xx & 0x1);
							u8 *p = px + ofs * 4;
							if (p[0] > r) r = p[0];
							if (p[1] > g) g = p[1];
							if (p[2] > b) b = p[2];
						}
					line[k++] = (r > 128 ? 'R' : (g > 128 ? 'G' : (b > 128 ? 'B' : (r ? 'r' : (g ? 'g' : (b ? 'b' : '.'))))));
				}
				line[k] = 0;
				printf("|%s|\n", line);
			}
		}
		/* coarse picture, one char per 4x8 block */
		for (y = 0; y < 320; y += 8) {
			char line[72]; int k = 0;
			for (x = 0; x < 240; x += 4) {
				int r = 0, g = 0, b = 0, i, j;
				for (j = 0; j < 8; j++)
					for (i = 0; i < 4; i++) {
						u8 *p = px + ((y + j) * 240 + x + i) * 4;
						if (p[0] > r) r = p[0];
						if (p[1] > g) g = p[1];
						if (p[2] > b) b = p[2];
					}
				line[k++] = (r > 128 ? 'R' : (g > 128 ? 'G' : (b > 128 ? 'B' : (r ? 'r' : (g ? 'g' : (b ? 'b' : '.'))))));
			}
			line[k] = 0;
			printf("|%s|\n", line);
		}
		for (y = 20; y < 320; y += 40) {
			printf("tri: row %3d:", y);
			for (x = 20; x < 240; x += 40) {
				u8 *p = px + (y * 240 + x) * 4;
				printf(" %02x%02x%02x", p[0], p[1], p[2]);
			}
			printf("\n");
		}
	}
	put("tri: done\n");
	return 0;
}
