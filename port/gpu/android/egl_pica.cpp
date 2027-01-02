// SPDX-License-Identifier: MIT
// egl_pica.cpp - Android EGL 1.4 vendor library for the PICA200.
//
// Phase 5 rework: the NovaGL/citro3d shim (old egl_pica.c) is replaced
// by the gles1 frontend (port/gpu/gles1) driving citrogx::device over
// /dev/pica via linux_gles_backend. The public surface is unchanged:
// Android's libEGL dlopens libGLES_pica.so and calls egl*/gl* entry
// points; the version script (libGLES_pica.map) exports only those.
//
// Display model: the task brief's "allocated target" wording maps to
// citrogx::device::screen() - a device-owned 256(stride)x320 RGBA8
// VRAM target for the 320x240 landscape bottom screen. eglSwapBuffers
// untiled it with PPF into linear RGB565 (LinuxGlesBackend::
// presentToWindow), then word-transposes into the ANativeWindow.
//
// Process policy (kept from the proven old shim):
//   - SurfaceFlinger / system_server / zygote / app_process and other
//     system daemons stay inert: this library owns /dev/pica and the
//     compositor needs libagl's EGLImage path. caller_is_inert() is
//     checked in eglInitialize/eglChooseConfig/eglGetConfigs.
//   - /sdcard/CYANO3DS/gpu-disable forces the same inert behaviour
//     for apps (clean libagl fallback without reflashing).
//   - /sdcard/CYANO3DS/gpu-debug enables telemetry (buildMs/gpuMs/
//     vramFree) and stall dumps to /sdcard/CYANO3DS/pica-stall.bin.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <pthread.h>

#include "linux_gles_backend.hpp"
#include "gles1_context.hpp" // gles1::gles1Init/gles1Shutdown/Context
#include "gles1_emit.hpp"    // gles1::Emitter (flushFinish on swap)

// GLES1 entry points used for present synchronisation (implemented in
// gles1_api.cpp, extern "C" there).
extern "C" void glFinish(void);

// ------------------------------------------------------------------
// Android NDK native-window API (libandroid.so; weak refs so the
// host-check link does not need libandroid present).
// ------------------------------------------------------------------

typedef struct ANativeWindow ANativeWindow;
typedef struct ANativeWindow_Buffer {
    int32_t width, height, stride, format;
    void *bits;
    uint32_t reserved[6];
} ANativeWindow_Buffer;

extern "C" {
__attribute__((weak)) int32_t ANativeWindow_getWidth(ANativeWindow *window);
__attribute__((weak)) int32_t ANativeWindow_getHeight(ANativeWindow *window);
__attribute__((weak)) int32_t ANativeWindow_getFormat(ANativeWindow *window);
__attribute__((weak)) int32_t ANativeWindow_setBuffersGeometry(ANativeWindow *window, int32_t width,
                                                              int32_t height, int32_t format);
__attribute__((weak)) int32_t ANativeWindow_lock(ANativeWindow *window, ANativeWindow_Buffer *outBuffer,
                                                 void *inOutDirtyBounds);
__attribute__((weak)) int32_t ANativeWindow_unlockAndPost(ANativeWindow *window);
}

#define WINDOW_FORMAT_RGBA_8888 1
#define WINDOW_FORMAT_RGBX_8888 2
#define WINDOW_FORMAT_RGB_565   4

// ------------------------------------------------------------------
// EGL types / constants (EGL 1.4 subset the old shim exposed).
// ------------------------------------------------------------------

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef void *EGLImageKHR;
typedef void *EGLClientBuffer;
typedef int32_t EGLint;
typedef uint32_t EGLBoolean;
typedef uint32_t EGLenum;
typedef void (*__eglMustCastToProperFunctionPointerType)(void);
typedef void *NativeDisplayType;
typedef void *NativeWindowType;
typedef void *NativePixmapType;

#define EGLAPI __attribute__((visibility("default")))

#define EGL_FALSE 0
#define EGL_TRUE  1

#define EGL_SUCCESS 0x3000
#define EGL_NOT_INITIALIZED 0x3001
#define EGL_BAD_ACCESS 0x3002
#define EGL_BAD_ALLOC 0x3003
#define EGL_BAD_ATTRIBUTE 0x3004
#define EGL_BAD_CONFIG 0x3005
#define EGL_BAD_CONTEXT 0x3006
#define EGL_BAD_CURRENT_SURFACE 0x3007
#define EGL_BAD_DISPLAY 0x3008
#define EGL_BAD_MATCH 0x3009
#define EGL_BAD_NATIVE_PIXMAP 0x300A
#define EGL_BAD_NATIVE_WINDOW 0x300B
#define EGL_BAD_PARAMETER 0x300C
#define EGL_BAD_SURFACE 0x300D

#define EGL_DEFAULT_DISPLAY ((void *)0)
#define EGL_NO_DISPLAY ((EGLDisplay)0)
#define EGL_NO_CONTEXT ((EGLContext)0)
#define EGL_NO_SURFACE ((EGLSurface)0)

