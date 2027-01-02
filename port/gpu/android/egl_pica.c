/*
 * egl_pica.c - Android EGL 1.4 + GLES 1.1 vendor library for the PICA200.
 *
 * The Android EGL loader (libEGL.so) dlopens this file either as
 * libGLES_<tag>.so (EGL + GLES in one) or as libEGL_<tag>.so plus
 * libGLESv1_CM_<tag>.so; we provide all three entry point sets from a single
 * object so the first form works.
 *
 * GLES itself is NovaGL -> citro3d -> /dev/pica.  NovaGL renders the app's
 * landscape 320x240 frame into the 3DS bottom screen's portrait 240x320
 * target (the same tilt it uses on hardware) and citro3d display-transfers it
 * to the shim's framebuffer in linear RGB565.  eglSwapBuffers() then transposes
 * that portrait image into the ANativeWindow buffer the app was given.
 *
 * SurfaceFlinger must keep using the software libagl: this library advertises
 * EGL_CONFIG_CAVEAT = EGL_NONE, so a request for EGL_SLOW_CONFIG (which
 * DisplayHardware makes when debug.sf.hw=0) matches no config here and the
 * loader falls through to the "android" implementation.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
#include <unistd.h>
#include <fcntl.h>

#include <3ds.h>

/* NovaGL entry points this library drives (declared here to avoid NovaGL.h's
 * own GL/EGL typedefs clashing with the vendor-library ones below). */
void nova_init(void);
void nova_fini(void);
void novaSwapBuffers(void);
void novaSetSwapInterval(int interval);
void nova_texture_cache_set_directory(const char *dir);


/* ------------------------------------------------------------------ */
/* Android NDK native-window API (implemented by libandroid.so)        */
/* ------------------------------------------------------------------ */

typedef struct ANativeWindow ANativeWindow;
typedef struct ANativeWindow_Buffer {
	int32_t width, height, stride, format;
	void *bits;
	uint32_t reserved[6];
} ANativeWindow_Buffer;

extern int32_t ANativeWindow_getWidth(ANativeWindow *window);
extern int32_t ANativeWindow_getHeight(ANativeWindow *window);
extern int32_t ANativeWindow_getFormat(ANativeWindow *window);
extern int32_t ANativeWindow_setBuffersGeometry(ANativeWindow *window, int32_t width,
						int32_t height, int32_t format);
extern int32_t ANativeWindow_lock(ANativeWindow *window, ANativeWindow_Buffer *outBuffer,
				  void *inOutDirtyBounds);
extern int32_t ANativeWindow_unlockAndPost(ANativeWindow *window);

#define WINDOW_FORMAT_RGBA_8888 1
#define WINDOW_FORMAT_RGBX_8888 2
#define WINDOW_FORMAT_RGB_565   4

/* ------------------------------------------------------------------ */
/* EGL types / constants                                               */
/* ------------------------------------------------------------------ */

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

/* ------------------------------------------------------------------ */
/* Configs                                                             */
/* ------------------------------------------------------------------ */

struct pica_cfg {
	EGLint id;
	EGLint red, green, blue, alpha;
	EGLint depth, stencil;
	EGLint native_id;	/* WINDOW_FORMAT_* */
	EGLint caveat;
};

static struct pica_cfg pica_configs[] = {
	/* 0: 16bpp RGB565 window/pbuffer, 16-bit depth - GLSurfaceView default */
	{ 1, 5, 6, 5, 0, 16, 0, WINDOW_FORMAT_RGB_565, 0 /* EGL_NONE */ },
	/* 1: 32bpp RGBA8888, 24-bit depth + stencil */
	{ 2, 8, 8, 8, 8, 24, 8, WINDOW_FORMAT_RGBA_8888, 0 },
};
#define NCONFIGS ((EGLint)(sizeof(pica_configs) / sizeof(pica_configs[0])))

static int cfg_surface_bits(EGLint id)
{
	(void)id;
	return EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
}

static EGLint g_egl_error = EGL_SUCCESS;

static EGLint set_error(EGLint e)
{
	g_egl_error = e;
	return e;
}

/* ------------------------------------------------------------------ */
/* GL context (one global one, like the hardware)                       */
/* ------------------------------------------------------------------ */

static int gl_ready;
static int cur_swap_interval = 0;
static int cur_width = 320, cur_height = 240;

