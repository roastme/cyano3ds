// SPDX-License-Identifier: MIT
// citrogx_smoke.cpp - standalone Linux /dev/pica proof for device_linux.
//
// Renders a rotating colored cube with the NovaGL "clipspace" DVLB
// shader onto the 320x240 bottom-screen target (device::screen()),
// reads it back through PPF (device::capture()), verifies the frame
// is not empty, and prints build/gpu/vramFree telemetry. Exit code 0
// = PASS (non-empty frame), 1 = FAIL, 2 = SKIP (no /dev/pica).
//
// Build (host syntax check; real run needs the Cyano3DS guest):
//   g++ -std=c++20 -fno-rtti -fno-exceptions -pthread 
//     -Iport/gpu/citrogx/src -Iport/gpu/citrogx/include 
//     -Iport/gpu/citrogx_linux -Iport/kernel/include/uapi
//     port/gpu/citrogx_linux/citrogx_smoke.cpp 
//     port/gpu/citrogx_linux/device_linux.cpp -o citrogx-smoke

#include "device_linux.hpp"
#include "clipspace_shbin.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <linux/ctr_pica.h>
#include <sys/stat.h>
#include <unistd.h>
#include <ctime>

namespace {

using namespace citrogx;
namespace dev = citrogx::device;

// ---- DVLB upload (adapted from citrogx/host/shader.cpp) ----------------

namespace vsh {
enum : unsigned {
    OutputCount = 0x04F, OutputMap = 0x050, OutAttrMode = 0x064, OutAttrClock = 0x06F,
    GeostageCfg = 0x229, VshComMode = 0x244, VshOutTotal1 = 0x24A, VshOutTotal2 = 0x251,
    GshMisc0 = 0x252, GeostageCfg2 = 0x253, GshMisc1 = 0x254, PrimCfg = 0x25E,
    GshInputCfg = 0x289, CodeEnd = 0x2BF, Bools = 0x2B0,
    Integers = 0x2B1, Entry = 0x2BA, OutputMask = 0x2BD, UniformIndex = 0x2C0,
    UniformData = 0x2C1, CodeIndex = 0x2CB, CodeData = 0x2CC,
    DescriptorIndex = 0x2D5, DescriptorData = 0x2D6,
};
constexpr std::uint8_t kSlot[] = {0, 4, 8, 12, 16, 14, 22, 31, 18}; // pos,quat,color,tex0,tex0W,tex1,tex2,-,view
constexpr std::uint32_t kNoSlot = 0x1F;

std::uint32_t wordAt(const unsigned char* p) {
    std::uint32_t v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

// Multi-value command to a single register (fixed-register burst, bit 31 = 0).
void commandBurst(Words& w, unsigned number, const std::uint32_t* values, unsigned count) {
    w.burst(number, values, count);
}
void table(Words& w, unsigned index, unsigned data, const std::uint32_t* values, unsigned count) {
    constexpr unsigned kMost = 128;
    w.one(index, 0);
    for (unsigned i = 0; i < count; i += kMost) {
        const unsigned n = count - i < kMost ? count - i : kMost;
        commandBurst(w, data, values + i, n);
    }
}

// Upload the embedded clipspace DVLB. Returns false on parse failure.
bool uploadClipspace(Words& w) {
    const unsigned char* b = kClipspaceShbin;
    const unsigned size = sizeof kClipspaceShbin;
    if (size < 8 || std::memcmp(b, "DVLB", 4)) {
        return false;
    }
    const std::uint32_t count = wordAt(b + 4);
    if (!count || count > size / 4) {
        return false;
    }
    const unsigned program = 8 + 4 * count;
    if (program + 0x28 > size || std::memcmp(b + program, "DVLP", 4)) {
        return false;
    }
    const std::uint32_t codeOff = wordAt(b + program + 8), codeSize = wordAt(b + program + 12);
    const std::uint32_t descOff = wordAt(b + program + 16), descSize = wordAt(b + program + 20);
    const unsigned char* code = b + program + codeOff;
    const unsigned char* desc = b + program + descOff;
    if (codeOff + codeSize * 4 > size || descOff + descSize * 8 > size) {
        return false;
    }
    const std::uint32_t dvleOff = wordAt(b + 8);
    if (dvleOff + 0x40 > size || std::memcmp(b + dvleOff, "DVLE", 4)) {
        return false;
    }
    const unsigned char* e = b + dvleOff;
    const std::uint32_t mainOff = wordAt(e + 8);
    const std::uint32_t constSize = wordAt(e + 0x1C), constOff = wordAt(e + 0x18);
    const std::uint32_t outSize = wordAt(e + 0x2C), outOff = wordAt(e + 0x28);
    if (constOff + constSize * 20 > size || outOff + outSize * 8 > size) {
        return false;
    }
    // Initialize geometry engine (libctru shaderProgramConfigure).
    w.one(vsh::GeostageCfg, 0, 0x3);
    w.one(vsh::GeostageCfg2, 0, 0x3);
    w.one(vsh::VshComMode, 0, 0x1);
    // Code + descriptors (every other word).
    std::uint32_t codeWords[512];
    if (codeSize > 512) {
        return false;
    }
    for (std::uint32_t i = 0; i < codeSize; ++i) {
        codeWords[i] = wordAt(code + 4 * i);
    }
    table(w, vsh::CodeIndex, vsh::CodeData, codeWords, codeSize);
    w.one(vsh::CodeEnd, 1);
    std::uint32_t descs[128];
    if (descSize > 128) {
        return false;
    }
    for (std::uint32_t i = 0; i < descSize; ++i) {
        descs[i] = wordAt(desc + 8 * i);
    }
    table(w, vsh::DescriptorIndex, vsh::DescriptorData, descs, descSize);
    // Constants (floats pack W-first into 3 words).
    std::uint32_t on = 0;
    for (std::uint32_t i = 0; i < constSize; ++i) {
        const unsigned char* c = b + dvleOff + constOff + 20 * i;
        const std::uint16_t type = std::uint16_t(c[0] | c[1] << 8);
        const std::uint16_t id = std::uint16_t(c[2] | c[3] << 8);
        const std::uint32_t data[4]{wordAt(c + 4), wordAt(c + 8), wordAt(c + 12), wordAt(c + 16)};
        if (type == 0) { // bool
            on |= (data[0] & 1) << id;
        } else if (type == 1) { // int bytes
            w.one(vsh::Integers + id, data[0]);
        } else if (type == 2) { // floats
            const std::uint32_t packed[3]{data[3] << 8 | (data[2] >> 16 & 255),
                                          data[2] << 16 | (data[1] >> 8 & 0xFFFF),
                                          data[1] << 24 | (data[0] & 0xFFFFFF)};
            w.one(vsh::UniformIndex, id);
            commandBurst(w, vsh::UniformData, packed, 3);
        }
    }
    w.one(vsh::Bools, 0x7FFF0000u | on);
    // Outputs + outmapClock/outmapMode (libctru shbin.c).
    std::uint32_t map[16];
    for (auto& m : map) {
        m = kNoSlot * 0x01010101u;
    }
    std::uint32_t mask = 0, outClock = 0, outMode = 0;
    for (std::uint32_t i = 0; i < outSize; ++i) {
        const unsigned char* o = b + dvleOff + outOff + 8 * i;
        const std::uint16_t type = std::uint16_t(o[0] | o[1] << 8);
        const std::uint16_t regID = std::uint16_t(o[2] | o[3] << 8);
        const std::uint8_t omask = o[4];
        if (regID >= 16 || type >= sizeof kSlot) {
            continue;
        }
        mask |= 1u << regID;
        switch (type) {
        case 0: if (omask & 4) outClock |= 1u << 0; break;
        case 1: outClock |= 1u << 24; break;
        case 2: outClock |= 1u << 1; break;
        case 3: outClock |= 1u << 8; outMode = 1; break;
        case 4: outClock |= 1u << 16; outMode = 1; break;
        case 5: outClock |= 1u << 9; outMode = 1; break;
        case 6: outClock |= 1u << 10; outMode = 1; break;
        case 8: outClock |= 1u << 24; break;
        default: break;
        }
        std::uint32_t slot = kSlot[type];
        for (unsigned c = 0; c < 4; ++c) {
            if (omask >> c & 1) {
                map[regID] = (map[regID] & ~(255u << 8 * c)) | slot++ << 8 * c;
            }
        }
    }
    unsigned used = 0;
    for (unsigned r = 0; r < 16; ++r) {
        if (mask >> r & 1) {
            w.one(vsh::OutputMap + used++, map[r]);
        }
    }
    const std::uint32_t totalM1 = used ? used - 1 : 0;
    w.one(vsh::Entry, 0x7FFF0000u | (mainOff & 0xFFFF));
    w.one(vsh::OutputMask, mask);
    w.one(vsh::VshOutTotal1, totalM1);
    w.one(vsh::VshOutTotal2, totalM1);
    w.one(vsh::PrimCfg, totalM1, 0x1);
    w.one(vsh::OutputCount, used);
    w.one(vsh::OutAttrMode, outMode);
    w.one(vsh::OutAttrClock, outClock);
    // Geostage disabled defaults.
    w.one(vsh::GeostageCfg, 0, 0xA);
    w.one(vsh::GshMisc0, 0);
    w.one(vsh::GshMisc1, 0);
    w.one(vsh::GshInputCfg, 0xA0000000u);
    return true;
}

} // namespace vsh

void reportLine(const char* line) {
    std::fprintf(stderr, "[citrogx-smoke] %s", line);
    if (line[0] && line[std::strlen(line) - 1] != '\n') {
        std::fprintf(stderr, "\n");
    }
    std::fflush(stderr);
}

// ---- cube geometry -------------------------------------------------------
// Clip-space vertices (the shader applies only the rotation tilt), so
// bake a simple MVP on the CPU: perspective * rotY * rotX. 24 vertices
// (4 per face), stride 20 bytes: pos float4(16) + color ubyte4(4).
// Attribute slots: 0 = position float4, 4 = color byte4; texcoord
// slot 2 is a fixed attribute.

struct Vert {
    float x, y, z, w;
    std::uint8_t r, g, b, a;
};

void mul(float o[4][4], const float a[4][4], const float b[4][4]) {
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            float s = 0;
            for (int k = 0; k < 4; ++k) {
                s += a[i][k] * b[k][j];
            }
            o[i][j] = s;
        }
    }
}
void apply(float o[4], const float m[4][4], float x, float y, float z) {
    const float v[4]{x, y, z, 1.f};
    for (int i = 0; i < 4; ++i) {
        float s = 0;
        for (int k = 0; k < 4; ++k) {
            s += m[i][k] * v[k];
        }
        o[i] = s;
    }
}

