#include "gles1_tex.hpp"
#include <algorithm>
#include <cstring>
#include <cstdlib>
extern "C" int nova_pvrtc_decompress(const void*, int, unsigned int, unsigned int, unsigned char*);

namespace gles1 {

Texture::~Texture() { releaseLevels(); }
void Texture::releaseLevels() {
    for (auto& l : level) { std::free(l.rgba); std::free(l.etc); l.rgba = nullptr; l.etc = nullptr; }
}
unsigned picaBits(unsigned f) {
    static const unsigned b[14] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
    return f < 14 ? b[f] : 32;
}
unsigned potNeeded(unsigned n) { unsigned s = 8; while (s < n) s <<= 1; return s; }
unsigned levelSizeBytes(unsigned w, unsigned h, unsigned f) {
    if (f == 12) return (w / 4) * (h / 4) * 8u;       // ETC1 blocks (already tiled by caller path)
    if (f == 13) return (w / 4) * (h / 4) * 16u;
    return w * h * picaBits(f) / 8;
}

namespace {
inline std::uint8_t clamp255(int v) { return std::uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); }
inline unsigned morton(unsigned x, unsigned y) {
    auto sp = [](unsigned v) { return (v & 1) | (v & 2) << 1 | (v & 4) << 2; };
    return sp(x) | sp(y) << 1;
}
unsigned texelIndex(unsigned x, unsigned y, unsigned w) {
    return ((y >> 3) * (w >> 3) + (x >> 3)) * 64 + morton(x & 7, y & 7);
}
template <typename F> void readTexel(GLenum fmt, GLenum type, const std::uint8_t* p, unsigned i, F&& f) {
    (void)fmt; (void)type; (void)p; (void)i; (void)f;
}
void fetch(GLenum fmt, GLenum type, const std::uint8_t* base, unsigned idx,
           std::uint8_t& r, std::uint8_t& g, std::uint8_t& b, std::uint8_t& a) {
    r = g = b = 0; a = 255;
    if (type == GL_FLOAT) {
        const float* p = reinterpret_cast<const float*>(base);
        auto C = [](float v) { return clamp255(int(v * 255.f + 0.5f)); };
        switch (fmt) {
        case GL_RGBA: r = C(p[idx*4]); g = C(p[idx*4+1]); b = C(p[idx*4+2]); a = C(p[idx*4+3]); break;
        case GL_RGB: r = C(p[idx*3]); g = C(p[idx*3+1]); b = C(p[idx*3+2]); break;
        case GL_LUMINANCE: r = g = b = C(p[idx]); break;
        case GL_ALPHA: a = C(p[idx]); break;
        case GL_LUMINANCE_ALPHA: r = g = b = C(p[idx*2]); a = C(p[idx*2+1]); break;
        default: break;
        }
        return;
    }
    if (type == GL_UNSIGNED_SHORT) {
        const std::uint16_t* p = reinterpret_cast<const std::uint16_t*>(base);
        auto w5 = [](unsigned v) { return std::uint8_t((v << 3) | (v >> 2)); };
        auto w6 = [](unsigned v) { return std::uint8_t((v << 2) | (v >> 4)); };
        if (fmt == GL_RGB && true) { /* 565 default for unsigned short RGB in ES1.1 */
            unsigned v = p[idx]; r = w5(v >> 11); g = w6(v >> 5 & 63); b = w5(v & 31); return;
        }
        if (fmt == GL_RGBA) {
            unsigned v = p[idx];
            // 4444 by default unless type records 5551: ES1.1 has separate enums;
            // caller passes GL_UNSIGNED_SHORT_4_4_4_4 / _5_5_5_1 as `type`.
            r = w5(v >> 11); g = w5(v >> 6 & 31); b = w5(v & 31); a = v & 1 ? 255 : 0; return;
        }
        return;
    }
    if (type == GL_UNSIGNED_SHORT_5_6_5) {
        unsigned v = reinterpret_cast<const std::uint16_t*>(base)[idx];
        r = std::uint8_t(((v >> 11) << 3) | ((v >> 11) >> 2));
        g = std::uint8_t((((v >> 5) & 63) << 2) | (((v >> 5) & 63) >> 4));
        b = std::uint8_t(((v & 31) << 3) | ((v & 31) >> 2)); return;
    }
    if (type == GL_UNSIGNED_SHORT_4_4_4_4) {
        unsigned v = reinterpret_cast<const std::uint16_t*>(base)[idx];
        auto w4 = [](unsigned x) { return std::uint8_t((x << 4) | x); };
        r = w4(v >> 12); g = w4(v >> 8 & 15); b = w4(v >> 4 & 15); a = w4(v & 15); return;
    }
    if (type == GL_UNSIGNED_SHORT_5_5_5_1) {
        unsigned v = reinterpret_cast<const std::uint16_t*>(base)[idx];
        auto w5 = [](unsigned x) { return std::uint8_t((x << 3) | (x >> 2)); };
        r = w5(v >> 11); g = w5(v >> 6 & 31); b = w5(v & 31); a = v & 1 ? 255 : 0; return;
    }
    // unsigned byte (and GL_FIXED treated as byte/255 handled by caller type check)
    const std::uint8_t* p = base;
    switch (fmt) {
    case GL_RGBA: r = p[idx*4]; g = p[idx*4+1]; b = p[idx*4+2]; a = p[idx*4+3]; break;
    case GL_RGB: r = p[idx*3]; g = p[idx*3+1]; b = p[idx*3+2]; break;
    case GL_BGRA_EXT: b = p[idx*4]; g = p[idx*4+1]; r = p[idx*4+2]; a = p[idx*4+3]; break;
    case GL_LUMINANCE: r = g = b = p[idx]; break;
    case GL_ALPHA: a = p[idx]; break;
    case GL_LUMINANCE_ALPHA: r = g = b = p[idx*2]; a = p[idx*2+1]; break;
    default: break;
    }
}
void writeTexel(unsigned picaFormat, std::uint8_t* dst, unsigned idx,
                std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    switch (picaFormat) {
    case 0: dst[idx*4+0] = a; dst[idx*4+1] = b; dst[idx*4+2] = g; dst[idx*4+3] = r; break; // ABGR in byte order (pica unpack case0)
    case 1: dst[idx*3+0] = b; dst[idx*3+1] = g; dst[idx*3+2] = r; break;
    case 2: { unsigned v = (r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | (a >> 7);
              dst[idx*2] = std::uint8_t(v); dst[idx*2+1] = std::uint8_t(v >> 8); break; }
    case 3: { unsigned v = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3);
              dst[idx*2] = std::uint8_t(v); dst[idx*2+1] = std::uint8_t(v >> 8); break; }
    case 4: { unsigned v = (r >> 4) << 12 | (g >> 4) << 8 | (b >> 4) << 4 | (a >> 4);
              dst[idx*2] = std::uint8_t(v); dst[idx*2+1] = std::uint8_t(v >> 8); break; }
    case 5: dst[idx*2] = a; dst[idx*2+1] = r; break;   // LA8: pca unpack {p1,p1,p1,p0}
    case 7: dst[idx] = r; break;                        // L8
    case 8: dst[idx] = a; break;                        // A8
    case 9: dst[idx] = std::uint8_t((a >> 4) << 4 | (r >> 4)); break; // LA4: high nibble lum? pica unpack9: lum=hi, a=lo
    case 10: dst[idx/2] |= std::uint8_t(((r >> 4) & 15) << (4 * (idx & 1))); break;
    default: dst[idx*4+0] = a; dst[idx*4+1] = b; dst[idx*4+2] = g; dst[idx*4+3] = r; break;
    }
}
} // namespace