static void gl_ensure(void)
{
	if (gl_ready)
		return;
	gfxInitDefault();
	nova_init();
	gl_ready = 1;
}

/* ------------------------------------------------------------------ */
/* Surfaces                                                            */
/* ------------------------------------------------------------------ */

struct pica_surface {
	int kind;		/* 0 = window, 1 = pbuffer */
	ANativeWindow *win;
	int width, height;
	int format;
	EGLint cfg_id;
};

#define MAX_SURFACES 16
static struct pica_surface *surfaces[MAX_SURFACES];

static struct pica_surface *cur_draw;
static struct pica_surface *cur_read;
static int ctx_exists;

/* Transpose the 240x320 portrait RGB565 frame into the window buffer.
 * The PICA tilt maps app (x,y) -> portrait (px = f(y), py = f(x)), so the
 * inverse is a plain transpose: dst[x][y] = src[y][x]. */
static void present_window(struct pica_surface *s)
{
	ANativeWindow_Buffer b;
	const uint16_t *src;
	int x, y;

	if (!s || !s->win)
		return;
	src = (const uint16_t *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
	if (!src)
		return;
	if (ANativeWindow_lock(s->win, &b, NULL) != 0)
		return;
	/* Buffer height (not the hardcoded 240); capped by the native
	 * portrait width (240) so the flip below stays inside the src frame. */
	int buf_h = b.height < 240 ? b.height : 240;

	/*
	 * The PICA renders into a 240x320 portrait buffer (the 3DS stores both
	 * screens rotated); the window is 320x240 landscape.  dst(x,y) must read
	 * source row x and column (buf_h-1)-y: that is the plain 90-degree rotation.
	 * (Row x with column y is only the transpose, i.e. rotate+mirror, and the
	 * x flip that was tried first turned it into a 180-degree rotation - the
	 * title screen read upside down; rot180() of the capture is exact.)
	 * src stride is 240 (dispDstSize width), so a pixel is src[row*240+col].
	 */
	if (b.format == WINDOW_FORMAT_RGB_565) {
		for (y = 0; y < buf_h; y++) {
			uint16_t *dst = (uint16_t *)b.bits + (size_t)y * b.stride;
			for (x = 0; x < b.width && x < 320; x++)
				dst[x] = src[(size_t)x * 240 + (buf_h - 1 - y)];
		}
	} else if (b.format == WINDOW_FORMAT_RGBA_8888 || b.format == WINDOW_FORMAT_RGBX_8888) {
		uint32_t opaque = (b.format == WINDOW_FORMAT_RGBX_8888) ? 0xFF000000u : 0xFF000000u;
		for (y = 0; y < buf_h; y++) {
			uint32_t *dst = (uint32_t *)b.bits + (size_t)y * b.stride;
			for (x = 0; x < b.width && x < 320; x++) {
				uint16_t v = src[(size_t)x * 240 + (buf_h - 1 - y)];
				uint32_t r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, bl = v & 0x1F;
				uint32_t rr = (r << 3) | (r >> 2);
				uint32_t gg = (g << 2) | (g >> 4);
				uint32_t bb = (bl << 3) | (bl >> 2);
				dst[x] = rr | (gg << 8) | (bb << 16) | opaque;
			}
		}
	} else {
		/* Unknown format: fill nothing and let the frame drop. */
	}
	ANativeWindow_unlockAndPost(s->win);
}

/* ------------------------------------------------------------------ */
/* EGL API                                                             */
/* ------------------------------------------------------------------ */

EGLAPI EGLDisplay eglGetDisplay(NativeDisplayType display)
{
	(void)display;
	return (EGLDisplay)0x1;
}

/* SurfaceFlinger must keep composing with the software libagl: its GLES
 * composition path needs EGLImage/texture-from-gralloc, which this driver does
 * not implement.  libEGL merges the configs of every implementation that
 * initialises, and eglChooseConfig hands app processes the impl-0 (our) configs
 * first, so failing to initialise *here* is what keeps SF on libagl while apps
 * still get the PICA.  The check is per process, which is exactly the scope the
 * loader gives each driver. */
/* Processes in which this driver must stay inert: SurfaceFlinger and
 * system_server compose with libagl (they need EGLImage / window-buffer
 * textures), and zygote/app_process never render at all.  Initialising the
 * PICA inside them means initialising a GPU that belongs to a *different*
 * guest (fixed 3DS addresses, /dev/pica) and has been seen to take
 * system_server down.  Only real application processes get the hardware. */
static const char *const inert_procs[] = {
	"surfaceflinger", "system_server", "zygote", "app_process",
	"/system/bin/", "logwrapper", "installd", "debuggerd", "dumpstate",
	"netd", "vold", "servicemanager", NULL
};

static int caller_is_inert(void)
{
	char buf[256];
	int fd = open("/proc/self/cmdline", O_RDONLY);
	ssize_t n;
	int i;

	if (fd < 0)
		return 1;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return 1;
	buf[n] = 0;
	for (i = 0; inert_procs[i]; i++)
		if (strstr(buf, inert_procs[i]))
			return 1;
	return 0;
}

/* Texture-event log destination.  The old Angry Birds debug default
 * (/data/data/com.rovio.angrybirds/files/nova-tex.log) is kept only as a
 *Phase 5 reconsideration note (see port/gpu/android/README-PHASE0.md);
 * the neutral default is the SD-card log every app can write.  Build
 * with -DNOVA_TEXLOG_PATH="\"/sdcard/nova-tex.log\"" (see build.sh
 * TEXLOG_PATH=) or pass TEXLOG_PATH=... to override per build. */
#ifndef NOVA_TEXLOG_PATH
#define NOVA_TEXLOG_PATH "/sdcard/nova-tex.log"
#endif

EGLAPI EGLBoolean eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor)
{
	(void)dpy;
	if (caller_is_inert()) {
		/* Silent on purpose: this runs in logd-less early boot processes. */
		return set_error(EGL_NOT_INITIALIZED) ? EGL_FALSE : EGL_FALSE;
	}
	if (major)
		*major = 1;
	if (minor)
		*minor = 4;
	/* Debug aid (temporary): dump every texture event (glTexImage2D /
	 * glTexSubImage2D / filters / glCompressedTexImage2D) to the SD card, so a
	 * corrupted on-screen texture can be identified without a debugger.
	 * Every process appends (see novaSetTextureLogPath), so an early throwaway
	 * process cannot wipe the log of the process that actually draws. */
	{
		static int texlog_done;
		if (!texlog_done) {
			extern void novaSetTextureLogPath(const char *path);
			texlog_done = 1;
			novaSetTextureLogPath(NOVA_TEXLOG_PATH);
			fprintf(stderr, "pica-shim: texture log -> %s\n", NOVA_TEXLOG_PATH);
		}
	}
	/* Texture-cache directory for the LRU eviction machinery, derived from
	 * the SAME files dir as the texture log above: <filesdir>/nova-tex-cache.
	 * Without it g_tex_cache_dir stays empty, nothing ever becomes
	 * disk-backed, and every evictability gate in texture.c rejects every
	 * candidate - nova_tex_evict_pass would be dead code again. The
	 * directory (and its rt/ subdir) is created lazily on the first store
	 * (nova_mkdir_p), so no mkdir is needed here. */
	{
		static int texcache_done;
		if (!texcache_done) {
			static char cache_dir[256];
#ifdef NOVA_TEXCACHE_DIR
			/* Explicit override, mirroring the NOVA_TEXLOG_PATH knob. */
			snprintf(cache_dir, sizeof(cache_dir), "%s", NOVA_TEXCACHE_DIR);
#else
			/* <filesdir> = everything before the log file's last '/'. */
			const char *logp = NOVA_TEXLOG_PATH;
			const char *slash = strrchr(logp, '/');
			size_t n = slash ? (size_t) (slash - logp) : 0;
			if (n == 0 || n + sizeof("/nova-tex-cache") > sizeof(cache_dir)) {
				cache_dir[0] = '\0';
			} else {
				memcpy(cache_dir, logp, n);
				memcpy(cache_dir + n, "/nova-tex-cache",
				       sizeof("/nova-tex-cache"));
			}
#endif
			texcache_done = 1;
			if (cache_dir[0]) {
				nova_texture_cache_set_directory(cache_dir);
				fprintf(stderr, "pica-shim: tex cache -> %s\n", cache_dir);
			}
		}
	}
	return EGL_TRUE;
}

