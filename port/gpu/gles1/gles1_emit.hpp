#ifndef GLES1_EMIT_HPP
#define GLES1_EMIT_HPP
/* Command-list emitter: GLES state + client/VBO arrays -> PICA200 Words.
 * Uses citrogx::Words (src/words.hpp) and citrogx::reg. Synchronous mode:
 * each draw builds a list, submits via backend, waits. Ring mode: lists are
 * handed to the backend ring (2-thread: app thread records, submit waits
 * only when the ring wraps / on finish). */
#include <cstdint>
#include <cstddef>
#include "backend.hpp"
#include "gles1_context.hpp"
#include "gles1_types.hpp"

namespace citrogx { class Words; }

namespace gles1 {

// Expanded vertex used for lines/points/quads (CPU expansion path).
struct EmitVertex {
    float pos[3], col[4], tc0[2], tc1[2], nrm[3];
};

struct Emitter {
    GpuBackend* be = nullptr;
    Context* ctx = nullptr;
    u32* list = nullptr;              // current command buffer (backend-owned ring or local)
    std::size_t listWords = 0, listCap = 0;
    bool ownList = false;
    // cached state words (dirty-bit upload, à la citrogx Painter::set/uniforms)
    std::uint32_t cacheBlend = 0xFFFFFFFFu, cacheAlpha = 0, cacheDepth = 0xFFFFFFFFu;
    std::uint32_t cacheCull = 0xFFFFFFFFu, cacheLogic = 0xFFFFFFFFu, cacheColorOp = 0;
    std::uint32_t cacheStencilTest = 0, cacheStencilOp = 0;
    std::uint32_t cacheUnitCfg = 0xFFFFFFFFu;
    float uniCache[96][4] = {};
    std::uint8_t uniMask[12] = {};    // 96 bits
    u32 cachedEntry = 0xFFFFFFFFu;
    u32 cachedTargetColor = 0xFFFFFFFFu, cachedTargetDepth = 0xFFFFFFFFu;
    u32 cachedTexAddr[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
    u32 cachedTexFmt[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
    u32 cacheAccess = 0xFFFFFFFFu, cacheBools = 0xFFFFFFFFu;
    u32 unitKept[12] = {}; u32 stageKept[30] = {};
    bool texCacheDirty = true;
    std::uint64_t lastSeq = 0;
    unsigned progFastWords = 0, progLitWords = 0;
    u32 progFastEntry = 0, progLitEntry = 0;
    u32* progFast = nullptr; u32* progLit = nullptr; // DVLB->words upload blobs
    bool progLoaded = false;
    u32 scratchAddr = 0; std::size_t scratchBytes = 0;
    u32 scratchIdxAddr = 0; std::size_t scratchIdxBytes = 0;
    unsigned overflowDraws = 0;

    bool init(GpuBackend* b, Context* c);
    void shutdown();
    // Begin a fresh list (sync: local buffer; ring: backend ring slot via submitList copy).
    bool beginList();
    void finishList(); // PictureFlush+Invalidate+Finalize, submit, record seq (ring: no wait)
    void flushFinish();
    void finishListImpl(); // glFinish/glFlush semantics
    // Full per-frame state prologue (target, depth format, masks, program, vertex base).
    void emitFramePrologue();
    void emitState();      // blend/depth/cull/alpha/stencil/viewport/scissor (dirty-checked)
    void emitTextures();   // unit regs + UnitConfig (+cache clear on change)
    void emitUniforms();   // MVP/MV/tex matrices/lighting/fog rows (dirty-checked spans)
    void uploadRows(unsigned first, const float rows[][4], unsigned count);
    // Draws
    void drawArrays(GLenum mode, GLint first, GLsizei count);
    void drawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid* indices);
    void drawTex(GLfloat x, GLfloat y, GLfloat z, GLfloat w, GLfloat h);
    void clear(GLbitfield mask);
    bool readPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid* out);
    // helpers
    bool ensureProgram(bool lit);
    u32 targetFormatWord() const;
    Target currentTarget() const;
    void bindTargetFromFBO();
    void flushTarget(); // PictureFlush (pixel cache -> memory) before FBO texture sampling/readback
    void invalidateTexCache();
private:
    bool uploadVertexBuffer(const EmitVertex* verts, unsigned n, u32* outAddr, unsigned* outStride);
    bool fetchVertex(unsigned index, EmitVertex& v, GLenum arrayKind);
    unsigned elemBytes(GLenum type);
    bool readFrom(const std::uint8_t* p, GLenum type, float* out, unsigned want, bool normalize = false);
    void setupVertexFormat(citrogx::Words& w);
    void uploadAndDrawClear(const EmitVertex* v, unsigned n);
    u32 cacheScissorNone = 0xFFFFFFFFu;
    void emitDrawArraysWords(GLenum primWord, u32 vaddr, u32 stride, u32 first, u32 count);
    void emitDrawElementsWords(u32 primWord, u32 vaddr, u32 iaddr, u32 stride, u32 count, bool index32);
    void emitExpanded(GLenum mode, const EmitVertex* verts, unsigned n);
};

Emitter* gles1Init(GpuBackend* be);
void gles1Shutdown();
Emitter* currentEmitter();
void setCurrentEmitter(Emitter* e);

} // namespace gles1
#endif