#define EGL_ALPHA_SIZE 0x3021
#define EGL_BLUE_SIZE 0x3022
#define EGL_BUFFER_SIZE 0x3020
#define EGL_CONFIG_CAVEAT 0x3027
#define EGL_CONFIG_ID 0x3028
#define EGL_DEPTH_SIZE 0x3025
#define EGL_GREEN_SIZE 0x3023
#define EGL_LEVEL 0x3029
#define EGL_MAX_PBUFFER_HEIGHT 0x302A
#define EGL_MAX_PBUFFER_PIXELS 0x302B
#define EGL_MAX_PBUFFER_WIDTH 0x302C
#define EGL_NATIVE_RENDERABLE 0x302D
#define EGL_NATIVE_VISUAL_ID 0x302E
#define EGL_NATIVE_VISUAL_TYPE 0x302F
#define EGL_RED_SIZE 0x3024
#define EGL_SAMPLES 0x3031
#define EGL_SAMPLE_BUFFERS 0x3032
#define EGL_STENCIL_SIZE 0x3026
#define EGL_SURFACE_TYPE 0x3033
#define EGL_TRANSPARENT_TYPE 0x3034
#define EGL_TRANSPARENT_BLUE_VALUE 0x3035
#define EGL_TRANSPARENT_GREEN_VALUE 0x3036
#define EGL_TRANSPARENT_RED_VALUE 0x3037
#define EGL_NONE 0x3038
#define EGL_BIND_TO_TEXTURE_RGB 0x3039
#define EGL_BIND_TO_TEXTURE_RGBA 0x303A
#define EGL_MIN_SWAP_INTERVAL 0x303B
#define EGL_MAX_SWAP_INTERVAL 0x303C
#define EGL_LUMINANCE_SIZE 0x303D
#define EGL_ALPHA_MASK_SIZE 0x303E
#define EGL_COLOR_BUFFER_TYPE 0x303F
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_MATCH_NATIVE_PIXMAP 0x3041
#define EGL_CONFORMANT 0x3042

#define EGL_WINDOW_BIT 0x0004
#define EGL_PIXMAP_BIT 0x0002
#define EGL_PBUFFER_BIT 0x0001
#define EGL_MULTISAMPLE_RESOLVE_BOX_BIT 0x0200
#define EGL_SWAP_BEHAVIOR_PRESERVED_BIT 0x0400

#define EGL_OPENGL_ES_BIT 0x0001
#define EGL_OPENGL_ES2_BIT 0x0004

#define EGL_SLOW_CONFIG 0x3050
#define EGL_NON_CONFORMANT_CONFIG 0x3051
#define EGL_DONT_CARE (-1)

#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_EXTENSIONS 0x3055
#define EGL_HEIGHT 0x3056
#define EGL_WIDTH 0x3057
#define EGL_LARGEST_PBUFFER 0x3058
#define EGL_DRAW 0x3059
#define EGL_READ 0x305A
#define EGL_CORE_NATIVE_ENGINE 0x305B

#define EGL_SWAP_BEHAVIOR 0x3093
#define EGL_BUFFER_PRESERVED 0x3094
#define EGL_BUFFER_DESTROYED 0x3095

#define EGL_OPENGL_ES_API 0x30A0
#define EGL_OPENGL_API 0x30A2

#define EGL_CLIENT_APIS 0x308D

#define EGL_DISPLAY_ID_ANDROID 0x3140

// ------------------------------------------------------------------
// Configs (identical ids/semantics to the old shim).
// ------------------------------------------------------------------

struct pica_cfg {
    EGLint id;
    EGLint red, green, blue, alpha;
    EGLint depth, stencil;
    EGLint native_id; /* WINDOW_FORMAT_* */
    EGLint caveat;
};

static struct pica_cfg pica_configs[] = {
    /* 0: 16bpp RGB565 window/pbuffer, 16-bit depth - GLSurfaceView default */
    {1, 5, 6, 5, 0, 16, 0, WINDOW_FORMAT_RGB_565, 0 /* EGL_NONE */},
    /* 1: 32bpp RGBA8888, 24-bit depth + stencil */
    {2, 8, 8, 8, 8, 24, 8, WINDOW_FORMAT_RGBA_8888, 0},
};
#define NCONFIGS ((EGLint)(sizeof(pica_configs) / sizeof(pica_configs[0])))

static EGLint cfg_surface_bits(EGLint id) {
    (void)id;
    return EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
}

// CM7 Bionic's dynamic linker does not implement ELF TLS (__tls_get_addr),
// so store the per-thread EGL error in a pthread_key_t slot instead of
// thread_local. Value 0 means EGL_SUCCESS (0x3000).
static pthread_key_t g_err_key;
static pthread_once_t g_err_once = PTHREAD_ONCE_INIT;

static void init_err_key(void) {
    pthread_key_create(&g_err_key, nullptr);
}