EGLAPI EGLBoolean eglTerminate(EGLDisplay dpy)
{
	(void)dpy;
	return EGL_TRUE;
}

EGLAPI const char *eglQueryString(EGLDisplay dpy, EGLint name)
{
	(void)dpy;
	switch (name) {
	case EGL_VENDOR:
		return "Cyano3DS PICA200";
	case EGL_VERSION:
		return "1.4 Cyano3DS-pica";
	case EGL_EXTENSIONS:
		return "";
	case EGL_CLIENT_APIS:
		return "OpenGL_ES";
	default:
		set_error(EGL_BAD_PARAMETER);
		return NULL;
	}
}

EGLAPI EGLint eglGetError(void)
{
	EGLint e = g_egl_error;
	g_egl_error = EGL_SUCCESS;
	return e;
}

static EGLBoolean cfg_matches(const struct pica_cfg *c, const EGLint *attribs)
{
	int i;

	if (!attribs)
		return EGL_TRUE;
	for (i = 0; attribs[i] != EGL_NONE; i += 2) {
		EGLint a = attribs[i], v = attribs[i + 1];
		EGLint have;

		switch (a) {
		case EGL_SURFACE_TYPE:
			if ((cfg_surface_bits(c->id) & v) != (v & (EGL_WINDOW_BIT | EGL_PBUFFER_BIT)))
				return EGL_FALSE;
			break;
		case EGL_RENDERABLE_TYPE:
			if (!(v & EGL_OPENGL_ES_BIT))
				return EGL_FALSE;
			break;
		case EGL_RED_SIZE: have = c->red; goto ge;
		case EGL_GREEN_SIZE: have = c->green; goto ge;
		case EGL_BLUE_SIZE: have = c->blue; goto ge;
		case EGL_ALPHA_SIZE: have = c->alpha; goto ge;
		case EGL_DEPTH_SIZE: have = c->depth; goto ge;
		case EGL_STENCIL_SIZE: have = c->stencil; goto ge;
		case EGL_BUFFER_SIZE: have = c->red + c->green + c->blue + c->alpha; goto ge;
ge:
			if (v != EGL_DONT_CARE && have < v)
				return EGL_FALSE;
			break;
		case EGL_CONFIG_CAVEAT:
			if (v != EGL_DONT_CARE && v != c->caveat)
				return EGL_FALSE;
			break;
		case EGL_NATIVE_VISUAL_ID:
			if (v != c->native_id)
				return EGL_FALSE;
			break;
		case EGL_CONFIG_ID:
			if (v != c->id)
				return EGL_FALSE;
			break;
		case EGL_LEVEL:
			if (v != 0)
				return EGL_FALSE;
			break;
		case EGL_TRANSPARENT_TYPE:
			if (v != EGL_NONE)
				return EGL_FALSE;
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
				  EGLint config_size, EGLint *num_config)
{
	EGLint n = 0, i;

	(void)dpy;
	if (!num_config)
		return set_error(EGL_BAD_PARAMETER) ? EGL_FALSE : EGL_FALSE;
	/* `libs/EGL/egl.cpp:eglChooseConfig()` calls every implementation that
	 * has a DSO, whether or not its eglInitialize() succeeded, and then
	 * binary-searches the configs it gets back in that implementation's
	 * `dp->disp[i].config` list.  For an inert process (SurfaceFlinger,
	 * system_server, ...) eglInitialize() returned EGL_FALSE, so that list
	 * is NULL/empty: handing out configs here makes the loader return
	 * EGL_BAD_CONFIG for the whole call, which is what killed
	 * SurfaceFlinger.  Report "no configs" instead. */
	if (caller_is_inert()) {
		*num_config = 0;
		return EGL_TRUE;
	}
	for (i = 0; i < NCONFIGS; i++) {
		if (!cfg_matches(&pica_configs[i], attribs))
			continue;
		if (configs && n < config_size)
			configs[n] = (EGLConfig)(intptr_t)(i + 1);
		n++;
	}
	*num_config = n;
	return EGL_TRUE;
}

EGLAPI EGLBoolean eglGetConfigs(EGLDisplay dpy, EGLConfig *configs, EGLint config_size,
				EGLint *num_config)
{
	EGLint i;
	(void)dpy;
	if (!num_config)
		return EGL_FALSE;
	if (caller_is_inert()) {
		*num_config = 0;
		return EGL_TRUE;
	}
	for (i = 0; i < NCONFIGS; i++)
		if (configs && i < config_size)
			configs[i] = (EGLConfig)(intptr_t)(i + 1);
	*num_config = NCONFIGS;
	return EGL_TRUE;
}

EGLAPI EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config, EGLint attribute,
				     EGLint *value)
{
	int idx = (int)(intptr_t)config - 1;
	struct pica_cfg *c;

	(void)dpy;
	if (idx < 0 || idx >= NCONFIGS || !value)
		return set_error(EGL_BAD_CONFIG) ? EGL_FALSE : EGL_FALSE;
	c = &pica_configs[idx];
	switch (attribute) {
	case EGL_BUFFER_SIZE: *value = c->red + c->green + c->blue + c->alpha; break;
	case EGL_RED_SIZE: *value = c->red; break;
	case EGL_GREEN_SIZE: *value = c->green; break;
	case EGL_BLUE_SIZE: *value = c->blue; break;
	case EGL_ALPHA_SIZE: *value = c->alpha; break;
	case EGL_DEPTH_SIZE: *value = c->depth; break;
	case EGL_STENCIL_SIZE: *value = c->stencil; break;
	case EGL_CONFIG_ID: *value = c->id; break;
	case EGL_CONFIG_CAVEAT: *value = c->caveat; break;
	case EGL_NATIVE_VISUAL_ID: *value = c->native_id; break;
	case EGL_NATIVE_RENDERABLE: *value = EGL_TRUE; break;
	case EGL_SURFACE_TYPE: *value = cfg_surface_bits(c->id); break;
	case EGL_RENDERABLE_TYPE: *value = EGL_OPENGL_ES_BIT; break;
	case EGL_LEVEL: *value = 0; break;
	case EGL_MAX_PBUFFER_WIDTH:
	case EGL_MAX_PBUFFER_HEIGHT: *value = 1024; break;
	case EGL_MAX_PBUFFER_PIXELS: *value = 1024 * 1024; break;
	case EGL_SAMPLES: *value = 0; break;
	case EGL_SAMPLE_BUFFERS: *value = 0; break;
	case EGL_MIN_SWAP_INTERVAL: *value = 0; break;
	case EGL_MAX_SWAP_INTERVAL: *value = 1; break;
	case EGL_TRANSPARENT_TYPE: *value = EGL_NONE; break;
	case EGL_COLOR_BUFFER_TYPE: *value = 0x303F /* EGL_RGB_BUFFER */; break;
	case EGL_CONFORMANT: *value = EGL_OPENGL_ES_BIT; break;
	default:
		return set_error(EGL_BAD_ATTRIBUTE) ? EGL_FALSE : EGL_FALSE;
	}
	return EGL_TRUE;
}

static struct pica_surface *surface_alloc(void)
{
	int i;
	for (i = 0; i < MAX_SURFACES; i++) {
		if (!surfaces[i]) {
			surfaces[i] = calloc(1, sizeof(struct pica_surface));
			return surfaces[i];
		}
	}
	return NULL;
}

EGLAPI EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config,
					 NativeWindowType win, const EGLint *attribs)
{
	struct pica_surface *s;
	int idx = (int)(intptr_t)config - 1;
	EGLint format = WINDOW_FORMAT_RGB_565;
	int i;

	(void)dpy;
	(void)attribs;
	if (idx < 0 || idx >= NCONFIGS)
		return set_error(EGL_BAD_CONFIG) ? EGL_NO_SURFACE : EGL_NO_SURFACE;
	if (!win)
		return set_error(EGL_BAD_NATIVE_WINDOW) ? EGL_NO_SURFACE : EGL_NO_SURFACE;

	s = surface_alloc();
	if (!s)
		return set_error(EGL_BAD_ALLOC) ? EGL_NO_SURFACE : EGL_NO_SURFACE;

	format = pica_configs[idx].native_id;
	s->kind = 0;
	s->win = (ANativeWindow *)win;
	/* Actual window size first (fallback 320x240), then size the buffers
	 * to match it - hardcoding NOVA_SCREEN_W/H here made the compositor
	 * scale a 320x240 buffer into the smaller surface (y-squash). */
	s->width = ANativeWindow_getWidth(s->win);
	s->height = ANativeWindow_getHeight(s->win);
	if (s->width <= 0)
		s->width = 320;
	if (s->height <= 0)
		s->height = 240;
	ANativeWindow_setBuffersGeometry((ANativeWindow *)win, s->width, s->height, format);
	s->format = ANativeWindow_getFormat(s->win);
	s->cfg_id = pica_configs[idx].id;
	(void)i;
	return (EGLSurface)s;
}