bool convertToRGBA(GLenum format, GLenum type, unsigned w, unsigned h,
                   const void* pixels, std::uint8_t* out) {
    if (!pixels || !out || !w || !h) return false;
    const auto* base = reinterpret_cast<const std::uint8_t*>(pixels);
    for (unsigned i = 0; i < w * h; ++i) {
        std::uint8_t r, g, b, a;
        fetch(format, type, base, i, r, g, b, a);
        out[i*4+0] = r; out[i*4+1] = g; out[i*4+2] = b; out[i*4+3] = a;
    }
    return true;
}

void swizzleLevel(const std::uint8_t* rgbaBU, unsigned w, unsigned h,
                  unsigned storedW, unsigned storedH, unsigned picaFormat,
                  std::uint8_t* dst) {
    const unsigned bits = picaBits(picaFormat);
    const std::size_t bytes = std::size_t(storedW) * storedH * bits / 8;
    if (bits == 4) std::memset(dst, 0, bytes); else std::memset(dst, 0, bytes);
    for (unsigned sy = 0; sy < storedH; ++sy) {
        const unsigned ly = sy < h ? sy : h - 1;          // GL row (bottom-up)
        const unsigned py = storedH - 1 - sy;             // PICA row (top-first)
        for (unsigned sx = 0; sx < storedW; ++sx) {
            const unsigned lx = sx < w ? sx : w - 1;
            const std::uint8_t* s = rgbaBU + (std::size_t(ly) * w + lx) * 4;
            writeTexel(picaFormat, dst, texelIndex(sx, py, storedW), s[0], s[1], s[2], s[3]);
        }
    }
}

