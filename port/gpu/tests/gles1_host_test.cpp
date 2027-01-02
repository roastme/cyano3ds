// SPDX-License-Identifier: MIT OR Zlib
// gles1_host_test.cpp - host cells for the GLES1.1 frontend over pica::Gpu.
//
// Runs the GLTest card's 12 cells (1-9,A-E) plus indexed-quad, TexSubImage,
// MODULATE/COMBINE, stencil, indexed draw, DrawTex, FBO sample-back,
// lighting and fog probes against HostBackend (320x240 bottom screen).
// Each cell renders into a fresh, inset region of the default target and is
// judged on backend readback pixels; GL errors are checked after every cell
// and the model's broken()/missing() reports must stay empty overall.
#include "host_backend.hpp"
#include "gles1_emit.hpp"
#include "gles1_types.hpp"
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>
using u8 = unsigned char;
using u32 = unsigned int;

namespace {
gles1::HostBackend* BE = nullptr;
int failures = 0, checks = 0;
bool cellFail = false;
char cellName[64];

void note(const char* fmt, ...) {
    char buf[512];
    va_list ap; va_start(ap, fmt); std::vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    std::printf("  FAIL [%s] %s\n", cellName, buf);
    cellFail = true;
}
void nearPx(const char* what, const u8 px[4], int r, int g, int b, int tol = 28) {
    ++checks;
    if (std::abs((int)px[0] - r) > tol || std::abs((int)px[1] - g) > tol || std::abs((int)px[2] - b) > tol)
        note("%s: got (%d,%d,%d,a=%d) want ~(%d,%d,%d)", what, px[0], px[1], px[2], px[3], r, g, b);
}
void domCh(const char* what, const u8 px[4], int ch, int lo, int hi) { // ch 0=R 1=G 2=B
    ++checks;
    if ((int)px[ch] < lo || (int)px[ch] > hi) note("%s: channel %d = %d not in [%d,%d]", what, ch, px[ch], lo, hi);
}
void at(int x, int y, u8 px[4]) {
    auto t = BE->defaultTarget();
    if (!BE->readPixel(t, x, y, px)) { px[0] = px[1] = px[2] = px[3] = 0; note("readPixel(%d,%d) failed tgt=%08X %ux%u host=%p", x, y, t.color, t.width, t.height, BE->hostPtr(t.color)); }
}
void checkErr(const char* where) {
    ++checks;
    GLenum e = glGetError();
    if (e != GL_NO_ERROR) note("GL error 0x%X after %s", e, where);
}
void begin(const char* name) { std::snprintf(cellName, sizeof cellName, "%s", name); cellFail = false; (void)glGetError(); }
void end() {
    if (cellFail) ++failures;
    std::printf("%s %s\n", cellFail ? "FAIL" : "PASS", cellName);
}

// ---- ortho space shared by all cells: window coords, y down from top ----
constexpr int W = 320, H = 240;
void resetScene() {
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, (GLfloat)W, (GLfloat)H, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_ALPHA_TEST);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_LIGHTING); glDisable(GL_FOG);
    glDisable(GL_COLOR_MATERIAL); glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE); glStencilMask(0xFF);
    glActiveTexture(GL_TEXTURE1); glDisable(GL_TEXTURE_2D); glActiveTexture(GL_TEXTURE0); glDisable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
    glClearColor(0.1f, 0.1f, 0.2f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}
float POS[64 * 3], UV[64 * 2], COL[64 * 4], NRM[64 * 3];
int nPos = 0, nUv = 0, nCol = 0, nNrm = 0;
void beginV() { nPos = nUv = nCol = nNrm = 0; }
void v3(float x, float y, float z) { POS[nPos++] = x; POS[nPos++] = y; POS[nPos++] = z; }
void uv2(float u, float t) { UV[nUv++] = u; UV[nUv++] = t; }
void c4(float r, float g, float b, float a) { COL[nCol++] = r; COL[nCol++] = g; COL[nCol++] = b; COL[nCol++] = a; }
void n3(float x, float y, float z) { NRM[nNrm++] = x; NRM[nNrm++] = y; NRM[nNrm++] = z; }
void quadXY(float x, float y, float w, float h, float z) { v3(x, y, z); v3(x + w, y, z); v3(x, y + h, z); v3(x + w, y + h, z); }
void quadUV(float u0, float v0, float u1, float v1) { uv2(u0, v0); uv2(u1, v0); uv2(u0, v1); uv2(u1, v1); }
void drawArrays(GLenum m, int nv, bool uv, bool col, bool nrm = false) {
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, POS);
    if (uv) { glEnableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoordPointer(2, GL_FLOAT, 0, UV); }
    else glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    if (col) { glEnableClientState(GL_COLOR_ARRAY); glColorPointer(4, GL_FLOAT, 0, COL); }
    else glDisableClientState(GL_COLOR_ARRAY);
    if (nrm) { glEnableClientState(GL_NORMAL_ARRAY); glNormalPointer(GL_FLOAT, 0, NRM); }
    else glDisableClientState(GL_NORMAL_ARRAY);
    glDrawArrays(m, 0, nv);
}
void solidQuad(float x, float y, float w, float h, float z, float r, float g, float b, float a = 1) {
    glColor4f(r, g, b, a); beginV(); quadXY(x, y, w, h, z); drawArrays(GL_TRIANGLE_STRIP, 4, false, false);
}
void bindTex(GLuint t) { glBindTexture(GL_TEXTURE_2D, t); }
void texParam(GLenum p, GLint v) { glTexParameteri(GL_TEXTURE_2D, p, v); }