EGLAPI EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config,
					  const EGLint *attribs)
{
	struct pica_surface *s;
	int idx = (int)(intptr_t)config - 1;

	(void)dpy;
	if (idx < 0 || idx >= NCONFIGS)
		return EGL_NO_SURFACE;
	s = surface_alloc();
	if (!s)
		return EGL_NO_SURFACE;
	s->kind = 1;
	s->width = 320;
	s->height = 240;
	for (; attribs && attribs[0] != EGL_NONE; attribs += 2) {
		if (attribs[0] == EGL_WIDTH)
			s->width = attribs[1];
		else if (attribs[0] == EGL_HEIGHT)
			s->height = attribs[1];
	}
	s->cfg_id = pica_configs[idx].id;
	return (EGLSurface)s;
}

EGLAPI EGLSurface eglCreatePixmapSurface(EGLDisplay dpy, EGLConfig config,
					 NativePixmapType pixmap, const EGLint *attribs)
{
	(void)dpy; (void)config; (void)pixmap; (void)attribs;
	return set_error(EGL_BAD_MATCH) ? EGL_NO_SURFACE : EGL_NO_SURFACE;
}

EGLAPI EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surface)
{
	int i;
	(void)dpy;
	for (i = 0; i < MAX_SURFACES; i++) {
		if (surfaces[i] == (struct pica_surface *)surface) {
			free(surfaces[i]);
			surfaces[i] = NULL;
			return EGL_TRUE;
		}
	}
	return EGL_TRUE;
}