static EGLint get_tls_error(void) {
    pthread_once(&g_err_once, init_err_key);
    uintptr_t v = (uintptr_t)pthread_getspecific(g_err_key);
    return v ? (EGLint)v : EGL_SUCCESS;
}

static EGLint set_error(EGLint e) {
    pthread_once(&g_err_once, init_err_key);
    pthread_setspecific(g_err_key, (void *)(uintptr_t)e);
    return e;
}

// ------------------------------------------------------------------
// Process policy + card flags.
// ------------------------------------------------------------------

// Processes in which this driver must stay inert (see header note).
static const char *const inert_procs[] = {
    "surfaceflinger", "system_server", "zygote", "app_process",
    "/system/bin/",   "logwrapper",    "installd", "debuggerd", "dumpstate",
    "netd",           "vold",          "servicemanager", nullptr};

static int caller_is_inert(void) {
    char buf[256];
    int fd = open("/proc/self/cmdline", O_RDONLY);
    ssize_t n;
    int i;

    if (fd < 0) {
        return 1;
    }
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return 1;
    }
    buf[n] = 0;
    for (i = 0; inert_procs[i]; i++) {
        if (strstr(buf, inert_procs[i])) {
            return 1;
        }
    }
    return 0;
}

// Card-flag presence (regular file; content ignored). Checked once
// per process and cached - flags are read at boot, like the old
// CYANO3DS/* toggles.
static int flag_cached(const char *path, int *cache) {
    if (*cache < 0) {
        *cache = (access(path, F_OK) == 0) ? 1 : 0;
    }
    return *cache;
}

static int gpu_disabled(void) {
    static int cache = -1;
    return flag_cached("/sdcard/CYANO3DS/gpu-disable", &cache);
}

static int gpu_debug(void) {
    static int cache = -1;
    return flag_cached("/sdcard/CYANO3DS/gpu-debug", &cache);
}

// Inert = process policy OR card flag. libEGL calls eglChooseConfig
// on every implementation regardless of eglInitialize success, so the
// config surface must also be empty when inert (the old shim learned
// this the hard way: handing out configs killed SurfaceFlinger).
static int driver_inert(void) { return caller_is_inert() || gpu_disabled(); }

// ------------------------------------------------------------------
// Device / GL bring-up.
// ------------------------------------------------------------------

static pica_android::LinuxGlesBackend *g_backend;
static int gl_ready;
static int g_initialized;
static int cur_swap_interval;
static int cur_width = 320, cur_height = 240;

static void log_msg(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fputs(buf, stderr);
    fflush(stderr);
}

// Ensure the PICA device and the GLES1 frontend are up. Returns false
// (and leaves gl_ready clear) when /dev/pica is unavailable so the
// caller can fail the EGL call cleanly.
static int gl_ensure(void) {
    if (gl_ready) {
        return 1;
    }
    if (!g_backend) {
        g_backend = new pica_android::LinuxGlesBackend();
    }
    if (!g_backend->started()) {
        if (!g_backend->start([](const char *line) { fputs(line, stderr); fflush(stderr); })) {
            return 0;
        }
    }
    if (!gles1::gles1Init(g_backend)) {
        log_msg("pica-shim: gles1Init failed\n");
        return 0;
    }
    gl_ready = 1;
    return 1;
}

static void gl_teardown(void) {
    if (gl_ready) {
        gles1::gles1Shutdown();
        gl_ready = 0;
    }
    if (g_backend) {
        g_backend->stop();
    }
}

// atexit hook: release the exclusive /dev/pica claim on process exit
// even when the app never calls eglTerminate.
static void gl_atexit(void) { gl_teardown(); }

// ------------------------------------------------------------------
// Surfaces.
// ------------------------------------------------------------------

struct pica_surface {
    int kind; /* 0 = window, 1 = pbuffer */
    ANativeWindow *win;
    int width, height;
    int format;
    EGLint cfg_id;
    void *staging; /* linear RGB565 present buffer (window surfaces) */
};

#define MAX_SURFACES 16
static struct pica_surface *surfaces[MAX_SURFACES];

static struct pica_surface *cur_draw;
static struct pica_surface *cur_read;
static int ctx_exists;

static struct pica_surface *surface_alloc(void) {
    int i;
    for (i = 0; i < MAX_SURFACES; i++) {
        if (!surfaces[i]) {
            surfaces[i] = static_cast<struct pica_surface *>(
                calloc(1, sizeof(struct pica_surface)));
            return surfaces[i];
        }
    }
    return nullptr;
}

static void surface_free_staging(struct pica_surface *s) {
    if (s && s->staging && g_backend) {
        // Linear blocks are freed through the backend's arena pair;
        // freeGpuMemory resolves the host pointer via its VRAM map
        // and otherwise falls through (arena blocks keep the pointer
        // in surface->staging; release via device pair in backend).
        g_backend->freeGpuMemory(g_backend->physical(s->staging),
                                 std::size_t(s->width) * std::size_t(s->height) * 2u);
        s->staging = nullptr;
    }
}

