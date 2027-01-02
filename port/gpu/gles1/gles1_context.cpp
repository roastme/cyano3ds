#include "gles1_context.hpp"
#include <cstring>
#include <cstdlib>
#include <new>

namespace gles1 {
namespace { Context* gCur = nullptr; }
Context* currentContext() { return gCur; }
void setCurrentContext(Context* c) { gCur = c; }

static void identity(Mat4& m) { std::memset(&m, 0, sizeof m); m.m[0] = m.m[5] = m.m[10] = m.m[15] = 1; }

Context* createContext(GpuBackend* be) {
    Context* c = new (std::nothrow) Context();
    if (!c) return nullptr;
    c->backend = be;
    for (unsigned mode = 0; mode < 3; ++mode)
        for (unsigned u = 0; u < 4; ++u) identity(c->stacks[mode][u][0]);
    c->stackDepth[0] = 0; c->stackDepth[1] = 0; c->stackDepth[2] = 0;
    for (unsigned u = 0; u < 2; ++u) c->texEnv[u].mode = GL_MODULATE;
    return c;
}
void destroyContext(Context* c) {
    if (!c) return;
    if (c->backend) {
        for (auto* t : c->textures) if (t) { if (t->gpuAddr) c->backend->freeGpuMemory(t->gpuAddr, t->gpuBytes); delete t; }
        for (auto* b : c->buffers) if (b) { if (b->gpuAddr) c->backend->freeGpuMemory(b->gpuAddr, b->bytes); delete b; }
    } else {
        for (auto* t : c->textures) delete t;
        for (auto* b : c->buffers) delete b;
    }
    if (gCur == c) gCur = nullptr;
    delete c;
}
Texture* Context::getTexture(GLuint id, bool create) {
    if (id == 0 || id >= 1024) return nullptr;
    if (!textures[id] && create) { textures[id] = new (std::nothrow) Texture(); if (textures[id]) textures[id]->id = id; }
    return textures[id];
}
Buffer* Context::getBuffer(GLuint id, bool create) {
    if (id == 0 || id >= 256) return nullptr;
    if (!buffers[id] && create) { buffers[id] = new (std::nothrow) Buffer(); if (buffers[id]) buffers[id]->id = id; }
    return buffers[id];
}
} // namespace gles1