EGLAPI EGLBoolean eglQuerySurface(EGLDisplay dpy, EGLSurface surface, EGLint attribute,
				  EGLint *value)
{
	struct pica_surface *s = (struct pica_surface *)surface;
	(void)dpy;
	if (!s || !value)
		return EGL_FALSE;
	switch (attribute) {
	case EGL_WIDTH: *value = s->width; return EGL_TRUE;
	case EGL_HEIGHT: *value = s->height; return EGL_TRUE;
	case EGL_SWAP_BEHAVIOR: *value = EGL_BUFFER_DESTROYED; return EGL_TRUE;
	case EGL_LARGEST_PBUFFER: *value = 0; return EGL_TRUE;
	default: return EGL_FALSE;
	}
}

EGLAPI EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share,
				   const EGLint *attribs)
{
	(void)dpy; (void)config; (void)share; (void)attribs;
	ctx_exists = 1;
	return (EGLContext)0x1;
}

EGLAPI EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx)
{
	(void)dpy; (void)ctx;
	ctx_exists = 0;
	return EGL_TRUE;
}

EGLAPI EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read,
				 EGLContext ctx)
{
	(void)dpy;
	if (ctx == EGL_NO_CONTEXT || draw == EGL_NO_SURFACE) {
		cur_draw = cur_read = NULL;
		return EGL_TRUE;
	}
	cur_draw = (struct pica_surface *)draw;
	cur_read = (struct pica_surface *)read;
	gl_ensure();
	if (cur_draw->kind == 0) {
		cur_width = cur_draw->width;
		cur_height = cur_draw->height;
	}
	return EGL_TRUE;
}