void generateMipmaps(Texture& t) {
    if (!t.level[0].rgba) return;
    unsigned w = t.level[0].w, h = t.level[0].h;
    for (unsigned l = 1; l < 12; ++l) {
        unsigned nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        const std::uint8_t* src = t.level[l-1].rgba;
        unsigned sw = t.level[l-1].w, sh = t.level[l-1].h;
        auto* dst = static_cast<std::uint8_t*>(std::malloc(std::size_t(nw) * nh * 4));
        if (!dst) return;
        for (unsigned y = 0; y < nh; ++y) for (unsigned x = 0; x < nw; ++x) {
            unsigned sum[4] = {0, 0, 0, 0};
            for (unsigned dy = 0; dy < 2; ++dy) for (unsigned dx = 0; dx < 2; ++dx) {
                unsigned sx = std::min(x*2+dx, sw-1), sy = std::min(y*2+dy, sh-1);
                const std::uint8_t* s = src + (std::size_t(sy) * sw + sx) * 4;
                for (unsigned c = 0; c < 4; ++c) sum[c] += s[c];
            }
            std::uint8_t* d = dst + (std::size_t(y) * nw + x) * 4;
            for (unsigned c = 0; c < 4; ++c) d[c] = std::uint8_t((sum[c] + 2) >> 2);
        }
        std::free(t.level[l].rgba); t.level[l].rgba = dst; t.level[l].w = nw; t.level[l].h = nh;
        t.level[l].isEtc = false;
        if (nw == 1 && nh == 1) { t.levels = l + 1; return; }
        w = nw; h = nh;
    }
    t.levels = 12;
}

bool uploadTexture(GpuBackend& be, Texture& t) {
    if (!t.level[0].rgba && !t.level[0].isEtc) return false;
    if (t.generateMipmap && t.level[0].rgba) generateMipmaps(t);
    unsigned total = 0;
    for (unsigned l = 0; l < t.levels; ++l) {
        unsigned lw = std::max(1u, t.storedW >> l), lh = std::max(1u, t.storedH >> l);
        total += (unsigned)levelSizeBytes(lw, lh, t.picaFormat);
        total = (total + 127) & ~127u;
    }
    void* host = nullptr;
    u32 addr = be.allocGpuMemory(total, 128, &host);
    if (!addr || !host) return false;
    if (t.gpuAddr) be.freeGpuMemory(t.gpuAddr, t.gpuBytes);
    t.gpuAddr = addr; t.gpuBytes = total;
    std::uint8_t* dst = static_cast<std::uint8_t*>(host);
    unsigned off = 0;
    for (unsigned l = 0; l < t.levels; ++l) {
        unsigned lw = std::max(1u, t.storedW >> l), lh = std::max(1u, t.storedH >> l);
        unsigned bytes = levelSizeBytes(lw, lh, t.picaFormat);
        if (t.level[l].isEtc && t.level[l].etc) {
            // ETC1 stored blocks already in PICA tiled layout per levelSizeBytes caller.
            std::memcpy(dst + off, t.level[l].etc, std::min<std::size_t>(bytes, t.level[l].etcBytes));
        } else if (t.level[l].rgba) {
            swizzleLevel(t.level[l].rgba, t.level[l].w, t.level[l].h, lw, lh, t.picaFormat, dst + off);
        } else std::memset(dst + off, 0, bytes);
        off += bytes; off = (off + 127) & ~127u;
    }
    be.flushCpuWrites(host, total);
    t.dirty = false; t.complete = true;
    return true;
}
} // namespace gles1