const std::uint16_t kIndices[] = {
    0, 1, 2, 2, 1, 3,       // front (+z)
    4, 7, 5, 5, 7, 6,       // back (-z)
    8, 9, 10, 10, 9, 11,    // right (+x)
    12, 15, 13, 13, 15, 14, // left (-x)
    16, 17, 18, 18, 17, 19, // top (+y)
    20, 23, 21, 21, 23, 22, // bottom (-y)
};

void makeCube(Vert* out, float ang) {
    // Local cube corners per face (CCW front), colors distinct per face.
    struct Face {
        float c[4][3];
        std::uint8_t col[4];
    };
    const float s = 0.6f;
    const Face faces[6] = {
        {{{-s, -s, s}, {s, -s, s}, {-s, s, s}, {s, s, s}}, {255, 80, 80, 255}},   // +z red
        {{{s, -s, -s}, {-s, -s, -s}, {s, s, -s}, {-s, s, -s}}, {80, 255, 80, 255}}, // -z green
        {{{s, -s, s}, {s, -s, -s}, {s, s, s}, {s, s, -s}}, {80, 80, 255, 255}},   // +x blue
        {{{-s, -s, -s}, {-s, -s, s}, {-s, s, -s}, {-s, s, s}}, {255, 255, 80, 255}}, // -x yellow
        {{{-s, s, s}, {s, s, s}, {-s, s, -s}, {s, s, -s}}, {255, 80, 255, 255}},  // +y magenta
        {{{-s, -s, -s}, {s, -s, -s}, {-s, -s, s}, {s, -s, s}}, {80, 255, 255, 255}}, // -y cyan
    };
    const float ca = std::cos(ang), sa = std::sin(ang);
    const float cb = std::cos(ang * 0.7f), sb = std::sin(ang * 0.7f);
    const float ry[4][4] = {{ca, 0, sa, 0}, {0, 1, 0, 0}, {-sa, 0, ca, 0}, {0, 0, 0, 1}};
    const float rx[4][4] = {{1, 0, 0, 0}, {0, cb, -sb, 0}, {0, sb, cb, 0}, {0, 0, 0, 1}};
    float m[4][4], view[4][4];
    mul(m, rx, ry);
    // view: translate z -3, then perspective (fov 60deg, aspect 4/3,
    // near 0.1 far 10 mapped to PICA z in [-w, 0]).
    const float f = 1.f / std::tan(0.523599f); // 1/tan(30deg)
    const float n = 0.1f, fa = 10.f;
    float persp[4][4] = {};
    persp[0][0] = f * 0.75f;
    persp[1][1] = f;
    persp[2][2] = fa / (n - fa);
    persp[2][3] = -n * fa / (n - fa);
    persp[3][2] = -1.f;
    float trans[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, -3.f}, {0, 0, 0, 1}};
    mul(view, persp, trans);
    float full[4][4];
    mul(full, view, m);
    // PICA z-fixup: shader clamps z to [-w, 0]; GL z in [-w, w] maps
    // via z *= 0.5, z -= 0.5*w. Fold into the matrix before return.
    float fix[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 0.5f, 0}, {0, 0, 0, 1}};
    fix[2][3] = 0; // w row handled below: z' = 0.5*z - 0.5*w needs row3 of full.
    float fin[4][4];
    for (int j = 0; j < 4; ++j) {
        fin[2][j] = 0.5f * full[2][j] - 0.5f * full[3][j];
    }
    for (int i = 0; i < 4; ++i) {
        if (i == 2) {
            continue;
        }
        for (int j = 0; j < 4; ++j) {
            fin[i][j] = full[i][j];
        }
    }
    (void)fix;
    for (unsigned fIdx = 0; fIdx < 6; ++fIdx) {
        for (unsigned v = 0; v < 4; ++v) {
            float o[4];
            apply(o, fin, faces[fIdx].c[v][0], faces[fIdx].c[v][1], faces[fIdx].c[v][2]);
            Vert& dst = out[fIdx * 4 + v];
            dst.x = o[0], dst.y = o[1], dst.z = o[2], dst.w = o[3];
            dst.r = faces[fIdx].col[0], dst.g = faces[fIdx].col[1], dst.b = faces[fIdx].col[2],
            dst.a = faces[fIdx].col[3];
        }
    }
}