EGLAPI EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface)
{
	struct pica_surface *s = (struct pica_surface *)surface;
	(void)dpy;
	if (!s)
		return set_error(EGL_BAD_SURFACE) ? EGL_FALSE : EGL_FALSE;
	gl_ensure();
	novaSwapBuffers();
	if (s->kind == 0)
		present_window(s);
	return EGL_TRUE;
}

EGLAPI EGLBoolean eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surface, EGLint attribute,
				   EGLint value)
{
	(void)dpy; (void)surface; (void)attribute; (void)value;
	return EGL_TRUE;
}

EGLAPI EGLBoolean eglBindTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer)
{
	(void)dpy; (void)surface; (void)buffer;
	return EGL_FALSE;
}

EGLAPI EGLBoolean eglReleaseTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer)
{
	(void)dpy; (void)surface; (void)buffer;
	return EGL_FALSE;
}

EGLAPI EGLBoolean eglSwapInterval(EGLDisplay dpy, EGLint interval)
{
	(void)dpy;
	cur_swap_interval = interval;
	novaSetSwapInterval(interval);
	return EGL_TRUE;
}

EGLAPI EGLBoolean eglBindAPI(EGLenum api)
{
	return (api == EGL_OPENGL_ES_API) ? EGL_TRUE
					  : (set_error(EGL_BAD_PARAMETER) ? EGL_FALSE : EGL_FALSE);
}