// ---- texture builders (mirror GL.java) -----------------------------------
std::vector<unsigned char> checkerRGBA(int size, int cell) {
    std::vector<unsigned char> b((size_t)size * size * 4);
    for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
        int v = (((x / cell) + (y / cell)) & 1) == 0 ? 255 : 24;
        int r = v, g = v, bl = v;
        if (x < cell && y < cell) { r = 255; g = 0; bl = 0; }              // BL marker (t=0)
        if (x >= size - cell && y >= size - cell) { r = 0; g = 255; bl = 0; } // TR marker
        if (x == size / 2) { r = 0; g = 0; bl = 255; }
        u8* p = &b[((size_t)y * size + x) * 4]; p[0] = u8(r); p[1] = u8(g); p[2] = u8(bl); p[3] = 255;
    }
    return b;
}
std::vector<unsigned char> solidRGBA(int size, int r, int g, int b) {
    std::vector<unsigned char> out((size_t)size * size * 4);
    for (size_t i = 0; i + 3 < out.size(); i += 4) { out[i] = u8(r); out[i + 1] = u8(g); out[i + 2] = u8(b); out[i + 3] = 255; }
    return out;
}
GLuint uploadRGBA(GLint filt, GLint wrap, const std::vector<unsigned char>& px, int w, int h) {
    GLuint t = 0; glGenTextures(1, &t); bindTex(t);
    texParam(GL_TEXTURE_MAG_FILTER, filt); texParam(GL_TEXTURE_MIN_FILTER, filt);
    texParam(GL_TEXTURE_WRAP_S, wrap); texParam(GL_TEXTURE_WRAP_T, wrap);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    return t;
}
std::vector<unsigned char> etc1Blob(int w, int h) {
    const int pal[4]{0xFFF, 0x0F0, 0x00F, 0x888};
    std::vector<unsigned char> b((size_t)(w / 4) * (h / 4) * 8);
    for (int by = 0; by < h / 4; ++by) for (int bx = 0; bx < w / 4; ++bx) {
        int c = pal[((bx / 4 + by / 4) & 3)];
        int r = (c >> 8) & 15, g = (c >> 4) & 15, bl = c & 15;
        u32 hi = u32(r) << 28 | u32(r) << 24 | u32(g) << 20 | u32(g) << 16 | u32(bl) << 12 | u32(bl) << 8;
        u8* p = &b[((size_t)by * (w / 4) + bx) * 8];
        p[0] = p[1] = p[2] = p[3] = 0; // indices first, header second (LE)
        p[4] = u8(hi); p[5] = u8(hi >> 8); p[6] = u8(hi >> 16); p[7] = u8(hi >> 24);
    }
    return b;
}
int pvrTwiddle(int xs, int ys, int xp, int yp) {
    int minDim = xs, maxValue = yp, tw = 0, src = 1, dst = 1, shift = 0;
    if (ys < xs) { minDim = ys; maxValue = xp; }
    while (src < minDim) {
        if (yp & src) tw |= dst;
        if (xp & src) tw |= dst << 1;
        src <<= 1; dst <<= 2; ++shift;
    }
    tw |= (maxValue >> shift) << (2 * shift);
    return tw;
}
int pvrQ5(int v) { int q = (v * 31 + 127) / 255; return q < 0 ? 0 : q > 31 ? 31 : q; }
void pvrColor(int w, int h, int wx, int wy, int wX, int wY, int ww, int wh, int rgb[3]) {
    int cx = wx * ww + ww / 2, cy = wy * wh + wh / 2, r = 32, g = 32, b = 32;
    if (cx * 3 < w) { r = 200; g = 20; b = 20; } else if (cx * 3 < 2 * w) { r = 20; g = 200; b = 20; } else { r = 20; g = 20; b = 200; }
    if (cy * 4 < h) { r = g = b = 220; }
    if (wx < 2 && wy < 2) { r = 230; g = 230; b = 30; }
    else if (wx >= wX - 2 && wy < 2) { r = 30; g = 230; b = 230; }
    else if (wx < 2 && wy >= wY - 2) { r = 230; g = 30; b = 230; }
    else if (wx >= wX - 2 && wy >= wY - 2) { r = g = b = 250; }
    rgb[0] = r; rgb[1] = g; rgb[2] = b;
}
std::vector<unsigned char> pvrBlob(int w, int h, bool two) {
    int ww = two ? 8 : 4, wh = 4, wX = w / ww, wY = h / wh;
    std::vector<unsigned char> buf((size_t)wX * wY * 8, 0);
    for (int wys = 0; wys < wY; ++wys) for (int wx = 0; wx < wX; ++wx) {
        int wy = wys, rgb[3];
        pvrColor(w, h, wx, wys, wX, wY, ww, wh, rgb);
        int r5 = pvrQ5(rgb[0]), g5 = pvrQ5(rgb[1]), b5 = pvrQ5(rgb[2]), b4 = b5 >> 1;
        int a16 = 0x8000 | (r5 << 10) | (g5 << 5) | (b4 << 1), b16 = 0x8000 | (r5 << 10) | (g5 << 5) | b5;
        u32 colour = (u32(b16) << 16) | u32(a16);
        size_t off = (size_t)pvrTwiddle(wX, wY, wx, wy) * 8;
        buf[off + 4] = u8(colour); buf[off + 5] = u8(colour >> 8); buf[off + 6] = u8(colour >> 16); buf[off + 7] = u8(colour >> 24);
    }
    return buf;
}
GLuint uploadCompressed(GLenum fmt, const std::vector<unsigned char>& blob, int w, int h) {
    GLuint t = 0; glGenTextures(1, &t); bindTex(t);
    texParam(GL_TEXTURE_MAG_FILTER, GL_NEAREST); texParam(GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    texParam(GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); texParam(GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, fmt, w, h, 0, (GLsizei)blob.size(), blob.data());
    checkErr("compressed upload");
    return t;
}
void texQuad(GLuint t, float x, float y, float w, float h, float u1 = 1, float v1 = 1) {
    bindTex(t); glEnable(GL_TEXTURE_2D); glColor4f(1, 1, 1, 1);
    beginV(); quadXY(x, y, w, h, 0); quadUV(0, v1, u1, 0); drawArrays(GL_TRIANGLE_STRIP, 4, true, false);
    glDisable(GL_TEXTURE_2D);
}
} // namespace