// ---- command list ---------------------------------------------------------

bool buildList(std::uint32_t* words, std::size_t room, float ang, Vert* cube, std::size_t* outCount,
               std::uint16_t* indices, const dev::Target& scr) {
    Words w(words, words + room);
    // Invalidate + target.
    w.one(reg::PictureInvalidate, 1);
    w.one(reg::DepthFormat, 3); // Depth24+Stencil8
    w.one(reg::PictureBlock32, 0);
    const std::uint32_t access[4]{15, 15, 3, 3};
    w.run(reg::ColorRead, access, 4);
    const std::uint32_t size = 0x01000000u | std::uint32_t(scr.height - 1) << 12 | scr.width;
    const std::uint32_t place[3]{scr.depth >> 3, scr.color >> 3, size};
    w.run(reg::DepthPlace, place, 3);
    w.one(reg::RenderSize, size);
    w.one(reg::ColorFormat, scr.format); // RGBA8 word (2)
    // Viewport: rotated target, width/height fields swapped.
    const float vw = float(scr.height), vh = float(scr.width);
    const std::uint32_t vp[4]{float24(vw / 2), float31(2.f / vw) << 1, float24(vh / 2), float31(2.f / vh) << 1};
    w.run(reg::ViewportWidth, vp, 4);
    w.one(reg::ViewportPlace, 0);
    w.one(reg::ScissorMode, 0);
    // Depth map + test: nearer wins (depth decreases 1->0; Greater = nearer).
    const std::uint32_t dmap[2]{float24(-1), 0};
    w.one(reg::DepthMapEnable, 1);
    w.run(reg::DepthMapScale, dmap, 2);
    // Alpha/depth/color masks: opaque, write color+alpha+depth.
    // depthWord(GreaterEqual, color|alpha|depth writes) = 1 | 7<<4 | 0x1F00.
    const std::uint32_t tests[4]{0x10 /*alpha always*/, 0, 0,
                                 0x1u | (7u << 4) | 0x700u | 0x800u | 0x1000u};
    w.run(reg::AlphaTest, tests, 4);
    w.one(reg::FaceCulling, 0);
    w.one(reg::BlendColor, 0);
    w.one(reg::BlendFunction, 0x01100000u); // kNoBlend approx (One,Zero)
    w.one(reg::LogicOperation, 0);
    w.one(reg::ColorOperation, 0x00E40100u, 7); // kBlending
    w.one(reg::FragmentShadow, 0x3C00);
    w.one(reg::EarlyDepthTest1, 0, 1);
    w.one(reg::EarlyDepthTest2, 0);
    w.one(reg::EarlyDepthFunction, 0, 1);
    w.one(reg::EarlyDepthData, 0, 7);
    w.one(reg::ClipPlane, 0);
    w.one(reg::LightingEnable0, 0);
    w.one(reg::LightingEnable1, 1);
    w.one(reg::FogColor, 0);
    w.one(reg::UnitConfig, 0); // all texture units off; combiner reads raster only
    // Combiner: stage0 = keep(raster), stages 1-5 idle pass-through.
    // keep(raster): source src0=Raster(0) for rgb+alpha, combiner func 0.
    const std::uint32_t stage0[5]{0x000F0000u, 0, 0, 0xFFFFFFFFu, 0};
    w.run(reg::kStage[0], stage0, 5);
    const std::uint32_t idle[5]{0x000F000Fu, 0, 0, 0xFFFFFFFFu, 0};
    for (unsigned i = 1; i < 6; ++i) {
        w.run(reg::kStage[i], idle, 5);
    }
    w.one(reg::CombinerBuffer, 0, 7);
    // Vertex shader (clipspace DVLB).
    if (!vsh::uploadClipspace(w)) {
        return false;
    }
    // Projection uniform: shader's projection[4] lives at DVLE uniform
    // startReg 32 -> UniformIndex 16 (DVLE_GetUniformRegister: startReg
    // - 0x10). Upload the painter-style turned identity (rotate rows):
    // turned[0]=proj[1], turned[1]=-proj[0] for the rotated screen.
    // Our CPU-baked MVP already includes perspective; the shader-side
    // matrix here is the screen-rotation tilt only:
    //   x' = y, y' = -x  (rows swapped as in sendProjection).
    {
        const float tilt[4][4] = {{0, 1, 0, 0}, {-1, 0, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
        w.rows(16, 4, tilt);
    }
    // Vertex input config + base (VRAM base 0x18000000 >> 3).
    static constexpr std::uint32_t none[36]{};
    w.one(reg::VertexBase, 0x18000000u >> 3);
    w.run(reg::VertexBuffer0, none, 36);
    w.one(reg::VertexInput, 0xA0000000u | 4u, 0xB);
    w.one(reg::AttributeCount, 4);
    const std::uint32_t perm[2]{0x43210u, 0};
    w.run(reg::VertexPermutation, perm, 2);
    // Vertex format: slot0 float4 position, slot4 byte4 color.
    // formats word: slot0 = Float(3)|(4-1)<<2 = 0xF; slot4 = Byte(1)|(3<<2)=0xD <<16.
    // fixedMask bit2=4: texcoord slot2 takes the fixed (0,1,0,1) below.
    const std::uint32_t fmtFixed[2]{0x000D000Fu, (0x4u << 16) | (4u << 28)};
    w.run(reg::VertexFormatLow, fmtFixed, 2);
    // VertexBuffer0 run: [place, order, stride<<16 | parts<<28].
    // order nibbles per stream part (pica_vertex): part p reads
    // attribute index = nibble p of `list`. Parts: 0->slot0, 1->slot4.
    const std::uint32_t order = 0x40u; // nibble0=0, nibble1=4
    const std::uint32_t buf[3]{dev::physical(cube) - 0x18000000u, order, (20u << 16) | (2u << 28)};
    w.run(reg::VertexBuffer0, buf, 3);
    // Fixed attribute slot2 = (0, 1, 0, 1) via FixedIndex/Data (painter constants()).
    {
        const std::uint32_t x = float24(0), a = float24(1);
        const std::uint32_t v[3]{a << 8 | x >> 16, x << 16 | x >> 8, x << 24 | x};
        w.one(reg::FixedIndex, 2);
        w.run(reg::FixedData, v, 3);
    }
    // Primitive (indexed triangles: GPU_GEOMETRY_PRIM=0x300, mask 2 preserves outmap count).
    w.one(reg::PrimitiveConfig, 0x300u, 2);
    w.one(reg::PrimitiveRestart, 1);
    {
        const std::uint32_t idx[1] = {0x80000000u | (dev::physical(indices) - 0x18000000u)};
        w.run(reg::IndexBuffer, idx, 1);
    }
    w.one(reg::VertexCount, 36);
    w.one(reg::FirstVertex, 0);
    w.one(reg::GeometryConfig, 0x100u, 2);
    w.one(reg::GeometryConfig2, 0x100u, 2);
    w.one(reg::StartDraw, 0, 1);
    w.one(reg::DrawElements, 1);
    w.one(reg::StartDraw, 1, 1);
    w.one(reg::GeometryConfig, 0, 2);
    w.one(reg::GeometryConfig2, 0, 2);
    w.one(reg::VertexFunction, 1);
    w.one(reg::PrimitiveConfig, 0, 8);
    w.one(reg::PrimitiveConfig, 0, 8);
    w.one(reg::PictureFlush, 1);
    w.one(reg::PictureInvalidate, 1);
    w.finish();
    (void)ang;
    *outCount = w.size();
    return w.size() <= room;
}

} // namespace

int main() {
    linuxDevice::Config cfg;
    cfg.devicePath = "/dev/pica";
    cfg.width = linuxDevice::kWidth;
    cfg.height = linuxDevice::kHeight;
    cfg.stallPath = "/sdcard/CYANO3DS/pica-stall.bin";
    linuxDevice::configure(cfg);

    // Skip (not fail) when the device node is absent (host build check).
    if (::access(cfg.devicePath, R_OK | W_OK) != 0) {
        std::printf("SKIP: %s not accessible (host check only)\n", cfg.devicePath);
        return 2;
    }
    if (!dev::start(reportLine, false)) {
        std::printf("FAIL: device::start() failed\n");
        return 1;
    }
    const dev::Target& scr = dev::screen();
    std::printf("target color=0x%08x depth=0x%08x w=%u h=%u fmt=%u vramFree=%zu\n", scr.color,
                scr.depth, scr.width, scr.height, scr.format, linuxDevice::vramFreeBytes());

    // Clear + cube buffers in VRAM (vertex data must be in VRAM).
    Vert* cube = static_cast<Vert*>(linuxDevice::vramAlloc(sizeof(Vert) * 24, 128, false));
    std::uint16_t* indices = static_cast<std::uint16_t*>(
        linuxDevice::vramAlloc(sizeof kIndices, 128, false));
    std::uint32_t* list = static_cast<std::uint32_t*>(dev::linear(8192 * sizeof(std::uint32_t), 16));
    if (!cube || !indices || !list) {
        std::printf("FAIL: allocations cube=%p idx=%p list=%p\n", (void*)cube, (void*)indices,
                    (void*)list);
        dev::stop();
        return 1;
    }

    float ang = 0.6f;
    makeCube(cube, ang);
    std::memcpy(indices, kIndices, sizeof kIndices);
    dev::flush(cube, sizeof(Vert) * 24);
    dev::flush(indices, sizeof kIndices);

    struct timespec b0, b1;
    clock_gettime(CLOCK_MONOTONIC, &b0);
    std::size_t listCount = 0;
    const bool built = buildList(list, 8192, ang, cube, &listCount, indices, scr);
    clock_gettime(CLOCK_MONOTONIC, &b1);
    const double buildMs = (b1.tv_sec - b0.tv_sec) * 1000.0 + (b1.tv_nsec - b0.tv_nsec) / 1e6;
    if (!built) {
        std::printf("FAIL: buildList overflow/parse\n");
        dev::stop();
        return 1;
    }
    dev::flush(list, 8192 * sizeof(std::uint32_t));

    struct timespec g0, g1;
    clock_gettime(CLOCK_MONOTONIC, &g0);
    // Submission through the device ring: one list, After::Nothing.
    dev::Part part{list, 0, dev::After::Nothing, nullptr, 0, 0, nullptr};
    // count filled by buildList size: recompute via Words? buildList kept
    // an internal Words; simplest: rescan for FINALIZE pair count.
    // (buildList returns size through list length; use a sentinel scan.)
    if (!listCount || (listCount & 3)) {
        std::printf("FAIL: bad list count %zu\n", listCount);
        dev::stop();
        return 1;
    }
    part.count = listCount;
    dev::submit(0, nullptr, 0, &part, 1, 0, 0, float(buildMs), false);
    dev::waitList(0, dev::Waiter::Game);
    clock_gettime(CLOCK_MONOTONIC, &g1);
    const double gpuMs = (g1.tv_sec - g0.tv_sec) * 1000.0 + (g1.tv_nsec - g0.tv_nsec) / 1e6;
    if (dev::stalled()) {
        std::printf("FAIL: GPU stalled (buildMs=%.2f gpuMs=%.2f)\n", buildMs, gpuMs);
        dev::stop();
        return 1;
    }
    // Readback + verify.
    static std::uint8_t rows[320 * 240 * 3];
    const bool cap = dev::capture(rows, false);
    unsigned nonzero = 0;
    std::uint8_t center[3]{};
    if (cap) {
        for (unsigned i = 0; i < 320u * 240u; ++i) {
            if (rows[i * 3] || rows[i * 3 + 1] || rows[i * 3 + 2]) {
                ++nonzero;
            }
        }
        std::memcpy(center, rows + (120u * 320u + 160u) * 3, 3);
    }
    const dev::Times times = dev::times(false);
    std::printf("buildMs=%.2f gpuMs=%.2f vramFree=%zu capture=%d nonzero=%u center=%u,%u,%u shown=%u\n",
                buildMs, gpuMs, linuxDevice::vramFreeBytes(), cap ? 1 : 0, nonzero, center[0],
                center[1], center[2], times.shown);
    // Optional PPM dump.
    if (const char* ppm = std::getenv("CITROGX_SMOKE_PPM")) {
        if (cap) {
            if (FILE* f = std::fopen(ppm, "wb")) {
                std::fprintf(f, "P6\n320 240\n255\n");
                for (int y = 239; y >= 0; --y) {
                    std::fwrite(rows + y * 320 * 3, 1, 320 * 3, f);
                }
                std::fclose(f);
                std::printf("wrote %s\n", ppm);
            }
        }
    }
    const bool pass = cap && nonzero > 1000;
    std::printf("%s\n", pass ? "PASS" : "FAIL");
    dev::stop();
    return pass ? 0 : 1;
}