// ------------------------------------------------------------------
// Present: PPF untile + word-packed transpose.
//
// The PICA renders the bottom screen rotated (256-stride x 320) into
// RGBA8 VRAM. presentToWindow() untiled RGBA8 -> linear RGB565
// (320*w rows, landscape). The window is landscape too, but the old
// NovaGL tilt stored the image transposed+flipped; with the
// gles1/CitroGX rotation (Target.rotated) the linear buffer is
// already landscape rows, so the copy is a straight row memcpy done
// 8 pixels (16 bytes) at a time through 32-bit words - no scalar
// byte loops, no uncached reads. RGBA8888 windows get a word-packed
// 565->8888 expand (still 32-bit stores, two pixels per store pair
// via shifts; the heavy lifting stays in hardware PPF).
// ------------------------------------------------------------------

static void present_window(struct pica_surface *s) {
    ANativeWindow_Buffer b;
    const uint16_t *src;
    int y;

    if (!s || !s->win || !s->staging) {
        return;
    }
    if (!ANativeWindow_lock || !ANativeWindow_unlockAndPost) {
        return;
    }
    if (ANativeWindow_lock(s->win, &b, nullptr) != 0) {
        return;
    }
    src = static_cast<const uint16_t *>(s->staging);
    const int w = b.width < s->width ? b.width : s->width;
    const int h = b.height < s->height ? b.height : s->height;

    if (b.format == WINDOW_FORMAT_RGB_565) {
        // 16 bytes (8 px) per iteration, word copies.
        const int wordsPerRow = w / 8;
        for (y = 0; y < h; y++) {
            const uint32_t *s32 = reinterpret_cast<const uint32_t *>(src + std::size_t(y) * s->width);
            uint32_t *d32 = reinterpret_cast<uint32_t *>(static_cast<uint16_t *>(b.bits) +
                                                        std::size_t(y) * b.stride);
            int xw = 0;
            for (; xw < wordsPerRow; xw++) {
                d32[xw * 4 + 0] = s32[xw * 4 + 0];
                d32[xw * 4 + 1] = s32[xw * 4 + 1];
                d32[xw * 4 + 2] = s32[xw * 4 + 2];
                d32[xw * 4 + 3] = s32[xw * 4 + 3];
            }
            // Tail (<8 px): single word stores.
            uint32_t *dt = d32 + wordsPerRow * 4;
            const uint32_t *st = s32 + wordsPerRow * 4;
            for (int tx = wordsPerRow * 8; tx < w; tx++) {
                reinterpret_cast<uint16_t *>(dt)[tx - wordsPerRow * 8] =
                    reinterpret_cast<const uint16_t *>(st)[tx - wordsPerRow * 8];
            }
        }
    } else if (b.format == WINDOW_FORMAT_RGBA_8888 || b.format == WINDOW_FORMAT_RGBX_8888) {
        for (y = 0; y < h; y++) {
            const uint16_t *srow = src + std::size_t(y) * s->width;
            uint32_t *drow = static_cast<uint32_t *>(b.bits) + std::size_t(y) * b.stride;
            int x = 0;
            for (; x + 1 < w; x += 2) {
                const uint32_t v0 = srow[x], v1 = srow[x + 1];
                auto expand = [](uint32_t v) -> uint32_t {
                    const uint32_t r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, bl = v & 0x1F;
                    return ((r << 3) | (r >> 2)) | (((g << 2) | (g >> 4)) << 8) |
                           (((bl << 3) | (bl >> 2)) << 16) | 0xFF000000u;
                };
                drow[x] = expand(v0);
                drow[x + 1] = expand(v1);
            }
            if (x < w) {
                const uint32_t v = srow[x];
                const uint32_t r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, bl = v & 0x1F;
                drow[x] = ((r << 3) | (r >> 2)) | (((g << 2) | (g >> 4)) << 8) |
                          (((bl << 3) | (bl >> 2)) << 16) | 0xFF000000u;
            }
        }
    }
    ANativeWindow_unlockAndPost(s->win);
}

// ------------------------------------------------------------------
// EGL API.
// ------------------------------------------------------------------

