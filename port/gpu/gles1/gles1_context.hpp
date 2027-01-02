#ifndef GLES1_CONTEXT_HPP
#define GLES1_CONTEXT_HPP
/* GLES1.1 current state: matrix stacks, client arrays, VBOs, textures,
 * texenv, lighting/fog, framebuffers. Draw recording lives in gles1_emit. */
#include <cstdint>
#include <cstddef>
#include "backend.hpp"
#include "gles1_types.hpp"
#include "gles1_tev.hpp"
#include "gles1_tex.hpp"

namespace gles1 {

struct Mat4 { float m[16]; }; // column-major (GL order)

struct ClientArray {
    bool enabled = false;
    GLint size = 4;
    GLenum type = GL_FLOAT;
    GLsizei stride = 0;
    const void* ptr = nullptr;   // client pointer (ignored while bound VBO)
    GLuint buffer = 0;           // bound at pointer-set time (ES1.1 VBO semantics)
    GLsizeiptr offset = 0;
};

struct Buffer {
    GLuint id = 0;
    std::uint8_t* cpu = nullptr; // staging copy (host backend mirrors to VRAM on draw)
    std::size_t bytes = 0;
    u32 gpuAddr = 0;
    std::size_t gpuBytes = 0; // allocated bytes (>= bytes; 128 floor for size-0 buffers)
    GLenum usage = GL_STATIC_DRAW;
    ~Buffer() { delete[] cpu; }
};

struct Renderbuffer {
    GLuint id = 0; unsigned w = 0, h = 0; GLenum internal = 0;
    Target target{}; bool allocated = false;
};
struct Framebuffer {
    GLuint id = 0;
    // attachment -> texture id (+level) or renderbuffer id; 0 = none
    GLuint colorTex = 0; GLint colorLevel = 0;
    GLuint depthTex = 0; GLuint stencilTex = 0;
    GLuint colorRb = 0, depthRb = 0, stencilRb = 0;
    Target target{}; bool hasTarget = false;
    Target ownedDepth{}; bool ownedAllocated = false; // depth alloc made by rebuildFbo itself; the ONLY target memory rebuild may free (attachments belong to textures/renderbuffers)
};

struct Light {
    bool enabled = false;
    float ambient[4] = {0, 0, 0, 1}, diffuse[4] = {0, 0, 0, 0}, specular[4] = {0, 0, 0, 0};
    float position[4] = {0, 0, 1, 0}; // eye space (current modelview applied at set time per ES spec)
    float spotDir[3] = {0, 0, -1};
    float spotExp = 0, spotCut = 180;
    float atten[3] = {1, 0, 0};
};

struct Context {
    GpuBackend* backend = nullptr;
    GLenum error = 0;
    // matrices
    enum MatrixMode : unsigned { MV, PROJ, TEXM };
    unsigned matrixMode = MV;
    Mat4 stacks[3][4][24]; // mode x unit(tex) x depth -- tex uses 2 units x 8 below via index clamp
    unsigned stackDepth[3] = {0, 0, 0};
    // viewport/scissor/clear
    int vpX = 0, vpY = 0, vpW = 400, vpH = 240;
    int scX = 0, scY = 0, scW = 400, scH = 240;
    float clearColor[4] = {0, 0, 0, 0};
    float clearDepth = 1; GLint clearStencil = 0;
    float depthRange[2] = {0, 1};
    // enables
    bool enDepthTest = false, enStencil = false, enBlend = false, enScissor = false, enCull = false;
    bool enAlphaTest = false, enLighting = false, enFog = false, enTexture2D = false;
    bool enLogicOp = false, enDither = true, enMultitexture = false;
    bool colorMask[4] = {true, true, true, true}, depthMask = true;
    GLenum depthFunc = GL_LESS, cullFace = GL_BACK, frontFace = GL_CCW;
    GLenum blendSrc = GL_ONE, blendDst = GL_ZERO, blendEq = GL_FUNC_ADD;
    float blendColor[4] = {0, 0, 0, 0};
    GLenum logicOp = GL_COPY;
    GLenum alphaFunc = GL_ALWAYS; float alphaRef = 0;
    // stencil (minimal: forwarded to depth mask word; full ops in emit state word)
    GLenum stencilFunc = GL_ALWAYS; GLint stencilRef = 0, stencilMask = ~0;
    GLenum stencilFail = GL_KEEP, stencilPassZFail = GL_KEEP, stencilPassZPass = GL_KEEP;
    GLint stencilWriteMask = ~0;
    float polygonOffsetFactor = 0, polygonOffsetUnits = 0; bool enPolyOffset = false;
    float lineWidth = 1, pointSize = 1;
    // current colour / texcoord / normal
    float curColor[4] = {1, 1, 1, 1};
    float curTex[2][4] = {{0, 0, 0, 1}, {0, 0, 0, 1}};
    float curNormal[3] = {0, 0, 1};
    unsigned activeUnit = 0;
    bool texEnabled[2] = {false, false};
    TexEnvState texEnv[2];
    // client state
    ClientArray arrays[4]; // vertex, normal, color, tex0 (+tex1 via second slot array below)
    ClientArray texArray1{};
    bool texArray1Enabled = false;
    // lighting
    Light lights[8];
    float lightModelAmbient[4] = {0.2f, 0.2f, 0.2f, 1};
    float matAmbient[4] = {0.2f, 0.2f, 0.2f, 1}, matDiffuse[4] = {0.8f, 0.8f, 0.8f, 1};
    float matSpecular[4] = {0, 0, 0, 1}, matEmission[4] = {0, 0, 0, 0};
    float matShininess = 0;
    bool colorMaterial = false; GLenum colorMaterialFace = GL_FRONT_AND_BACK, colorMaterialMode = GL_AMBIENT_AND_DIFFUSE;
    GLenum shadeModel = GL_SMOOTH;
    // fog
    GLenum fogMode = GL_EXP; float fogDensity = 1, fogStart = 0, fogEnd = 1;
    float fogColor[4] = {0, 0, 0, 0};
    // objects (small linear tables; ids are indices+1, 0 = default/none)
    Texture* textures[1024] = {};
    Buffer* buffers[256] = {};
    Framebuffer framebuffers[64] = {};
    Renderbuffer renderbuffers[64] = {};
    GLuint boundTexture[2] = {0, 0};
    GLuint boundArrayBuffer = 0, boundElementBuffer = 0;
    GLuint boundFramebuffer = 0, boundRenderbuffer = 0;
    GLenum fbBindingTarget = GL_FRAMEBUFFER_OES;
    // dirty tracking for uniform/state upload
    std::uint64_t stateRev = 1;
    bool viewportDirty = true, scissorDirty = true, texDirty = true;
    // default target cache
    Target screenTarget{}; bool screenInit = false;