EGLAPI EGLenum eglQueryAPI(void) { return EGL_OPENGL_ES_API; }
EGLAPI EGLBoolean eglWaitClient(void) { return EGL_TRUE; }
EGLAPI EGLBoolean eglWaitGL(void) { return EGL_TRUE; }
EGLAPI EGLBoolean eglWaitNative(EGLint engine) { (void)engine; return EGL_TRUE; }
EGLAPI EGLBoolean eglCopyBuffers(EGLDisplay dpy, EGLSurface surface, NativePixmapType target)
{
	(void)dpy; (void)surface; (void)target;
	return EGL_FALSE;
}
EGLAPI EGLBoolean eglReleaseThread(void) { return EGL_TRUE; }

EGLAPI EGLSurface eglCreatePbufferFromClientBuffer(EGLDisplay dpy, EGLenum buftype,
						   EGLClientBuffer buffer, EGLConfig config,
						   const EGLint *attribs)
{
	(void)dpy; (void)buftype; (void)buffer; (void)config; (void)attribs;
	return EGL_NO_SURFACE;
}

EGLAPI EGLBoolean eglLockSurfaceKHR(EGLDisplay dpy, EGLSurface surface, const EGLint *attribs)
{
	(void)dpy; (void)surface; (void)attribs;
	return EGL_TRUE;
}
EGLAPI EGLBoolean eglUnlockSurfaceKHR(EGLDisplay dpy, EGLSurface surface)
{
	(void)dpy; (void)surface;
	return EGL_TRUE;
}
EGLAPI EGLImageKHR eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target,
				     EGLClientBuffer buffer, const EGLint *attribs)
{
	(void)dpy; (void)ctx; (void)target; (void)buffer; (void)attribs;
	return NULL;
}
EGLAPI EGLBoolean eglDestroyImageKHR(EGLDisplay dpy, EGLImageKHR image)
{
	(void)dpy; (void)image;
	return EGL_FALSE;
}
EGLAPI EGLBoolean eglSetSwapRectangleANDROID(EGLDisplay dpy, EGLSurface surface, EGLint l,
					     EGLint t, EGLint w, EGLint h)
{
	(void)dpy; (void)surface; (void)l; (void)t; (void)w; (void)h;
	return EGL_TRUE;
}
EGLAPI EGLClientBuffer eglGetRenderBufferANDROID(EGLDisplay dpy, EGLSurface surface)
{
	(void)dpy; (void)surface;
	return NULL;
}

EGLAPI EGLContext eglGetCurrentContext(void) { return ctx_exists ? (EGLContext)0x1 : EGL_NO_CONTEXT; }
EGLAPI EGLSurface eglGetCurrentSurface(EGLint readdraw)
{
	return readdraw == EGL_READ ? (EGLSurface)cur_read : (EGLSurface)cur_draw;
}
EGLAPI EGLDisplay eglGetCurrentDisplay(void) { return (EGLDisplay)0x1; }

EGLAPI EGLBoolean eglQueryContext(EGLDisplay dpy, EGLContext ctx, EGLint attribute,
				  EGLint *value)
{
	(void)dpy; (void)ctx; (void)value;
	return EGL_FALSE;
}

/* glXxx live in NovaGL, statically linked into the same object; resolve
 * them through our own handle because libEGL loads us with RTLD_LOCAL. */
void (*eglGetProcAddress(const char *name))(void);

static void *self_handle(void)
{
	static void *h;
	Dl_info info;
	if (!h) {
		if (dladdr((void *)eglGetProcAddress, &info) && info.dli_fname)
			h = dlopen(info.dli_fname, RTLD_NOW | RTLD_LOCAL);
		if (!h)
			h = (void *)-1;
	}
	return h;
}

EGLAPI void (*eglGetProcAddress(const char *name))(void)
{
	void *h;
	if (!name)
		return NULL;
	h = self_handle();
	if (h && h != (void *)-1) {
		void *f = dlsym(h, name);
		if (f)
			return (void (*)(void))f;
	}
	return (void (*)(void))dlsym(RTLD_DEFAULT, name);
}