extern "C" {

EGLAPI EGLDisplay eglGetDisplay(NativeDisplayType display) {
    (void)display;
    return (EGLDisplay)0x1;
}

EGLAPI EGLBoolean eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor) {
    (void)dpy;
    if (driver_inert()) {
        /* Silent on purpose: this runs in logd-less early boot processes. */
        set_error(EGL_NOT_INITIALIZED);
        return EGL_FALSE;
    }
    if (major) {
        *major = 1;
    }
    if (minor) {
        *minor = 4;
    }
    if (!g_initialized) {
        if (!gl_ensure()) {
            set_error(EGL_NOT_INITIALIZED);
            return EGL_FALSE;
        }
        atexit(gl_atexit);
        g_initialized = 1;
        if (gpu_debug()) {
            log_msg("pica-shim: gpu-debug enabled (telemetry + stall dumps)\n");
        }
    }
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglTerminate(EGLDisplay dpy) {
    (void)dpy;
    if (g_initialized) {
        gl_teardown();
        g_initialized = 0;
    }
    return EGL_TRUE;
}

EGLAPI const char *eglQueryString(EGLDisplay dpy, EGLint name) {
    (void)dpy;
    switch (name) {
    case EGL_VENDOR:
        return "Cyano3DS PICA200 (CitroGX)";
    case EGL_VERSION:
        return "1.4 Cyano3DS-pica";
    case EGL_EXTENSIONS:
        return "";
    case EGL_CLIENT_APIS:
        return "OpenGL_ES";
    default:
        set_error(EGL_BAD_PARAMETER);
        return nullptr;
    }
}

EGLAPI EGLint eglGetError(void) {
    EGLint e = get_tls_error();
    set_error(EGL_SUCCESS);
    return e;
}

static EGLBoolean cfg_matches(const struct pica_cfg *c, const EGLint *attribs) {
    int i;

    if (!attribs) {
        return EGL_TRUE;
    }
    for (i = 0; attribs[i] != EGL_NONE; i += 2) {
        EGLint a = attribs[i], v = attribs[i + 1];
        EGLint have;

        switch (a) {
        case EGL_SURFACE_TYPE:
            if ((cfg_surface_bits(c->id) & v) != (v & (EGL_WINDOW_BIT | EGL_PBUFFER_BIT))) {
                return EGL_FALSE;
            }
            break;
        case EGL_RENDERABLE_TYPE:
            if (!(v & EGL_OPENGL_ES_BIT)) {
                return EGL_FALSE;
            }
            break;
        case EGL_RED_SIZE:
            have = c->red;
            goto ge;
        case EGL_GREEN_SIZE:
            have = c->green;
            goto ge;
        case EGL_BLUE_SIZE:
            have = c->blue;
            goto ge;
        case EGL_ALPHA_SIZE:
            have = c->alpha;
            goto ge;
        case EGL_DEPTH_SIZE:
            have = c->depth;
            goto ge;
        case EGL_STENCIL_SIZE:
            have = c->stencil;
            goto ge;
        case EGL_BUFFER_SIZE:
            have = c->red + c->green + c->blue + c->alpha;
            goto ge;
        ge:
            if (v != EGL_DONT_CARE && have < v) {
                return EGL_FALSE;
            }
            break;
        case EGL_CONFIG_CAVEAT:
            if (v != EGL_DONT_CARE && v != c->caveat) {
                return EGL_FALSE;
            }
            break;
        case EGL_NATIVE_VISUAL_ID:
            if (v != c->native_id) {
                return EGL_FALSE;
            }
            break;
        case EGL_CONFIG_ID:
            if (v != c->id) {
                return EGL_FALSE;
            }
            break;
        case EGL_LEVEL:
            if (v != 0) {
                return EGL_FALSE;
            }
            break;
        case EGL_TRANSPARENT_TYPE:
            if (v != EGL_NONE) {
                return EGL_FALSE;
            }
            break;
        case EGL_NATIVE_RENDERABLE:
        case EGL_SAMPLES:
        case EGL_SAMPLE_BUFFERS:
        case EGL_MIN_SWAP_INTERVAL:
        case EGL_MAX_SWAP_INTERVAL:
        case EGL_COLOR_BUFFER_TYPE:
        case EGL_CONFORMANT:
            break;
        default:
            return EGL_FALSE;
        }
    }
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint *attribs, EGLConfig *configs,
                                  EGLint config_size, EGLint *num_config) {
    EGLint n = 0, i;

    (void)dpy;
    if (!num_config) {
        set_error(EGL_BAD_PARAMETER);
        return EGL_FALSE;
    }
    if (driver_inert()) {
        *num_config = 0;
        return EGL_TRUE;
    }
    for (i = 0; i < NCONFIGS; i++) {
        if (!cfg_matches(&pica_configs[i], attribs)) {
            continue;
        }
        if (configs && n < config_size) {
            configs[n] = (EGLConfig)(intptr_t)(i + 1);
        }
        n++;
    }
    *num_config = n;
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglGetConfigs(EGLDisplay dpy, EGLConfig *configs, EGLint config_size,
                                EGLint *num_config) {
    EGLint i;
    (void)dpy;
    if (!num_config) {
        return EGL_FALSE;
    }
    if (driver_inert()) {
        *num_config = 0;
        return EGL_TRUE;
    }
    for (i = 0; i < NCONFIGS; i++) {
        if (configs && i < config_size) {
            configs[i] = (EGLConfig)(intptr_t)(i + 1);
        }
    }
    *num_config = NCONFIGS;
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config, EGLint attribute,
                                     EGLint *value) {
    int idx = (int)(intptr_t)config - 1;
    struct pica_cfg *c;

    (void)dpy;
    if (idx < 0 || idx >= NCONFIGS || !value) {
        set_error(EGL_BAD_CONFIG);
        return EGL_FALSE;
    }
    c = &pica_configs[idx];
    switch (attribute) {
    case EGL_BUFFER_SIZE:
        *value = c->red + c->green + c->blue + c->alpha;
        break;
    case EGL_RED_SIZE:
        *value = c->red;
        break;
    case EGL_GREEN_SIZE:
        *value = c->green;
        break;
    case EGL_BLUE_SIZE:
        *value = c->blue;
        break;
    case EGL_ALPHA_SIZE:
        *value = c->alpha;
        break;
    case EGL_DEPTH_SIZE:
        *value = c->depth;
        break;
    case EGL_STENCIL_SIZE:
        *value = c->stencil;
        break;
    case EGL_CONFIG_ID:
        *value = c->id;
        break;
    case EGL_CONFIG_CAVEAT:
        *value = c->caveat;
        break;
    case EGL_NATIVE_VISUAL_ID:
        *value = c->native_id;
        break;
    case EGL_NATIVE_RENDERABLE:
        *value = EGL_TRUE;
        break;
    case EGL_SURFACE_TYPE:
        *value = cfg_surface_bits(c->id);
        break;
    case EGL_RENDERABLE_TYPE:
        *value = EGL_OPENGL_ES_BIT;
        break;
    case EGL_LEVEL:
        *value = 0;
        break;
    case EGL_MAX_PBUFFER_WIDTH:
    case EGL_MAX_PBUFFER_HEIGHT:
        *value = 1024;
        break;
    case EGL_MAX_PBUFFER_PIXELS:
        *value = 1024 * 1024;
        break;
    case EGL_SAMPLES:
        *value = 0;
        break;
    case EGL_SAMPLE_BUFFERS:
        *value = 0;
        break;
    case EGL_MIN_SWAP_INTERVAL:
        *value = 0;
        break;
    case EGL_MAX_SWAP_INTERVAL:
        *value = 1;
        break;
    case EGL_TRANSPARENT_TYPE:
        *value = EGL_NONE;
        break;
    case EGL_COLOR_BUFFER_TYPE:
        *value = 0x303F /* EGL_RGB_BUFFER */;
        break;
    case EGL_CONFORMANT:
        *value = EGL_OPENGL_ES_BIT;
        break;
    default:
        set_error(EGL_BAD_ATTRIBUTE);
        return EGL_FALSE;
    }
    return EGL_TRUE;
}

EGLAPI EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config,
                                         NativeWindowType win, const EGLint *attribs) {
    struct pica_surface *s;
    int idx = (int)(intptr_t)config - 1;
    EGLint format = WINDOW_FORMAT_RGB_565;

    (void)dpy;
    (void)attribs;
    if (idx < 0 || idx >= NCONFIGS) {
        set_error(EGL_BAD_CONFIG);
        return EGL_NO_SURFACE;
    }
    if (!win) {
        set_error(EGL_BAD_NATIVE_WINDOW);
        return EGL_NO_SURFACE;
    }
    if (!gl_ensure()) {
        set_error(EGL_NOT_INITIALIZED);
        return EGL_NO_SURFACE;
    }

    s = surface_alloc();
    if (!s) {
        set_error(EGL_BAD_ALLOC);
        return EGL_NO_SURFACE;
    }

    format = pica_configs[idx].native_id;
    s->kind = 0;
    s->win = (ANativeWindow *)win;
    s->width = ANativeWindow_getWidth ? ANativeWindow_getWidth(s->win) : 320;
    s->height = ANativeWindow_getHeight ? ANativeWindow_getHeight(s->win) : 240;
    if (s->width <= 0) {
        s->width = 320;
    }
    if (s->height <= 0) {
        s->height = 240;
    }
    if (ANativeWindow_setBuffersGeometry) {
        ANativeWindow_setBuffersGeometry((ANativeWindow *)win, s->width, s->height, format);
    }
    s->format = ANativeWindow_getFormat ? ANativeWindow_getFormat(s->win) : format;
    s->cfg_id = pica_configs[idx].id;

    // Linear RGB565 staging for the PPF untile (arena allocation
    // through the backend so its phys is PPF-addressable).
    {
        void *host = nullptr;
        const std::size_t bytes = std::size_t(s->width) * std::size_t(s->height) * 2u;
        const uint32_t phys = g_backend->allocGpuMemory(bytes, 128, &host);
        if (phys && host) {
            s->staging = host;
        }
    }
    return (EGLSurface)s;
}

EGLAPI EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config,
                                          const EGLint *attribs) {
    struct pica_surface *s;
    int idx = (int)(intptr_t)config - 1;

    (void)dpy;
    if (idx < 0 || idx >= NCONFIGS) {
        set_error(EGL_BAD_CONFIG);
        return EGL_NO_SURFACE;
    }
    if (!gl_ensure()) {
        set_error(EGL_NOT_INITIALIZED);
        return EGL_NO_SURFACE;
    }
    s = surface_alloc();
    if (!s) {
        set_error(EGL_BAD_ALLOC);
        return EGL_NO_SURFACE;
    }
    s->kind = 1;
    s->width = 320;
    s->height = 240;
    for (; attribs && attribs[0] != EGL_NONE; attribs += 2) {
        if (attribs[0] == EGL_WIDTH) {
            s->width = attribs[1];
        } else if (attribs[0] == EGL_HEIGHT) {
            s->height = attribs[1];
        }
    }
    s->cfg_id = pica_configs[idx].id;
    return (EGLSurface)s;
}