int main() {
    BE = new gles1::HostBackend();
    if (!BE->gpu() || !gles1::gles1Init(BE)) { std::printf("FAIL init (backend/emitter)\n"); return 1; }
    auto chk = [&]() { checkErr("cell"); };
    u8 p[4];

    // ---- cell 1: solid bars + triangle ------------------------------------
    begin("cell1-bars+triangle");
    resetScene();
    solidQuad(10, 10, 30, 30, 0, 1, 0, 0);
    solidQuad(50, 10, 30, 30, 0, 0, 1, 0);
    solidQuad(90, 10, 30, 30, 0, 0, 0, 1);
    beginV(); // triangle apex (150,12), base y=38: centre (150,32) inside
    v3(150, 12, 0); v3(136, 38, 0); v3(164, 38, 0);
    glColor4f(1, 1, 0, 1); drawArrays(GL_TRIANGLES, 3, false, false);
    at(25, 25, p); nearPx("red bar", p, 255, 0, 0);
    at(65, 25, p); nearPx("green bar", p, 0, 255, 0);
    at(105, 25, p); nearPx("blue bar", p, 0, 0, 255);
    at(150, 32, p); nearPx("triangle", p, 255, 255, 0);
    at(150, 60, p); nearPx("clear bg", p, 26, 26, 51);
    chk(); end();

    // ---- cell 2: vertex-colour gradient ------------------------------------
    begin("cell2-gradient");
    resetScene();
    beginV(); quadXY(10, 10, 60, 60, 0);
    c4(1, 0, 0, 1); c4(1, 1, 0, 1); c4(0, 1, 0, 1); c4(0, 0, 1, 1); // TL,TR,BL,BR
    drawArrays(GL_TRIANGLE_STRIP, 4, false, true);
    at(16, 16, p); domCh("TL red", p, 0, 190, 255); domCh("TL green<.5", p, 1, 0, 90);
    at(64, 16, p); domCh("TR yellow G", p, 1, 190, 255); domCh("TR yellow R", p, 0, 190, 255);
    at(16, 64, p); domCh("BL green", p, 1, 190, 255); domCh("BL red<.5", p, 0, 0, 90);
    at(64, 64, p); domCh("BR blue", p, 2, 190, 255);
    chk(); end();

    // ---- cell 3: checker texture (markers expose flip/mirror) --------------
    begin("cell3-texture");
    GLuint chkTex = uploadRGBA(GL_NEAREST, GL_CLAMP_TO_EDGE, checkerRGBA(64, 8), 64, 64);
    resetScene();
    texQuad(chkTex, 10, 10, 60, 60);
    at(14, 66, p); domCh("BL marker red R", p, 0, 190, 255); domCh("BL marker red G<.5", p, 1, 0, 90); // v=0 bottom-left
    at(66, 14, p); domCh("TR marker green G", p, 1, 190, 255); domCh("TR marker green R<.5", p, 0, 0, 90);
    at(40, 40, p); domCh("blue column B", p, 2, 190, 255); domCh("blue column R<.5", p, 0, 0, 90);
    chk(); end();

    // ---- indexed quad ------------------------------------------------------
    begin("indexed-quad");
    resetScene();
    {
        float pos[4][3] = {{10, 10, 0}, {70, 10, 0}, {10, 50, 0}, {70, 50, 0}};
        unsigned short idx[6] = {0, 1, 2, 1, 3, 2};
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3, GL_FLOAT, 0, pos);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY); glDisableClientState(GL_COLOR_ARRAY);
        glColor4f(0, 1, 1, 1);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        glColor4f(1, 0, 1, 1); // second quad, reversed winding {0,2,1, 1,2,3}
        beginV(); quadXY(90, 10, 60, 40, 0);
        float p2[4][3]; for (int i = 0; i < 4; ++i) { p2[i][0] = POS[i * 3]; p2[i][1] = POS[i * 3 + 1]; p2[i][2] = 0; }
        unsigned short idx2[6] = {0, 2, 1, 1, 2, 3};
        glVertexPointer(3, GL_FLOAT, 0, p2);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx2);
    }
    at(40, 30, p); nearPx("indexed cyan", p, 0, 255, 255);
    at(120, 30, p); nearPx("indexed magenta rev", p, 255, 0, 255);
    at(5, 5, p); nearPx("outside indexed", p, 26, 26, 51);
    chk(); end();

    // ---- cell 4: REPEAT tiling ---------------------------------------------
    begin("cell4-repeat");
    resetScene();
    {
        GLuint t1 = uploadRGBA(GL_LINEAR, GL_REPEAT, checkerRGBA(64, 8), 64, 64);
        texQuad(t1, 10, 10, 60, 60, 3, 3);
        at(66, 14, p); domCh("repeat tiles (marker again)", p, 1, 160, 255);
    }
    chk(); end();

    // ---- cell 5/6: NPOT 1024x512 corners / 256x512 --------------------------
    begin("cell5-npot-1024x512");
    resetScene();
    {
        const int w = 1024, h = 512, m = 96;
        std::vector<unsigned char> b((size_t)w * h * 4);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            int r = 40, g = 40, bl = 40;
            int cx = x < m ? 0 : x >= w - m ? 1 : -1, cy = y < m ? 0 : y >= h - m ? 1 : -1;
            if (cx >= 0 && cy >= 0) { r = cx == 0 ? 255 : 0; g = cy == 0 ? 255 : 0; bl = 0; }
            else if (std::abs(y - h / 2) < 16) { r = 0; g = 255; bl = 255; }
            else if (std::abs(x - w / 2) < 16) { r = 255; g = 0; bl = 255; }
            unsigned char* q = &b[((size_t)y * w + x) * 4]; q[0] = u8(r); q[1] = u8(g); q[2] = u8(bl); q[3] = 255;
        }
        GLuint t2 = uploadRGBA(GL_NEAREST, GL_CLAMP_TO_EDGE, b, w, h);
        texQuad(t2, 10, 10, 60, 60);
        at(13, 67, p); nearPx("NPOT BL corner (yellow)", p, 255, 255, 0);
        at(13, 13, p); nearPx("NPOT TL corner (red)", p, 255, 0, 0);
        at(40, 40, p); nearPx("NPOT centre cross (cyan)", p, 0, 255, 255);
    }
    chk(); end();

    begin("cell6-oddshape-256x512");
    resetScene();
    {
        GLuint t3 = uploadRGBA(GL_NEAREST, GL_CLAMP_TO_EDGE, solidRGBA(8, 255, 128, 0), 256, 512);
        // solidRGBA made 8x8; rebuild proper size below via SubImage-free path:
        std::vector<unsigned char> big((size_t)256 * 512 * 4);
        for (size_t i = 0; i + 3 < big.size(); i += 4) { big[i] = 255; big[i + 1] = 128; big[i + 2] = 0; big[i + 3] = 255; }
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, big.data());
        texQuad(t3, 10, 10, 60, 60);
        at(40, 40, p); nearPx("oddshape solid", p, 255, 128, 0);
    }
    chk(); end();

    // ---- cell 7: ETC1 --------------------------------------------------------
    begin("cell7-etc1");
    resetScene();
    solidQuad(10, 10, 60, 60, 0, 0.2f, 0.2f, 0.2f);
    {
        GLuint et = uploadCompressed(GL_ETC1_RGB8_OES, etc1Blob(128, 128), 128, 128);
        texQuad(et, 16, 16, 48, 48);
        at(12, 12, p); nearPx("etc1 grey ring", p, 51, 51, 51, 40);
        at(19, 61, p); nearPx("etc1 white block", p, 255, 255, 255, 48);
        at(25, 61, p); domCh("etc1 green block G", p, 1, 200, 255); domCh("etc1 green block R<.4", p, 0, 0, 100);
        at(31, 61, p); domCh("etc1 blue block B", p, 2, 200, 255);
    }
    chk(); end();

    // ---- cell 8: alpha test --------------------------------------------------
    begin("cell8-alphatest");
    resetScene();
    {
        const float al[4]{1.0f, 0.75f, 0.25f, 0.0f};
        glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, 0.5f);
        bindTex(chkTex); glEnable(GL_TEXTURE_2D);
        for (int i = 0; i < 4; ++i) {
            int qx = 10 + (i % 2) * 30, qy = 10 + (i / 2) * 30;
            glDisable(GL_TEXTURE_2D); solidQuad((float)qx, (float)qy, 30, 30, 0, 1, 1, 1);
            glEnable(GL_TEXTURE_2D); glColor4f(1, 0, 0, al[i]);
            beginV(); quadXY((float)qx, (float)qy, 30, 30, 0); quadUV(0, 0, 1, 1);
            drawArrays(GL_TRIANGLE_STRIP, 4, true, false);
        }
        glDisable(GL_ALPHA_TEST); glDisable(GL_TEXTURE_2D);
        at(17, 17, p); domCh("alpha1 red R", p, 0, 190, 255); domCh("alpha1 red G<.5", p, 1, 0, 90);
        at(47, 17, p); domCh("alpha.75 red R", p, 0, 190, 255);
        at(17, 47, p); nearPx("alpha.25 white kept", p, 255, 255, 255, 40);
        at(47, 47, p); nearPx("alpha0 white kept", p, 255, 255, 255, 40);
    }
    chk(); end();

    // ---- cell 9: blend --------------------------------------------------------
    begin("cell9-blend");
    resetScene();
    texQuad(chkTex, 10, 10, 60, 60, 2, 2);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    solidQuad(10, 10, 30, 60, 0, 0, 0.6f, 1, 0.5f);
    glDisable(GL_BLEND);
    at(55, 40, p); // unblended checker near centre: white or green marker or blue col
    ++checks; if (p[0] < 100 && p[1] < 100 && p[2] < 100) note("blend right half lost checker: (%d,%d,%d)", p[0], p[1], p[2]);
    at(20, 20, p); domCh("blend left G raised", p, 1, 80, 255);
    chk(); end();

    // ---- cell A: multitexture MODULATE ---------------------------------------
    begin("cellA-multitexture");
    resetScene();
    {
        GLuint mag = uploadRGBA(GL_NEAREST, GL_CLAMP_TO_EDGE, solidRGBA(8, 255, 0, 255), 8, 8);
        GLuint grn = uploadRGBA(GL_NEAREST, GL_CLAMP_TO_EDGE, solidRGBA(8, 0, 255, 0), 8, 8);
        glActiveTexture(GL_TEXTURE1); bindTex(mag); glEnable(GL_TEXTURE_2D);
        texParam(GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); texParam(GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLfloat)GL_MODULATE);
        glActiveTexture(GL_TEXTURE0); bindTex(chkTex);
        texParam(GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); texParam(GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLfloat)GL_MODULATE);
        glEnable(GL_TEXTURE_2D);
        glColor4f(1, 1, 1, 1); beginV(); quadXY(10, 10, 60, 30, 0); quadUV(0, 1, 1, 0); drawArrays(GL_TRIANGLE_STRIP, 4, true, false);
        glActiveTexture(GL_TEXTURE1); bindTex(grn);
        beginV(); quadXY(10, 40, 60, 30, 0); quadUV(0, 1, 1, 0); drawArrays(GL_TRIANGLE_STRIP, 4, true, false);
        glActiveTexture(GL_TEXTURE1); glDisable(GL_TEXTURE_2D); glActiveTexture(GL_TEXTURE0); glDisable(GL_TEXTURE_2D);
        at(13, 37, p); domCh("multi magenta R", p, 0, 190, 255); domCh("multi magenta G<.5", p, 1, 0, 90);
        at(66, 43, p); domCh("multi green G", p, 1, 190, 255); domCh("multi green R<.5", p, 0, 0, 90);
    }
    chk(); end();

    // ---- MODULATE / COMBINE / REPLACE env probes ------------------------------
    begin("texenv-modulate-combine");
    resetScene();
    {
        GLuint half = uploadRGBA(GL_NEAREST, GL_CLAMP_TO_EDGE, solidRGBA(8, 128, 128, 128), 8, 8);
        bindTex(half); glEnable(GL_TEXTURE_2D);
        glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLfloat)GL_MODULATE);
        glColor4f(1, 0, 0, 1); beginV(); quadXY(10, 10, 30, 30, 0); quadUV(0, 0, 1, 1); drawArrays(GL_TRIANGLE_STRIP, 4, true, false);
        glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLfloat)GL_REPLACE);
        beginV(); quadXY(50, 10, 30, 30, 0); quadUV(0, 0, 1, 1); drawArrays(GL_TRIANGLE_STRIP, 4, true, false);
        float envBlue[4] = {0, 0, 1, 1}; glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, envBlue);
        glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLfloat)GL_COMBINE);
        glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_INTERPOLATE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_RGB, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_SRC_COLOR);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_RGB, GL_CONSTANT);
        glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB, GL_SRC_COLOR);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC2_RGB, GL_PRIMARY_COLOR);
        glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_RGB, GL_SRC_ALPHA);
        glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_ALPHA, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA, GL_SRC_ALPHA);
        glColor4f(1, 0, 0, 0); // alpha=0 -> interpolate selects Arg1 (CONSTANT blue)
        beginV(); quadXY(90, 10, 30, 30, 0); quadUV(0, 1, 1, 0); drawArrays(GL_TRIANGLE_STRIP, 4, true, false);
        glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLfloat)GL_MODULATE);
        glDisable(GL_TEXTURE_2D);
        at(25, 25, p); domCh("modulate R~128", p, 0, 90, 170); domCh("modulate G~0", p, 1, 0, 60);
        at(65, 25, p); nearPx("replace grey", p, 128, 128, 128, 40);
        at(105, 25, p); nearPx("combine interp to blue", p, 0, 0, 255, 60);
    }
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE); // leave combine mode
    chk(); end();

    // ---- cell B: depth test ----------------------------------------------------
    begin("cellB-depth");
    resetScene();
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); glClearDepthf(1);
    glClear(GL_DEPTH_BUFFER_BIT);
    solidQuad(10, 10, 60, 60, -0.5f, 0, 0, 1);      // far blue (in GL ortho(-1,1), -z is further)
    glColor4f(1, 0, 0, 1);                            // near red triangle, drawn second
    beginV(); v3(40, 16, 0); v3(64, 64, 0); v3(16, 64, 0); drawArrays(GL_TRIANGLES, 3, false, false);
    glDisable(GL_DEPTH_TEST);
    at(40, 55, p); nearPx("depth near red wins", p, 255, 0, 0);
    at(16, 16, p); nearPx("depth far blue kept", p, 0, 0, 255);
    chk(); end();

    // ---- stencil ----------------------------------------------------------------
    begin("stencil");
    resetScene();
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 7, 0xFF); glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE); glStencilMask(0xFF);
    glClearStencil(0); glClear(GL_STENCIL_BUFFER_BIT);
    solidQuad(10, 10, 60, 30, 0, 0, 0, 0);            // writes stencil=7 on top band
    glStencilFunc(GL_EQUAL, 7, 0xFF);
    solidQuad(10, 10, 60, 60, 0, 0, 1, 0);            // green only where stencil==7
    glDisable(GL_STENCIL_TEST);
    at(40, 20, p); nearPx("stencil passes top", p, 0, 255, 0);
    at(40, 55, p); nearPx("stencil blocks bottom", p, 26, 26, 51);
    chk(); end();

    // ---- cell C: scissor + colour mask ------------------------------------------
    begin("cellC-scissor-colormask");
    resetScene();
    solidQuad(10, 10, 60, 60, 0, 1, 1, 1);
    glEnable(GL_SCISSOR_TEST); glScissor(10, H - 40, 30, 30); // top-left 30x30 in GL coords
    solidQuad(10, 10, 60, 30, 0, 1, 0, 0);
    glDisable(GL_SCISSOR_TEST);
    solidQuad(10, 40, 60, 30, 0, 1, 1, 1);
    glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_FALSE);
    solidQuad(10, 40, 60, 30, 0, 1, 0, 0);            // only G writable: white+red -> magenta
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    at(20, 20, p); nearPx("scissor left red", p, 255, 0, 0);
    at(55, 20, p); nearPx("scissor right white", p, 255, 255, 255, 40);
    at(40, 55, p); nearPx("colormask magenta", p, 255, 0, 255, 40);
    chk(); end();

    // ---- cell D/E: PVRTC 4bpp / 2bpp ---------------------------------------------
    for (int k = 0; k < 2; ++k) {
        begin(k ? "cellE-pvrtc2bpp" : "cellD-pvrtc4bpp");
        resetScene();
        solidQuad(10, 10, 60, 60, 0, 0.2f, 0.2f, 0.2f);
        GLuint pt = uploadCompressed(k ? GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG : GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG,
                                     pvrBlob(64, 64, k != 0), 64, 64);
        texQuad(pt, 16, 16, 48, 48);
        at(12, 12, p); nearPx("pvr grey ring", p, 51, 51, 51, 40);
        ++checks; if (p[0] > 120) note("grey ring overwritten");
        at(20, 20, p); domCh("pvr TL corner R", p, 0, 190, 255); domCh("pvr TL corner G", p, 1, 190, 255); domCh("pvr TL corner B<.5", p, 2, 0, 110);
        at(60, 20, p); domCh("pvr TR corner R", p, 0, 0, 110); domCh("pvr TR corner G", p, 1, 190, 255); domCh("pvr TR corner B", p, 2, 190, 255);
        at(20, 60, p); domCh("pvr BL corner R", p, 0, 190, 255); domCh("pvr BL corner B", p, 2, 190, 255); domCh("pvr BL corner G<.5", p, 1, 0, 110);
        chk(); end();
    }

    // ---- glTexSubImage2D ------------------------------------------------------------
    begin("texsubimage");
    resetScene();
    {
        GLuint t = uploadRGBA(GL_NEAREST, GL_CLAMP_TO_EDGE, solidRGBA(64, 255, 0, 0), 64, 64);
        std::vector<unsigned char> patch((size_t)16 * 16 * 4);
        for (size_t i = 0; i + 3 < patch.size(); i += 4) { patch[i] = 0; patch[i + 1] = 0; patch[i + 2] = 255; patch[i + 3] = 255; }
        bindTex(t);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 32, 32, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, patch.data());
        checkErr("texsubimage upload");
        texQuad(t, 10, 10, 64, 64);
        at(20, 20, p); nearPx("subimage base red", p, 255, 0, 0, 40);
        at(50, 34, p); nearPx("subimage patch blue", p, 0, 0, 255, 40);
    }
    chk(); end();

    // ---- glReadPixels -----------------------------------------------------------------
    begin("readpixels");
    resetScene();
    solidQuad(10, 10, 40, 40, 0, 0, 1, 0.5f);
    {
        unsigned char buf[4 * 4] = {};
        glReadPixels(20, H - 30, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, buf); // GL y from bottom
        ++checks; if (!(buf[1] > 190 && buf[0] < 90)) note("readpixels green: (%d,%d,%d)", buf[0], buf[1], buf[2]);
        unsigned char buf2[4] = {};
        glReadPixels(200, 100, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, buf2);
        ++checks; if (!(buf2[0] > 10 && buf2[0] < 60)) note("readpixels clear bg: (%d,%d,%d)", buf2[0], buf2[1], buf2[2]);
    }
    chk(); end();

    // ---- glDrawTexOES -------------------------------------------------------------------
    begin("drawtexoes");
    resetScene();
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, (GLfloat)W, (GLfloat)H, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    bindTex(chkTex); glEnable(GL_TEXTURE_2D); glColor4f(1, 1, 1, 1);
    glDrawTexiOES(10, H - 70, 0, 60, 60);
    glDisable(GL_TEXTURE_2D);
    at(40, 40, p);
    ++checks; if (p[0] < 60 && p[2] < 60) note("drawtex drew nothing/black (%d,%d,%d)", p[0], p[1], p[2]);
    chk(); end();

    // ---- FBO render-to-texture + sample back ---------------------------------------------
    begin("fbo-render-to-texture");
    resetScene();
    {
        GLuint fbo = 0, rb = 0;
        glGenFramebuffersOES(1, &fbo); glGenRenderbuffersOES(1, &rb);
        glBindFramebufferOES(GL_FRAMEBUFFER_OES, fbo);
        GLuint ft = uploadRGBA(GL_NEAREST, GL_CLAMP_TO_EDGE, solidRGBA(64, 0, 0, 0), 64, 64);
        glFramebufferTexture2DOES(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_TEXTURE_2D, ft, 0);
        glBindRenderbufferOES(GL_RENDERBUFFER_OES, rb);
        glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_DEPTH_COMPONENT24_OES, 64, 64);
        glFramebufferRenderbufferOES(GL_FRAMEBUFFER_OES, GL_DEPTH_ATTACHMENT_OES, GL_RENDERBUFFER_OES, rb);
        GLenum st = glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES);
        ++checks; if (st != GL_FRAMEBUFFER_COMPLETE_OES) note("FBO status 0x%X", st);
        glViewport(0, 0, 64, 64);
        glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, 64, 64, 0, -1, 1);
        glMatrixMode(GL_MODELVIEW); glLoadIdentity();
        glColor4f(1, 0.5f, 0, 1); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        beginV(); quadXY(8, 8, 48, 48, 0); drawArrays(GL_TRIANGLE_STRIP, 4, false, false);
        glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);
        glViewport(0, 0, W, H);
        glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, (GLfloat)W, (GLfloat)H, 0, -1, 1);
        glMatrixMode(GL_MODELVIEW); glLoadIdentity();
        texQuad(ft, 10, 10, 60, 60);
        at(40, 40, p); nearPx("fbo texture orange", p, 255, 128, 0, 45);
        at(13, 13, p); nearPx("fbo texture black corner", p, 0, 0, 0, 40);
    }
    chk(); end();

    // ---- lighting ---------------------------------------------------------------------------
    begin("lighting");
    resetScene();
    glEnable(GL_LIGHTING);
    float amb[4] = {0.1f, 0.1f, 0.1f, 1}, dif[4] = {0, 0.8f, 0, 1}, pos4[4] = {0, 0, 1, 0};
    glLightfv(GL_LIGHT0, GL_AMBIENT, amb); glLightfv(GL_LIGHT0, GL_DIFFUSE, dif); glLightfv(GL_LIGHT0, GL_POSITION, pos4);
    glEnable(GL_LIGHT0);
    float mamb[4] = {0.2f, 0.2f, 0.2f, 1}, mdif[4] = {0.8f, 0.8f, 0.8f, 1};
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, mamb); glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, mdif);
    float lm[4] = {0.2f, 0.2f, 0.2f, 1}; glLightModelfv(GL_LIGHT_MODEL_AMBIENT, lm);
    beginV(); quadXY(10, 10, 60, 60, 0);
    for (int i = 0; i < 4; ++i) n3(0, 0, 1);
    drawArrays(GL_TRIANGLE_STRIP, 4, false, false, true);
    glDisable(GL_LIGHTING); glDisable(GL_LIGHT0);
    at(40, 40, p); domCh("lit green", p, 1, 130, 255); domCh("lit red low", p, 0, 0, 100);
    chk(); end();

    // ---- fog (linear, eye-z from ortho -1..1 in draw coords) ---------------------------------
    begin("fog-linear");
    resetScene();
    {
        // ortho(0,W,H,0,-1,1): eye z = -z_ndc... draw z=0 -> eye z ~0; use near/far
        // band via two quads at z=0 (no fog) and z=-0.9 (far, fogged).
        glEnable(GL_FOG);
        glFogf(GL_FOG_MODE, (GLfloat)GL_LINEAR_FOG);
        glFogf(GL_FOG_START, 0.0f); glFogf(GL_FOG_END, 1.0f);
        float fc[4] = {1, 0, 0, 1}; glFogfv(GL_FOG_COLOR, fc);
        solidQuad(10, 10, 30, 30, 0.9f, 0, 0, 1);     // near (z=+0.9 -> depth~0.05): stays blue-ish
        solidQuad(50, 10, 30, 30, -0.9f, 0, 0, 1);    // far (z=-0.9 -> depth~0.95): fogged toward red
        glDisable(GL_FOG);
        at(25, 25, p); domCh("fog near blue B", p, 2, 180, 255); domCh("fog near R low", p, 0, 0, 110);
        at(65, 25, p); domCh("fog far R raised", p, 0, 120, 255);
    }
    chk(); end();

    // ---- final model invariants ---------------------------------------------------------------
    begin("model-invariants");
    ++checks;
    if (!BE->broken().empty()) { for (auto& s : BE->broken()) std::printf("  broken: %s\n", s.c_str()); note("Gpu::broken() non-empty"); }
    ++checks;
    if (!BE->missing().empty()) { for (auto& s : BE->missing()) std::printf("  missing: %s\n", s.c_str()); note("Gpu::missing() non-empty"); }
    end();

    std::printf("checks=%d failed-cells=%d => %s\n", checks, failures, failures ? "FAIL" : "PASS");
    gles1::gles1Shutdown();
    delete BE;
    return failures ? 1 : 0;
}
