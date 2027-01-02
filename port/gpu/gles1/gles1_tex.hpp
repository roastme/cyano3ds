#ifndef GLES1_TEX_HPP
#define GLES1_TEX_HPP
/* GLES texture objects -> PICA200 Morton-tiled linear VRAM.
 * Formats: RGBA8888/RGB888/565/5551/4444/LUMINANCE/ALPHA/LUMINANCE_ALPHA/
 * BGRA_EXT/ETC1(PICA native)/PVRTC(via ../codecs/pvrtc.c CPU decode).
 * PICA format numbers (TEXUNIT_TYPE, pica_parts unpack):
 *  0 RGBA8 1 RGB8 2 RGBA5551 3 RGB565 4 RGBA4 5 LA8 6 HILO8 7 L8 8 A8
 *  9 LA4 10 L4 11 A4 12 ETC1 13 ETC1A4.  NPOT padded to POT (>=8), edge-clamped
 *  fill, UV scale = logical/stored folded into tex matrix by the emitter. */
#include <cstdint>
#include <cstddef>
#include "backend.hpp"
#include "gles1_types.hpp"

namespace gles1 {

struct Texture {
    GLuint id = 0;
    bool complete = false, dirty = true; // dirty => (re)upload pending
    GLenum target = GL_TEXTURE_2D;
    unsigned width = 0, height = 0;       // logical
    unsigned storedW = 8, storedH = 8;    // POT padded, min 8
    unsigned picaFormat = 0, bitsPerPixel = 32;
    unsigned levels = 1;                  // mip levels stored (incl base)
    u32 gpuAddr = 0;                      // physical byte address
    std::size_t gpuBytes = 0;
    // CPU staging, linear RGBA8888 rows bottom-up (GL order), per level.
    struct Level { unsigned w = 0, h = 0; std::uint8_t* rgba = nullptr; bool isEtc = false;
                   std::uint8_t* etc = nullptr; std::size_t etcBytes = 0; };
    Level level[12];
    GLint minFilter = GL_NEAREST, magFilter = GL_NEAREST;
    GLint wrapS = GL_CLAMP_TO_EDGE, wrapT = GL_CLAMP_TO_EDGE;
    GLint baseLevel = 0, maxLevel = 1000;
    bool generateMipmap = false;
    unsigned lodBiasEighths = 0;
    float border[4] = {0, 0, 0, 1};
    ~Texture();
    void releaseLevels();
};

// Convert one GL image (format/type) into RGBA8 linear level (bottom-up kept).
bool convertToRGBA(GLenum format, GLenum type, unsigned w, unsigned h,
                   const void* pixels, std::uint8_t* outRgbaBottomUp);

// Swizzle linear RGBA8 (bottom-up, row 0 = GL y=0) into PICA Morton 8x8 tiles
// at storedW x storedH (edge-clamped), in PICA texel packing for picaFormat.
// PICA memory row 0 is the TOP row; image row r maps to stored row (storedH-1-r)... 
// We store level rows so that texel(x,yTop) with yTop=storedH-1-yGL is sampled
// at v = (yGL+0.5)/storedH * (logical/stored scale folded by emitter). To keep
// GL semantics (first supplied row = v=0 = bottom) we flip rows here and the
// emitter scales v by logicalH/storedH.
void swizzleLevel(const std::uint8_t* rgbaBottomUp, unsigned w, unsigned h,
                  unsigned storedW, unsigned storedH, unsigned picaFormat,
                  std::uint8_t* dst);
unsigned picaBits(unsigned picaFormat);
unsigned potNeeded(unsigned n); // >=8, next POT
unsigned levelSizeBytes(unsigned w, unsigned h, unsigned picaFormat);
void generateMipmaps(Texture& t); // box filter on CPU levels[0], fills 1..
bool uploadTexture(GpuBackend& be, Texture& t); // swizzles all levels into VRAM, sets dirty=false

} // namespace gles1
#endif