EGLAPI EGLSurface eglCreatePixmapSurface(EGLDisplay dpy, EGLConfig config,
                                         NativePixmapType pixmap, const EGLint *attribs) {
    (void)dpy;
    (void)config;
    (void)pixmap;
    (void)attribs;
    set_error(EGL_BAD_MATCH);
    return EGL_NO_SURFACE;
}

EGLAPI EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surface) {
    int i;
    (void)dpy;
    for (i = 0; i < MAX_SURFACES; i++) {
        if (surfaces[i] == (struct pica_surface *)surface) {
            surface_free_staging(surfaces[i]);
            if (cur_draw == surfaces[i]) {
                cur_draw = nullptr;
            }
            if (cur_read == surfaces[i]) {
                cur_read = nullptr;
            }
            free(surfaces[i]);
            surfaces[i] = nullptr;
            return EGL_TRUE;
        }
    }
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglQuerySurface(EGLDisplay dpy, EGLSurface surface, EGLint attribute,
                                  EGLint *value) {
    struct pica_surface *s = (struct pica_surface *)surface;
    (void)dpy;
    if (!s || !value) {
        return EGL_FALSE;
    }
    switch (attribute) {
    case EGL_WIDTH:
        *value = s->width;
        return EGL_TRUE;
    case EGL_HEIGHT:
        *value = s->height;
        return EGL_TRUE;
    case EGL_SWAP_BEHAVIOR:
        *value = EGL_BUFFER_DESTROYED;
        return EGL_TRUE;
    case EGL_LARGEST_PBUFFER:
        *value = 0;
        return EGL_TRUE;
    default:
        return EGL_FALSE;
    }
}

EGLAPI EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share,
                                   const EGLint *attribs) {
    (void)dpy;
    (void)config;
    (void)share;
    (void)attribs;
    if (!gl_ensure()) {
        set_error(EGL_NOT_INITIALIZED);
        return EGL_NO_CONTEXT;
    }
    ctx_exists = 1;
    return (EGLContext)0x1;
}