    Texture* getTexture(GLuint id, bool create);
    Buffer* getBuffer(GLuint id, bool create);
    GLuint genId(Texture***) { return 0; }
    void setError(GLenum e) { if (!error) error = e; }
    Mat4& curMat() {
        unsigned slot = matrixMode == TEXM ? 1u + (activeUnit ? 2u : 0u) : matrixMode;
        if (slot > 3) slot = 0;
        // stacks[mode][unitSlot>2 clamped into row 3 for tex1]
        unsigned u = matrixMode == TEXM ? (activeUnit ? 3u : 1u) : 0u;
        unsigned d = stackDepth[matrixMode == TEXM ? 2 : matrixMode];
        return stacks[matrixMode == TEXM ? 2 : matrixMode][u][d];
    }
    const Mat4& curMatConst() const {
        unsigned u = matrixMode == TEXM ? (activeUnit ? 3u : 1u) : 0u;
        unsigned d = stackDepth[matrixMode == TEXM ? 2 : matrixMode];
        return stacks[matrixMode == TEXM ? 2 : matrixMode][u][d];
    }
    Mat4& texMat(unsigned unit) { return stacks[2][unit ? 3 : 1][stackDepth[2]]; }
    const Mat4& texMat(unsigned unit) const { return stacks[2][unit ? 3 : 1][stackDepth[2]]; }
};

Context* currentContext();
void setCurrentContext(Context* c);
Context* createContext(GpuBackend* be);
void destroyContext(Context* c);

} // namespace gles1
#endif