EGLAPI EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx) {
    (void)dpy;
    (void)ctx;
    ctx_exists = 0;
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read,
                                 EGLContext ctx) {
    (void)dpy;
    if (ctx == EGL_NO_CONTEXT || draw == EGL_NO_SURFACE) {
        cur_draw = cur_read = nullptr;
        set_error(EGL_SUCCESS);
        return EGL_TRUE;
    }
    cur_draw = (struct pica_surface *)draw;
    cur_read = (struct pica_surface *)read;
    if (!gl_ensure()) {
        set_error(EGL_NOT_INITIALIZED);
        return EGL_FALSE;
    }
    if (cur_draw->kind == 0) {
        cur_width = cur_draw->width;
        cur_height = cur_draw->height;
        // Viewport follows the window (gles1 Context default is the
        // bottom-screen size; apps set their own viewport too).
    }
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    struct pica_surface *s = (struct pica_surface *)surface;
    (void)dpy;
    if (!s) {
        set_error(EGL_BAD_SURFACE);
        return EGL_FALSE;
    }
    if (!gl_ensure()) {
        set_error(EGL_NOT_INITIALIZED);
        return EGL_FALSE;
    }
    // Finish the submitted lists, then hardware-untile into the
    // linear staging buffer and word-copy into the window.
    glFinish();
    if (s->kind == 0 && s->staging && g_backend) {
        (void)g_backend->presentToWindow(s->staging, unsigned(s->width), unsigned(s->height));
        present_window(s);
        if (gpu_debug()) {
            const pica_android::Telemetry t = g_backend->telemetry();
            log_msg("pica-shim: present build=%.2fms gpu=%.2fms vramFree=%zu pending=%u stalled=%d\n",
                    double(t.buildMs), double(t.gpuMs), t.vramFree, t.pending,
                    t.stalled ? 1 : 0);
            if (t.stalled) {
                (void)pica_android::dumpStallLists("/sdcard/CYANO3DS/pica-stall.bin");
            }
        }
    }
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surface, EGLint attribute,
                                   EGLint value) {
    (void)dpy;
    (void)surface;
    (void)attribute;
    (void)value;
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglBindTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer) {
    (void)dpy;
    (void)surface;
    (void)buffer;
    set_error(EGL_BAD_MATCH);
    return EGL_FALSE;
}

EGLAPI EGLBoolean eglReleaseTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer) {
    (void)dpy;
    (void)surface;
    (void)buffer;
    set_error(EGL_BAD_MATCH);
    return EGL_FALSE;
}

EGLAPI EGLBoolean eglSwapInterval(EGLDisplay dpy, EGLint interval) {
    (void)dpy;
    cur_swap_interval = interval;
    (void)cur_swap_interval; // backend is vsync-free (synthetic refresh)
    return EGL_TRUE;
}

EGLAPI EGLBoolean eglBindAPI(EGLenum api) {
    if (api == EGL_OPENGL_ES_API) {
        return EGL_TRUE;
    }
    set_error(EGL_BAD_PARAMETER);
    return EGL_FALSE;
}

EGLAPI EGLenum eglQueryAPI(void) { return EGL_OPENGL_ES_API; }
EGLAPI EGLBoolean eglWaitClient(void) { return EGL_TRUE; }
EGLAPI EGLBoolean eglWaitGL(void) {
    if (gl_ready) {
        glFinish();
    }
    return EGL_TRUE;
}
EGLAPI EGLBoolean eglWaitNative(EGLint engine) {
    (void)engine;
    return EGL_TRUE;
}
EGLAPI EGLBoolean eglCopyBuffers(EGLDisplay dpy, EGLSurface surface, NativePixmapType target) {
    (void)dpy;
    (void)surface;
    (void)target;
    return EGL_FALSE;
}
EGLAPI EGLBoolean eglReleaseThread(void) { return EGL_TRUE; }

EGLAPI EGLSurface eglCreatePbufferFromClientBuffer(EGLDisplay dpy, EGLenum buftype,
                                                   EGLClientBuffer buffer, EGLConfig config,
                                                   const EGLint *attribs) {
    (void)dpy;
    (void)buftype;
    (void)buffer;
    (void)config;
    (void)attribs;
    set_error(EGL_BAD_MATCH);
    return EGL_NO_SURFACE;
}

EGLAPI EGLBoolean eglLockSurfaceKHR(EGLDisplay dpy, EGLSurface surface, const EGLint *attribs) {
    (void)dpy;
    (void)surface;
    (void)attribs;
    return EGL_TRUE;
}
EGLAPI EGLBoolean eglUnlockSurfaceKHR(EGLDisplay dpy, EGLSurface surface) {
    (void)dpy;
    (void)surface;
    return EGL_TRUE;
}
EGLAPI EGLImageKHR eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                                     EGLClientBuffer buffer, const EGLint *attribs) {
    (void)dpy;
    (void)ctx;
    (void)target;
    (void)buffer;
    (void)attribs;
    return nullptr;
}
EGLAPI EGLBoolean eglDestroyImageKHR(EGLDisplay dpy, EGLImageKHR image) {
    (void)dpy;
    (void)image;
    return EGL_FALSE;
}
EGLAPI EGLBoolean eglSetSwapRectangleANDROID(EGLDisplay dpy, EGLSurface surface, EGLint l,
                                             EGLint t, EGLint w, EGLint h) {
    (void)dpy;
    (void)surface;
    (void)l;
    (void)t;
    (void)w;
    (void)h;
    return EGL_TRUE;
}
EGLAPI EGLClientBuffer eglGetRenderBufferANDROID(EGLDisplay dpy, EGLSurface surface) {
    (void)dpy;
    (void)surface;
    return nullptr;
}

EGLAPI EGLContext eglGetCurrentContext(void) { return ctx_exists ? (EGLContext)0x1 : EGL_NO_CONTEXT; }
EGLAPI EGLSurface eglGetCurrentSurface(EGLint readdraw) {
    return readdraw == EGL_READ ? (EGLSurface)cur_read : (EGLSurface)cur_draw;
}
EGLAPI EGLDisplay eglGetCurrentDisplay(void) { return (EGLDisplay)0x1; }

EGLAPI EGLBoolean eglQueryContext(EGLDisplay dpy, EGLContext ctx, EGLint attribute,
                                  EGLint *value) {
    (void)dpy;
    (void)ctx;
    (void)value;
    (void)attribute;
    return EGL_FALSE;
}

/* glXxx live in gles1_api.cpp, statically linked into the same object;
 * resolve them through our own handle because libEGL loads us with
 * RTLD_LOCAL. */
EGLAPI void (*eglGetProcAddress(const char *name))(void);

static void *self_handle(void) {
    static void *h;
    Dl_info info;
    if (!h) {
        if (dladdr((void *)eglGetProcAddress, &info) && info.dli_fname) {
            h = dlopen(info.dli_fname, RTLD_NOW | RTLD_LOCAL);
        }
        if (!h) {
            h = (void *)-1;
        }
    }
    return h;
}

EGLAPI void (*eglGetProcAddress(const char *name))(void) {
    void *h;
    if (!name) {
        return nullptr;
    }
    h = self_handle();
    if (h && h != (void *)-1) {
        void *f = dlsym(h, name);
        if (f) {
            return (void (*)(void))f;
        }
    }
    return (void (*)(void))dlsym(RTLD_DEFAULT, name);
}

} // extern "C" (EGL entry points)

