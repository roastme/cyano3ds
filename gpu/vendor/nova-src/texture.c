#include "NovaGL.h"
#include "utils.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>

#include <dirent.h>
#include "stb_ds.h"

#define NOVA_TEXTURE_PAGE_SIZE 1024

// Forward declarations for helpers used by the cache block below (defined later in this TU).
static inline GLuint active_bound_texture(void);

static void apply_slot_params_to_tex(C3D_Tex *tex, const TexSlot *slot);

static int row_stride_bytes(int width, int bytes_per_pixel, int alignment);

static void nova_tex_params_changed(GLuint id);

// ===[ Persistent texture cache (see NovaGL.h for API contract) ]===
//
// Cache file layout (little-endian):
//   magic        = 'NVSW' (0x5753564E)
//   version      = 1
//   fmt          = GPU_TEXCOLOR
//   pot_w, pot_h = hardware texture size (power of two, post-downscale)
//   tgt_w, tgt_h = logical texture size used for UV math in the caller
//   orig_w, orig_h = original image size before any downscale
//   data_size    = pot_w * pot_h * bpp
// body:
//   <data_size> bytes of morton-swizzled pixels (byte-for-byte what goes into C3D_Tex->data)

#define NOVA_TEXCACHE_MAGIC    0x5753564Eu   // 'NVSW' LE
/* v2: invalidates every entry written while the (now opt-in) GX HW-swizzle
 * path was scrambling RGBA byte order — those cache files contain
 * channel-swapped texel data ("red instead of blue" forever, even after the
 * upload path was fixed, because the poisoned conversion was re-served from
 * disk).
 * v3: adds mip_levels — payloads may carry a full pre-swizzled mip chain
 * (levels stored back-to-back in citro3d's contiguous layout, each halving
 * down to no smaller than 8px). Offline preprocessors generate these so the
 * console never decodes, downscales, mips or swizzles anything at load.
 * v4: two breaking fixes at once.
 *   - Orientation: v3 payloads were baked bottom-up; OpenMW's world path
 *     (OSG dds_flip) + NovaGL's flipping CPU swizzler cancel out, so correct
 *     PICA memory is TOP-DOWN (row 0 = top row). Every v3 file rendered
 *     upside down and must be rejected.
 *   - Adds the PICA's native compressed formats: GPU_ETC1 (4bpp) and
 *     GPU_ETC1A4 (8bpp) — 4-8x smaller than the RGBA8 bake, which is what
 *     lets the whole working set live in VRAM + a small linear slice.
 *     Layout: 8x8 tiles row-major, 4x4 blocks Morton-ordered inside a tile,
 *     each 64-bit ETC1 word little-endian; ETC1A4 carries an 8-byte alpha
 *     word (nibble = x*4+y) before each color word. Uncompressed fmts stay
 *     legal in v4 — the runtime store writes those.
 * v5: GL_ALPHA textures briefly baked as LA8 (L=0xFF) to fix black MODULATE
 *     fonts (PICA samples A8 RGB as 0).
 * v6: reverted to A8 — the fix moved to the TEV level (TexSlot.alpha_only:
 *     fixed env modes REPLACE the RGB half with the incoming colour, matching
 *     the GLES1.1 base-format rule; GL_COMBINE wants RGB=0 = exactly A8).
 *     v5's LA8 payloads must miss so alpha textures re-bake as A8. */
#define NOVA_TEXCACHE_VERSION  6u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t fmt;
    uint32_t pot_w;
    uint32_t pot_h;
    uint32_t tgt_w;
    uint32_t tgt_h;
    uint32_t orig_w;
    uint32_t orig_h;
    uint32_t data_size; // total payload bytes across ALL mip levels
    uint32_t mip_levels; // >= 1
} NovaTexCacheHeader;

/* Bytes of one w x h mip level. ETC1 packs 4 bits per texel, ETC1A4 packs 8;
 * everything else is gpu_texfmt_bpp() whole bytes. */
static size_t nova_texcache_level_size(int w, int h, GPU_TEXCOLOR fmt) {
    size_t texels = (size_t) w * (size_t) h;
    if (fmt == GPU_ETC1) return texels / 2;
    if (fmt == GPU_ETC1A4) return texels;
    return texels * (size_t) gpu_texfmt_bpp(fmt);
}

/* Total bytes of a pot_w x pot_h texture with `mips` levels (each level
 * halves, preprocessors keep every level >= 8px so the chain is valid). */
static size_t nova_texcache_total_size(int pot_w, int pot_h, GPU_TEXCOLOR fmt, uint32_t mips) {
    size_t total = 0;
    int w = pot_w, h = pot_h;
    for (uint32_t l = 0; l < mips; l++) {
        total += nova_texcache_level_size(w, h, fmt);
        w >>= 1;
        h >>= 1;
    }
    return total;
}

static char g_tex_cache_dir[256] = {0};
static int g_tex_cache_dir_ready = 0;

static struct {
    uint32_t key;
    char value;
} *g_cache_index = NULL;

static int g_cache_index_built = 0;

static void build_cache_index(void) {
    if (g_cache_index_built) return;
    g_cache_index_built = 1;
    if (g_tex_cache_dir[0] == 0) return;

    DIR *dir = opendir(g_tex_cache_dir);
    if (!dir) return;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strstr(ent->d_name, ".nsw")) {
            uint32_t hash;
            if (sscanf(ent->d_name, "%08x.nsw", &hash) == 1) {
                hmput(g_cache_index, hash, 1);
            }
        }
    }
    closedir(dir);
}

// ================================================

static void nova_mkdir_p(const char *path) {
    char buf[256];
    size_t n = strnlen(path, sizeof(buf) - 1);
    memcpy(buf, path, n);
    buf[n] = 0;
    for (size_t i = 1; i < n; i++) {
        if (buf[i] == '/') {
            buf[i] = 0;
            mkdir(buf, 0777);
            buf[i] = '/';
        }
    }
    mkdir(buf, 0777);
}

static void nova_tex_cache_ensure_dir(void) {
    if (g_tex_cache_dir_ready) return;
    if (g_tex_cache_dir[0] == 0) return;
    nova_mkdir_p(g_tex_cache_dir);
    g_tex_cache_dir_ready = 1;
}

static int nova_tex_cache_path(char *buf, size_t bufSize, uint32_t hash) {
    if (g_tex_cache_dir[0] == 0) return 0;
    int n = snprintf(buf, bufSize, "%s/%08x.nsw", g_tex_cache_dir, hash);
    return (n > 0 && (size_t) n < bufSize);
}

void nova_texture_cache_set_directory(const char *dir) {
    if (dir == NULL || dir[0] == 0) {
        g_tex_cache_dir[0] = 0;
        g_tex_cache_dir_ready = 0;
        return;
    }
    size_t n = strnlen(dir, sizeof(g_tex_cache_dir) - 1);
    memcpy(g_tex_cache_dir, dir, n);
    g_tex_cache_dir[n] = 0;
    if (n > 0 && g_tex_cache_dir[n - 1] == '/') g_tex_cache_dir[n - 1] = 0;
    g_tex_cache_dir_ready = 0;

    // Сбрасываем индекс при смене директории
    g_cache_index_built = 0;
    hmfree(g_cache_index);
}

// МГНОВЕННАЯ ПРОВЕРКА КЭША (Без медленных fopen!)
int nova_texture_cache_has(uint32_t hash) {
    build_cache_index();
    return hmgeti(g_cache_index, hash) >= 0;
}

/* ===[ Failed-load self-heal queue ]===
 * A texture whose .nsw load failed under memory pressure (linear/VRAM OOM in
 * a cell-transition allocation storm) must not stay dead forever: the host
 * engine uploads once and never retries. Failed slots remember their cache
 * hash and are re-attempted from novaSwapBuffers (nova_texcache_retry_tick)
 * a few frames later, when the transition's deferred frees have collected. */
#define NOVA_NSW_RETRY_CAP 128
static struct { GLuint id; uint32_t hash; } s_nsw_retry[NOVA_NSW_RETRY_CAP];
static int s_nsw_retry_count = 0;

static void nova_nsw_retry_push(GLuint id, uint32_t hash) {
    if (id == 0 || id >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[id];
    slot->nsw_hash = hash;
    if (slot->nsw_pending) return;                 /* already queued */
    if (s_nsw_retry_count >= NOVA_NSW_RETRY_CAP) return; /* full — drop; a later
                                                    * re-bind upload re-queues */
    slot->nsw_pending = 1;
    s_nsw_retry[s_nsw_retry_count].id = id;
    s_nsw_retry[s_nsw_retry_count].hash = hash;
    s_nsw_retry_count++;
}

/* Stream one .nsw file into texture slot `bound`. Shared by the offline
 * path-hash cache (nova_texture_cache_load), the runtime content-hash store
 * (nova_rt_try_load) and the self-heal retry tick.
 *
 * Allocation runs a PRESSURE LADDER instead of failing outright:
 *   1. VRAM-first, then linear (the historical behaviour);
 *   2. on failure: nova_emergency_reclaim() (retire GPU, collect every
 *      deferred-free bucket) and retry the same size;
 *   3. still failing: drop the largest mip level and retry — each step
 *      quarters the footprint, trading resolution for existence. A half-res
 *      wall beats a black wall.
 *   4. nothing fit even at 8x8: fail WITHOUT leaving storage behind.
 * A partial SD read likewise retires the storage instead of leaving an
 * allocated-but-unwritten texture (whose zero texels render pitch black). */
static int nova_texcache_load_into(GLuint bound, const char *path, int *out_orig_w, int *out_orig_h) {
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return 0;
    TexSlot *slot = &g.textures[bound];
    if (slot->is_cube) return 0; /* .nsw files are 2D-only */

    FILE *f = fopen(path, "rb");
    if (f == NULL) return 0;

    // ===[ ФИКС СКОРОСТИ 2: БУФЕРИЗАЦИЯ FAT32 ]===
    // Ускоряет чтение огромных файлов с SD-карты на 3DS в 5-10 раз.
    setvbuf(f, NULL, _IOFBF, 128 * 1024);
    // ============================================

    NovaTexCacheHeader hdr;
    if (fread(&hdr, sizeof(hdr), 1, f) != 1) {
        fclose(f);
        return 0;
    }
    if (hdr.magic != NOVA_TEXCACHE_MAGIC || hdr.version != NOVA_TEXCACHE_VERSION) {
        fclose(f);
        return 0;
    }
    if (hdr.pot_w < 8 || hdr.pot_h < 8 || hdr.pot_w > 1024 || hdr.pot_h > 1024) {
        fclose(f);
        return 0;
    }
    if (hdr.mip_levels < 1 || hdr.mip_levels > 8) {
        fclose(f);
        return 0;
    }
    /* Every level must stay >= 8px for the PICA. */
    if (((int) hdr.pot_w >> (hdr.mip_levels - 1)) < 8 || ((int) hdr.pot_h >> (hdr.mip_levels - 1)) < 8) {
        fclose(f);
        return 0;
    }

    if (hdr.fmt > (uint32_t) GPU_ETC1A4 || hdr.fmt == (uint32_t) GPU_HILO8) {
        fclose(f);
        return 0;
    }
    GPU_TEXCOLOR fmt = (GPU_TEXCOLOR) hdr.fmt;
    size_t expected = nova_texcache_total_size((int) hdr.pot_w, (int) hdr.pot_h, fmt, hdr.mip_levels);
    if (hdr.data_size != expected) {
        fclose(f);
        return 0;
    }

    if (slot->allocated) {
        /* Mip pyramid depth is baked into the allocation — always re-create. */
        nova_tex_gc_push(&slot->tex);
        nova_invalidate_tex_bind((GLuint) (slot - g.textures));
        slot->allocated = 0;
    }

    /* --- Allocation pressure ladder (see function comment) --- */
    int pw = (int) hdr.pot_w, ph = (int) hdr.pot_h;
    int levels = (int) hdr.mip_levels;
    int dropped = 0;
    int reclaimed = 0;
    int on_vram = 0;
    for (;;) {
        size_t want = nova_texcache_total_size(pw, ph, fmt, (uint32_t) levels);
        C3D_TexInitParams params;
        memset(&params, 0, sizeof(params));
        params.width = (u16) pw;
        params.height = (u16) ph;
        params.maxLevel = (u8) (levels - 1);
        params.format = fmt;
        params.type = GPU_TEX_2D;
        /* VRAM first: PICA samples it at full speed and every byte here is a
         * byte of linear RAM handed back to vertex buffers (the open world
         * was running linear down to a few hundred bytes on geometry alone).
         * Keep a reserve for render targets and FBO RTT (local map). */
        params.onVram = vramSpaceFree() > want + (size_t) (1536 * 1024);
        if (C3D_TexInitWithParams(&slot->tex, NULL, params)) {
            on_vram = params.onVram;
            break;
        }
        if (params.onVram) {
            params.onVram = false;
            if (C3D_TexInitWithParams(&slot->tex, NULL, params)) {
                on_vram = 0;
                break;
            }
        }
        if (!reclaimed) {
            /* Retire in-flight GPU work + collect every deferred-free bucket,
             * then retry the SAME size — during a cell transition megabytes
             * of the old cell sit parked in the GC waiting for the swap. */
            reclaimed = 1;
            nova_emergency_reclaim();
            continue;
        }
        if (levels >= 2 && (pw >> 1) >= 8 && (ph >> 1) >= 8) {
            pw >>= 1;
            ph >>= 1;
            levels--;
            dropped++;
            continue;
        }
        fclose(f);
        gl_set_error(GL_OUT_OF_MEMORY);
        return 0;
    }
    slot->allocated = 1;
    /* Storage was re-created under the same GL id: the per-unit TexBind
     * skip-cache may still hold the OLD data pointer — force a re-emit. */
    nova_invalidate_tex_bind(bound);

    slot->fmt = fmt;
    slot->pot_w = pw;
    slot->pot_h = ph;
    /* tgt/orig describe UV math for the caller; the offline bake keeps
     * tgt == pot, so a dropped level halves the logical size too. */
    slot->width = (int) hdr.tgt_w >> dropped;
    slot->height = (int) hdr.tgt_h >> dropped;
    if (slot->width < 1) slot->width = 1;
    if (slot->height < 1) slot->height = 1;
    slot->orig_width = (int) hdr.orig_w;
    slot->orig_height = (int) hdr.orig_h;
    slot->has_mipmap = levels > 1;
    slot->mip_uploaded_mask = (uint16_t) ((1u << levels) - 1u);
    slot->is_solid_optimized = (slot->pot_w == 8 && slot->pot_h == 8 && (
                                    slot->orig_width > 8 || slot->orig_height > 8));

    if (dropped) {
        /* Levels are stored largest-first: skip the ones we couldn't afford. */
        size_t skip = nova_texcache_total_size((int) hdr.pot_w, (int) hdr.pot_h, fmt, (uint32_t) dropped);
        static int s_shrink_logged = 0;
        if (s_shrink_logged < 8) {
            printf("[NOVA] tex %s: pressure-shrunk %ux%u -> %dx%d (%d level(s) dropped)\n",
                   path, (unsigned) hdr.pot_w, (unsigned) hdr.pot_h, pw, ph, dropped);
            s_shrink_logged++;
        }
        if (fseek(f, (long) skip, SEEK_CUR) != 0) {
            fclose(f);
            nova_tex_gc_push(&slot->tex);
            nova_invalidate_tex_bind(bound);
            slot->allocated = 0;
            return 0;
        }
    }

    /* citro3d stores mip levels contiguously — one read fills the pyramid.
     * VRAM path: plain CPU write, deliberately NO GX transfer. Cache loads
     * run MID-FRAME (OSG texture apply inside the render traversal) and a
     * synchronous GX transfer races citro3d's render queue for the GX
     * command slot: sometimes fine, sometimes the queue corrupts (garbage
     * DisplayTransfer addresses, then a PANIC assert). Uncached VRAM stores
     * are slower per byte, but this only runs at load time; no cache flush
     * needed — VRAM is uncached for the CPU. */
    size_t want = nova_texcache_total_size(pw, ph, fmt, (uint32_t) levels);
    size_t got = fread(slot->tex.data, 1, want, f);
    fclose(f);
    if (got != want) {
        /* NEVER leave an allocated-but-unwritten texture: its zero texels
         * render pitch black. Retire the storage and report failure. */
        nova_tex_gc_push(&slot->tex);
        nova_invalidate_tex_bind(bound);
        slot->allocated = 0;
        return 0;
    }
    apply_slot_params_to_tex(&slot->tex, slot);
    if (!on_vram)
        C3D_TexFlush(&slot->tex);

    slot->nsw_pending = 0; /* healed (or was never queued) */
    slot->evicted = 0;     /* storage is resident again (LRU restore path) */
    slot->last_used_frame = (uint32_t) g.frame_index;
    if (out_orig_w) *out_orig_w = slot->orig_width;
    if (out_orig_h) *out_orig_h = slot->orig_height;
    return 1;
}

/* Legacy entry point: loads into the currently-bound slot. */
static int nova_texcache_load_path(const char *path, int *out_orig_w, int *out_orig_h) {
    return nova_texcache_load_into(active_bound_texture(), path, out_orig_w, out_orig_h);
}

int nova_texture_cache_load(uint32_t hash, int *out_orig_w, int *out_orig_h) {
    char path[320];
    if (!nova_tex_cache_path(path, sizeof(path), hash)) return 0;
    if (!nova_texcache_load_path(path, out_orig_w, out_orig_h)) return 0;
    /* Loaded from the offline bake — the slot is disk-backed, i.e. LRU-
     * evictable and lazily restorable from this same file. */
    GLuint bound = active_bound_texture();
    if (bound > 0 && bound < NOVA_MAX_TEXTURES) {
        g.textures[bound].disk_hash = hash;
        g.textures[bound].disk_src = NOVA_TEX_DISK_OFFLINE;
    }
    return 1;
}

/* Self-heal tick (called from novaSwapBuffers, right after the GC collects):
 * re-attempt a couple of failed .nsw loads per tick. Throttled to every 16th
 * frame so an ongoing pressure spike isn't answered with an SD-read storm. */
void nova_texcache_retry_tick(void) {
    if (s_nsw_retry_count == 0) return;
    if ((g.frame_index & 15) != 0) return;
    int budget = 2;
    int i = 0;
    while (i < s_nsw_retry_count && budget > 0) {
        GLuint id = s_nsw_retry[i].id;
        uint32_t hash = s_nsw_retry[i].hash;
        TexSlot *slot = (id > 0 && id < NOVA_MAX_TEXTURES) ? &g.textures[id] : NULL;
        if (!slot || !slot->in_use || !slot->nsw_pending || slot->nsw_hash != hash) {
            /* Slot deleted/recycled/healed elsewhere — drop the entry. */
            s_nsw_retry[i] = s_nsw_retry[--s_nsw_retry_count];
            continue;
        }
        budget--;
        char path[320];
        int loaded = 0;
        if (!nova_tex_cache_path(path, sizeof(path), hash)
            || (loaded = nova_texcache_load_into(id, path, NULL, NULL)) != 0) {
            slot->nsw_pending = 0;
            if (loaded) {
                slot->disk_hash = hash;
                slot->disk_src = NOVA_TEX_DISK_OFFLINE;
            }
            s_nsw_retry[i] = s_nsw_retry[--s_nsw_retry_count];
            continue;
        }
        i++; /* still failing — keep queued for the next tick */
    }
}

int nova_texture_cache_peek(uint32_t hash, int *out_tgt_w, int *out_tgt_h, int *out_orig_w, int *out_orig_h) {
    char path[320];
    if (!nova_tex_cache_path(path, sizeof(path), hash)) return 0;
    FILE *f = fopen(path, "rb");
    if (f == NULL) return 0;
    NovaTexCacheHeader hdr;
    size_t got = fread(&hdr, sizeof(hdr), 1, f);
    fclose(f);
    if (got != 1 || hdr.magic != NOVA_TEXCACHE_MAGIC || hdr.version != NOVA_TEXCACHE_VERSION) return 0;
    if (out_tgt_w) *out_tgt_w = (int) hdr.tgt_w;
    if (out_tgt_h) *out_tgt_h = (int) hdr.tgt_h;
    if (out_orig_w) *out_orig_w = (int) hdr.orig_w;
    if (out_orig_h) *out_orig_h = (int) hdr.orig_h;
    return 1;
}

void nova_texture_cache_save(uint32_t hash) {
    if (g_tex_cache_dir[0] == 0) return;

    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[bound];
    if (!slot->allocated || slot->tex.data == NULL) return;

    nova_tex_cache_ensure_dir();

    char path[320];
    if (!nova_tex_cache_path(path, sizeof(path), hash)) return;

    size_t data_size = nova_texcache_level_size(slot->pot_w, slot->pot_h, slot->fmt);

    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        g_tex_cache_dir_ready = 0;
        nova_tex_cache_ensure_dir();
        f = fopen(path, "wb");
        if (f == NULL) return;
    }

    setvbuf(f, NULL, _IOFBF, 128 * 1024);

    NovaTexCacheHeader hdr = {
        .magic = NOVA_TEXCACHE_MAGIC,
        .version = NOVA_TEXCACHE_VERSION,
        .fmt = (uint32_t) slot->fmt,
        .pot_w = (uint32_t) slot->pot_w,
        .pot_h = (uint32_t) slot->pot_h,
        .tgt_w = (uint32_t) slot->width,
        .tgt_h = (uint32_t) slot->height,
        .orig_w = (uint32_t) slot->orig_width,
        .orig_h = (uint32_t) slot->orig_height,
        .data_size = (uint32_t) data_size,
        .mip_levels = 1, // runtime saves never carry a pyramid
    };
    fwrite(&hdr, sizeof(hdr), 1, f);
    fwrite(slot->tex.data, 1, data_size, f);
    fclose(f);

    build_cache_index();
    hmput(g_cache_index, hash, 1);

    /* The exact resident payload is now on disk — mark the slot evictable. */
    slot->disk_hash = hash;
    slot->disk_src = NOVA_TEX_DISK_OFFLINE;
}

// ===[ Runtime content-addressed texture cache ]===
//
// Textures that reach glTexImage2D with real pixels (font atlases, images the
// offline bake missed, mod content) are hashed by CONTENT (dims + format +
// bytes) and served from / stored to <cache>/rt/<hash>.nsw. Serving skips the
// decode-solid-scan-swizzle-mipgen pipeline AND gets the VRAM-first placement
// of the .nsw loader. Stores are serialized on a low-priority worker thread
// (core 2 on N3DS, falling back to core 1 / same-core) so SD write latency
// never stalls the render thread; the blob is memcpy'd at enqueue time so the
// slot can be freed or re-specified while the write is still queued.
//
// The offline path-hash namespace and this content-hash namespace are both
// 32-bit FNV-1a — they live in SEPARATE directories so a cross-collision
// can't serve the wrong file.

#define NOVA_RT_QUEUE_CAP 8
#define NOVA_RT_MAX_INFLIGHT_BYTES (2u * 1024u * 1024u)
#define NOVA_RT_MAX_STORE_BYTES (2u * 1024u * 1024u)

typedef struct {
    char path[320];
    void *blob;
    uint32_t size;
    uint32_t hash; /* index key — MUST be un-marked if the SD write fails,
                    * or the LRU layer evicts against a file that isn't there */
} NovaRtJob;

static struct {
    uint32_t key;
    char value;
} *g_rt_index = NULL;

static int g_rt_index_built = 0;
static LightLock g_rt_lock; /* guards g_rt_index, queue, bytes_inflight */
static int g_rt_sync_ready = 0;
static LightEvent g_rt_wake;
static NovaRtJob g_rt_queue[NOVA_RT_QUEUE_CAP];
static int g_rt_q_head = 0;
static int g_rt_q_count = 0;
static uint32_t g_rt_bytes_inflight = 0;
static Thread g_rt_thread = NULL;
static int g_rt_thread_tried = 0;

static void nova_rt_sync_init(void) {
    if (g_rt_sync_ready) return;
    LightLock_Init(&g_rt_lock);
    LightEvent_Init(&g_rt_wake, RESET_ONESHOT);
    g_rt_sync_ready = 1;
}

static int nova_rt_path(char *buf, size_t bufSize, uint32_t hash) {
    if (g_tex_cache_dir[0] == 0) return 0;
    int n = snprintf(buf, bufSize, "%s/rt/%08x.nsw", g_tex_cache_dir, hash);
    return (n > 0 && (size_t) n < bufSize);
}

/* Call with g_rt_lock held. */
static void nova_rt_build_index(void) {
    if (g_rt_index_built) return;
    g_rt_index_built = 1;
    if (g_tex_cache_dir[0] == 0) return;
    char dir[300];
    snprintf(dir, sizeof(dir), "%s/rt", g_tex_cache_dir);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        uint32_t h;
        if (strstr(ent->d_name, ".nsw") && sscanf(ent->d_name, "%08x.nsw", &h) == 1)
            hmput(g_rt_index, h, 1);
    }
    closedir(d);
}

/* Quality-knob fingerprint mixed into every RUNTIME cache key. The .nsw
 * payload is stored POST-downscale/POST-demotion, so an entry baked under
 * different quality settings must MISS and re-convert — with a content-only
 * key, one RAM_SAVING boot (cap 512 + RGBA4 saver) poisoned every later
 * full-quality boot with the shrunk payloads, permanently. Changing a knob
 * simply strands the old entries (same eviction path as any unused file). */
static uint32_t nova_tex_quality_salt(void) {
    uint32_t salt = 0x5154334Du; /* 'QT3M' domain tag */
    salt = salt * 33u + (uint32_t) (g.tex_max_size > 0 ? g.tex_max_size : 1024);
    salt = salt * 33u + (uint32_t) (g.tex_ram_saver_min_dim > 0 ? g.tex_ram_saver_min_dim : 0);
    salt = salt * 33u + (uint32_t) (g.tex_downscale > 1.0f ? (int) (g.tex_downscale * 16.0f) : 16);
    return salt;
}

/* FNV-1a over the upload's identity: dimensions, format, unpack alignment,
 * the mip request AND every source byte. Word-at-a-time keeps it ~4x faster
 * than the byte loop on the sizes that matter (font atlases, 512x512 mods)
 * while staying deterministic. */
static uint32_t nova_rt_content_hash(int w, int h, GLenum format, GLenum type,
                                     int alignment, int gen_mips, const void *pixels) {
    uint32_t hsh = 2166136261u;
#define NOVA_RT_MIX(v)                                                                                                 \
    do {                                                                                                               \
        hsh ^= (uint32_t) (v);                                                                                         \
        hsh *= 16777619u;                                                                                              \
    } while (0)
    NOVA_RT_MIX(w);
    NOVA_RT_MIX(h);
    NOVA_RT_MIX(format);
    NOVA_RT_MIX(type);
    NOVA_RT_MIX(alignment);
    NOVA_RT_MIX(gen_mips);
    NOVA_RT_MIX(nova_tex_quality_salt());

    int bpp = 4;
    if (type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1 || type == GL_UNSIGNED_SHORT_5_6_5)
        bpp = 2;
    else if (format == GL_LUMINANCE_ALPHA && type == GL_UNSIGNED_BYTE) bpp = 2;
    else if (format == GL_LUMINANCE || format == GL_ALPHA || format == GL_LUMINANCE_ALPHA4_NOVA) bpp = 1;
    else if ((format == GL_RGB || format == GL_BGR) && type == GL_UNSIGNED_BYTE) bpp = 3;
    size_t total = (size_t) row_stride_bytes(w, bpp, alignment) * (size_t) h;

    const uint8_t *p = (const uint8_t *) pixels;
    size_t i = 0;
    if (((uintptr_t) p & 3u) == 0) {
        const uint32_t *p32 = (const uint32_t *) p;
        size_t n32 = total >> 2;
        for (size_t k = 0; k < n32; k++) NOVA_RT_MIX(p32[k]);
        i = n32 << 2;
    }
    for (; i < total; i++) NOVA_RT_MIX(p[i]);
#undef NOVA_RT_MIX
    return hsh;
}

static int nova_rt_try_load(uint32_t hash) {
    if (g_tex_cache_dir[0] == 0) return 0;
    nova_rt_sync_init();
    LightLock_Lock(&g_rt_lock);
    nova_rt_build_index();
    int present = hmgeti(g_rt_index, hash) >= 0;
    LightLock_Unlock(&g_rt_lock);
    if (!present) return 0;
    char path[336];
    if (!nova_rt_path(path, sizeof(path), hash)) return 0;
    if (nova_texcache_load_path(path, NULL, NULL)) {
        /* Served from the runtime store — record the disk backing so the LRU
         * layer may evict this slot and lazily reload it from the same file. */
        GLuint bound = active_bound_texture();
        if (bound > 0 && bound < NOVA_MAX_TEXTURES) {
            g.textures[bound].disk_hash = hash;
            g.textures[bound].disk_src = NOVA_TEX_DISK_RT;
        }
        return 1;
    }
    /* Corrupt/truncated entry: delete it and forget it so the normal upload
     * path below re-converts and re-stores a good copy. */
    remove(path);
    LightLock_Lock(&g_rt_lock);
    (void) hmdel(g_rt_index, hash);
    LightLock_Unlock(&g_rt_lock);
    return 0;
}

static void nova_rt_worker(void *arg) {
    (void) arg;
    for (;;) {
        LightEvent_Wait(&g_rt_wake);
        for (;;) {
            LightLock_Lock(&g_rt_lock);
            if (g_rt_q_count == 0) {
                LightLock_Unlock(&g_rt_lock);
                break;
            }
            NovaRtJob job = g_rt_queue[g_rt_q_head];
            g_rt_q_head = (g_rt_q_head + 1) % NOVA_RT_QUEUE_CAP;
            g_rt_q_count--;
            LightLock_Unlock(&g_rt_lock);

            int wrote_ok = 0;
            FILE *f = fopen(job.path, "wb");
            if (f) {
                setvbuf(f, NULL, _IOFBF, 64 * 1024);
                size_t wrote = fwrite(job.blob, 1, job.size, f);
                fclose(f);
                if (wrote != job.size) remove(job.path); /* no truncated cache entries */
                else wrote_ok = 1;
            }
            free(job.blob);

            LightLock_Lock(&g_rt_lock);
            g_rt_bytes_inflight -= job.size;
            /* Failed write: the entry was optimistically marked present at
             * enqueue time — un-mark it, or nova_rt_store_committed() green-
             * lights evicting a texture whose backing file does not exist
             * (= texture lost until the game happens to re-upload it). */
            if (!wrote_ok) (void) hmdel(g_rt_index, job.hash);
            LightLock_Unlock(&g_rt_lock);
            if (!wrote_ok) {
                static int s_wfail_logged = 0;
                if (s_wfail_logged < 8) {
                    printf("[NOVA] rt-cache: SD write FAILED for %s\n", job.path);
                    s_wfail_logged++;
                }
            }
        }
    }
}

static void nova_rt_ensure_worker(void) {
    if (g_rt_thread_tried) return;
    g_rt_thread_tried = 1;
    char dir[300];
    snprintf(dir, sizeof(dir), "%s/rt", g_tex_cache_dir);
    nova_mkdir_p(dir);
    /* Core 2 exists on New3DS only (and needs the exheader flag). Core 1 is
     * deliberately NOT in the cascade: the syscore admits a single app
     * thread and the host reserves it for the audio mixer. Fallback is
     * "same core as GL, low priority". */
    static const int cores[] = { 2, -2 };
    for (size_t i = 0; i < sizeof(cores) / sizeof(cores[0]) && g_rt_thread == NULL; i++)
        g_rt_thread = threadCreate(nova_rt_worker, NULL, 16 * 1024, 0x38, cores[i], true);
    if (g_rt_thread == NULL)
        printf("[NOVA] rt-cache: worker thread creation failed on every core\n");
}

static void nova_rt_enqueue_store(TexSlot *slot, uint32_t hash) {
    if (g_tex_cache_dir[0] == 0 || !slot->allocated || slot->tex.data == NULL) return;
    if (slot->is_cube || slot->is_vram) return;

    uint32_t mips = slot->has_mipmap ? (uint32_t) slot->tex.maxLevel + 1u : 1u;
    if (mips > 8) return;
    size_t total = nova_texcache_total_size(slot->pot_w, slot->pot_h, slot->fmt, mips);
    if (total == 0 || total > NOVA_RT_MAX_STORE_BYTES) return;

    nova_rt_sync_init();
    LightLock_Lock(&g_rt_lock);
    nova_rt_build_index();
    int give_up = hmgeti(g_rt_index, hash) >= 0 /* already stored (maybe by another slot) */
                  || g_rt_q_count >= NOVA_RT_QUEUE_CAP
                  || g_rt_bytes_inflight + (uint32_t) total > NOVA_RT_MAX_INFLIGHT_BYTES;
    LightLock_Unlock(&g_rt_lock);
    if (give_up) return;

    size_t blob_size = sizeof(NovaTexCacheHeader) + total;
    uint8_t *blob = (uint8_t *) malloc(blob_size);
    if (!blob) return;

    NovaTexCacheHeader hdr = {
        .magic = NOVA_TEXCACHE_MAGIC,
        .version = NOVA_TEXCACHE_VERSION,
        .fmt = (uint32_t) slot->fmt,
        .pot_w = (uint32_t) slot->pot_w,
        .pot_h = (uint32_t) slot->pot_h,
        .tgt_w = (uint32_t) slot->width,
        .tgt_h = (uint32_t) slot->height,
        .orig_w = (uint32_t) slot->orig_width,
        .orig_h = (uint32_t) slot->orig_height,
        .data_size = (uint32_t) total,
        .mip_levels = mips,
    };
    memcpy(blob, &hdr, sizeof(hdr));
    memcpy(blob + sizeof(hdr), slot->tex.data, total);

    NovaRtJob job;
    if (!nova_rt_path(job.path, sizeof(job.path), hash)) {
        free(blob);
        return;
    }
    job.blob = blob;
    job.size = (uint32_t) blob_size;
    job.hash = hash;

    LightLock_Lock(&g_rt_lock);
    int tail = (g_rt_q_head + g_rt_q_count) % NOVA_RT_QUEUE_CAP;
    g_rt_queue[tail] = job;
    g_rt_q_count++;
    g_rt_bytes_inflight += job.size;
    /* Mark present immediately: suppresses duplicate stores of the same
     * content from other slots while the write is still in the queue. */
    hmput(g_rt_index, hash, 1);
    LightLock_Unlock(&g_rt_lock);

    nova_rt_ensure_worker();
    LightEvent_Signal(&g_rt_wake);
}

/* ===[ LRU texture residency: evict / spill / lazy restore ]=================
 * Driven by nova_mem_tick (mem.c). A texture is EVICTABLE when a byte-exact
 * copy of its current storage sits on SD (disk_src/disk_hash) — either the
 * offline .nsw bake, the runtime content store, or a RAM_SAVING spill.
 * Eviction frees the C3D storage (deferred, via the tex GC) and marks the
 * slot; the next draw that samples it triggers a lazy reload through
 * nova_tex_ensure_resident (same mid-frame-safe loader OSG cache loads use).
 */

unsigned int nova_stat_tex_evictions = 0;
unsigned int nova_stat_tex_restores = 0;
unsigned int nova_stat_tex_restore_fails = 0;
unsigned int nova_stat_tex_spills = 0;

unsigned int nova_tex_slot_bytes(const TexSlot *slot) {
    if (!slot->allocated) return 0;
    uint32_t mips = slot->has_mipmap ? (uint32_t) slot->tex.maxLevel + 1u : 1u;
    unsigned int total = (unsigned int) nova_texcache_total_size(slot->pot_w, slot->pot_h, slot->fmt, mips);
    if (slot->is_cube) total *= 6;
    return total;
}

/* An rt-namespace entry is only trustworthy for eviction once the async SD
 * write has actually landed (the index marks entries at ENQUEUE time). */
static int nova_rt_store_committed(uint32_t hash) {
    if (g_tex_cache_dir[0] == 0) return 0;
    nova_rt_sync_init();
    LightLock_Lock(&g_rt_lock);
    nova_rt_build_index();
    int ok = hmgeti(g_rt_index, hash) >= 0 && g_rt_bytes_inflight == 0;
    LightLock_Unlock(&g_rt_lock);
    return ok;
}

static int nova_tex_is_fbo_attachment(GLuint id) {
    for (int f = 0; f < NOVA_MAX_FBOS; f++)
        if (g.fbos[f].in_use && g.fbos[f].color_tex_id == id) return 1;
    return 0;
}

static int nova_tex_evictable(GLuint id, const TexSlot *slot, uint32_t min_age) {
    if (!slot->in_use || !slot->allocated || slot->evicted) return 0;
    if (slot->disk_src == NOVA_TEX_DISK_NONE) return 0;
    if (slot->is_cube || slot->rt_volatile || slot->nsw_pending) return 0;
    if (slot->written_pending_split) return 0; /* GPU may still be writing it */
    if (id == g.app_screen_tex_id) return 0;
    if ((uint32_t) g.frame_index - slot->last_used_frame < min_age) return 0;
    /* Bound to an ACTIVE unit -> it will be sampled again next draw; evicting
     * it would just round-trip through the SD card. */
    for (int u = 0; u < 3; u++)
        if (g.bound_texture[u] == id && g.texture_2d_enabled_unit[u]) return 0;
    if (nova_tex_is_fbo_attachment(id)) return 0;
    /* Spilled entries: only once the async write is safely on disk. */
    if (slot->disk_src == NOVA_TEX_DISK_RT && !nova_rt_store_committed(slot->disk_hash)) return 0;
    return 1;
}

/* Paranoia gate before an eviction is allowed to free storage: the backing
 * .nsw must actually exist and carry a valid header. Trusting the in-memory
 * index alone is not enough (failed SD writes, a wiped cache dir, another
 * process). On failure the slot's disk backing is cleared so it is never
 * picked again — an un-evictable texture beats a lost one. */
static int nova_tex_disk_verify(TexSlot *slot) {
    char path[336];
    int have_path = (slot->disk_src == NOVA_TEX_DISK_OFFLINE)
                        ? nova_tex_cache_path(path, sizeof(path), slot->disk_hash)
                        : nova_rt_path(path, sizeof(path), slot->disk_hash);
    if (have_path) {
        FILE *f = fopen(path, "rb");
        if (f) {
            NovaTexCacheHeader hdr;
            size_t got = fread(&hdr, sizeof(hdr), 1, f);
            fclose(f);
            if (got == 1 && hdr.magic == NOVA_TEXCACHE_MAGIC &&
                hdr.version == NOVA_TEXCACHE_VERSION)
                return 1;
        }
    }
    if (slot->disk_src == NOVA_TEX_DISK_RT) {
        nova_rt_sync_init();
        LightLock_Lock(&g_rt_lock);
        (void) hmdel(g_rt_index, slot->disk_hash);
        LightLock_Unlock(&g_rt_lock);
    }
    slot->disk_src = NOVA_TEX_DISK_NONE;
    slot->disk_hash = 0;
    static int s_verify_logged = 0;
    if (s_verify_logged < 8) {
        printf("[NOVA] LRU: backing .nsw missing/corrupt for tex %d — kept resident\n",
               (int) (slot - g.textures));
        s_verify_logged++;
    }
    return 0;
}

unsigned int nova_tex_evict_slot(GLuint id) {
    TexSlot *slot = &g.textures[id];
    unsigned int bytes = nova_tex_slot_bytes(slot);
    /* Belt-and-suspenders: candidates exclude FBO attachments, but orphan any
     * render target wrapping this storage anyway before it goes away. */
    nova_fbo_orphan_texture_targets(id);
    nova_tex_gc_push(&slot->tex); /* deferred — this frame's draws may read it */
    nova_invalidate_tex_bind(id);
    slot->allocated = 0;
    slot->is_vram = 0;
    slot->evicted = 1;
    slot->restore_next_try = 0;
    nova_stat_tex_evictions++;
    return bytes;
}

unsigned int nova_tex_evict_pass(unsigned int want_bytes, uint32_t min_age_frames) {
    unsigned int freed = 0;
    if (want_bytes == 0xFFFFFFFFu) {
        /* Trim-everything mode (novaMemReclaim): single linear sweep. */
        for (GLuint i = 1; i < NOVA_MAX_TEXTURES; i++) {
            if (nova_tex_evictable(i, &g.textures[i], min_age_frames) &&
                nova_tex_disk_verify(&g.textures[i]))
                freed += nova_tex_evict_slot(i);
        }
        return freed;
    }
    /* Budget mode: repeatedly evict the LEAST recently used candidate until
     * enough bytes are queued for release. O(slots * evictions) with a very
     * cheap inner check — per-frame ticks evict at most a handful. */
    while (freed < want_bytes) {
        GLuint best = 0;
        uint32_t best_age = 0;
        for (GLuint i = 1; i < NOVA_MAX_TEXTURES; i++) {
            TexSlot *slot = &g.textures[i];
            if (!nova_tex_evictable(i, slot, min_age_frames)) continue;
            uint32_t age = (uint32_t) g.frame_index - slot->last_used_frame;
            if (age > best_age || best == 0) {
                best_age = age;
                best = i;
            }
        }
        if (!best) break;
        /* Verify the backing file NOW, not at restore time. A failed verify
         * un-marks the slot (it just won't be a candidate on the next lap). */
        if (!nova_tex_disk_verify(&g.textures[best]))
            continue;
        freed += nova_tex_evict_slot(best);
    }
#if !(defined(NOVAGL_NO_DEBUG) && NOVAGL_NO_DEBUG)
    if (freed) {
        static int s_last_log_frame = -1000000;
        if (g.frame_index - s_last_log_frame >= 60) {
            printf("[NOVA] LRU evict: %u KB released (linearFree=%u KB)\n",
                   freed / 1024, (unsigned) linearSpaceFree() / 1024);
            s_last_log_frame = g.frame_index;
        }
    }
#endif
    return freed;
}

/* FNV-1a over the FINAL swizzled payload (spill hash). Word-at-a-time; for
 * payloads over 256KB every 4th word is sampled (plus dims/fmt/size in the
 * seed) to keep a spill scan under ~1ms on the 268MHz ARM11. */
static uint32_t nova_tex_payload_hash(const TexSlot *slot, size_t total) {
    uint32_t hsh = 2166136261u;
#define NOVA_SPILL_MIX(v) do { hsh ^= (uint32_t) (v); hsh *= 16777619u; } while (0)
    NOVA_SPILL_MIX(slot->pot_w);
    NOVA_SPILL_MIX(slot->pot_h);
    NOVA_SPILL_MIX(slot->fmt);
    NOVA_SPILL_MIX((uint32_t) total);
    const uint32_t *p32 = (const uint32_t *) slot->tex.data;
    size_t n32 = total >> 2; /* C3D_Tex data is always >=8-byte aligned */
    size_t step = total > 256 * 1024 ? 4 : 1;
    for (size_t k = 0; k < n32; k += step) NOVA_SPILL_MIX(p32[k]);
#undef NOVA_SPILL_MIX
    /* 0 is the "no hash" sentinel elsewhere — remap. */
    return hsh ? hsh : 0x9E3779B9u;
}

void nova_tex_spill_pass(uint32_t min_age_frames, int max_spills) {
    if (g_tex_cache_dir[0] == 0) return;
    for (GLuint i = 1; i < NOVA_MAX_TEXTURES && max_spills > 0; i++) {
        TexSlot *slot = &g.textures[i];
        if (!slot->in_use || !slot->allocated || slot->evicted) continue;
        if (slot->disk_src != NOVA_TEX_DISK_NONE) continue; /* already backed */
        if (slot->is_cube || slot->is_vram || slot->rt_volatile) continue;
        if (slot->written_pending_split) continue;
        if (i == g.app_screen_tex_id) continue;
        if ((uint32_t) g.frame_index - slot->last_used_frame < min_age_frames) continue;
        if (nova_tex_is_fbo_attachment(i)) continue;

        uint32_t mips = slot->has_mipmap ? (uint32_t) slot->tex.maxLevel + 1u : 1u;
        if (mips > 8) continue;
        /* A PARTIALLY-uploaded manual mip chain must not be spilled: the .nsw
         * loader marks every stored level as defined on restore, which would
         * lift the LOD clamp into the never-uploaded (garbage) levels. */
        if (slot->has_mipmap && slot->mip_uploaded_mask &&
            slot->mip_uploaded_mask != (uint16_t) ((1u << mips) - 1u))
            continue;
        size_t total = nova_texcache_total_size(slot->pot_w, slot->pot_h, slot->fmt, mips);
        if (total == 0 || total > NOVA_RT_MAX_STORE_BYTES) continue;

        uint32_t hsh = nova_tex_payload_hash(slot, total);
        nova_rt_enqueue_store(slot, hsh); /* dedups + backpressure internally */
        slot->disk_hash = hsh;
        slot->disk_src = NOVA_TEX_DISK_RT; /* evictable once the write commits */
        nova_stat_tex_spills++;
        max_spills--;
    }
}

/* 8x8 opaque-white fallback bound whenever a draw samples a texture whose
 * storage is not resident (failed LRU restore, upload OOM). Without it the
 * TEV unit keeps whatever was bound LAST — the "one texture smeared across
 * the whole world" artifact. White modulate = untextured-but-lit geometry,
 * NovaGL's long-standing OOM appearance, and it makes the failure obvious
 * in screenshots instead of confusing. Lazy 512B linear alloc. */
C3D_Tex *nova_missing_texture(void) {
    static C3D_Tex s_missing;
    static int s_state = 0; /* 0 = not tried, 1 = ready, -1 = failed */
    if (s_state == 0) {
        if (C3D_TexInit(&s_missing, 8, 8, GPU_RGB565)) {
            memset(s_missing.data, 0xFF, 8 * 8 * 2);
            C3D_TexSetFilter(&s_missing, GPU_NEAREST, GPU_NEAREST);
            C3D_TexSetWrap(&s_missing, GPU_REPEAT, GPU_REPEAT);
            C3D_TexFlush(&s_missing);
            s_state = 1;
        } else {
            s_state = -1;
        }
    }
    return s_state == 1 ? &s_missing : NULL;
}

int nova_tex_ensure_resident(GLuint id) {
    if (id == 0 || id >= NOVA_MAX_TEXTURES) return 0;
    TexSlot *slot = &g.textures[id];
    if (!slot->evicted) return slot->allocated;
    if (slot->disk_src == NOVA_TEX_DISK_NONE) {
        /* Should be unreachable (eviction requires a disk copy) — unmark so
         * we don't spin on it. */
        slot->evicted = 0;
        return 0;
    }
    if (slot->restore_next_try != 0 && (uint32_t) g.frame_index < slot->restore_next_try)
        return 0; /* recent failure — back off, retry in a few frames */

    char path[336];
    int have_path = (slot->disk_src == NOVA_TEX_DISK_OFFLINE)
                        ? nova_tex_cache_path(path, sizeof(path), slot->disk_hash)
                        : nova_rt_path(path, sizeof(path), slot->disk_hash);
    int ok = have_path && nova_texcache_load_into(id, path, NULL, NULL);
    if (ok) {
        slot->evicted = 0;
        slot->restore_next_try = 0;
        slot->last_used_frame = (uint32_t) g.frame_index;
        nova_stat_tex_restores++;
        return 1;
    }
    nova_stat_tex_restore_fails++;
    /* Distinguish "file gone/corrupt" (give up now — retrying forever just
     * smears frames) from "transient memory pressure" (retry soon; the GC
     * frees more every swap). Eviction verifies the file up front, so the
     * gone case should be rare — but an SD pulled mid-session is real. */
    {
        FILE *probe = have_path ? fopen(path, "rb") : NULL;
        if (!probe) {
            slot->disk_src = NOVA_TEX_DISK_NONE;
            slot->disk_hash = 0;
            static int s_lost_logged = 0;
            if (s_lost_logged < 8) {
                printf("[NOVA] LRU restore: backing file lost for tex %u — texture unavailable\n", id);
                s_lost_logged++;
            }
        } else {
            fclose(probe);
        }
    }
    slot->restore_next_try = (uint32_t) g.frame_index + 16;
    return 0;
}

static inline GLuint active_bound_texture(void) {
    return g.bound_texture[g.active_texture_unit];
}

/* glCompressedTexImage2D serves/stores the rt cache keyed on the COMPRESSED
 * payload (tiny + fast to hash). When it re-enters glTexImage2D with the
 * decoded RGBA it sets this so the decoded-pixel path doesn't ALSO hash the
 * multi-MB buffer and store a duplicate entry under a second key. */
static int s_rt_suppress = 0;

/* FNV-1a over a compressed upload's identity: dims + internalformat + the
 * compressed bytes. A 256x256 PVRTC4 blob is 32KB — hashing it costs ~2% of
 * the decode it lets us skip. */
static uint32_t nova_rt_cmpr_hash(int w, int h, GLenum internalformat,
                                  const void *data, int size) {
    uint32_t hsh = 2166136261u;
#define NOVA_CMPR_MIX(v) do { hsh ^= (uint32_t) (v); hsh *= 16777619u; } while (0)
    NOVA_CMPR_MIX(0x434D5052u); /* 'CMPR' — domain tag vs the pixel hashes */
    NOVA_CMPR_MIX(w);
    NOVA_CMPR_MIX(h);
    NOVA_CMPR_MIX(internalformat);
    NOVA_CMPR_MIX(size);
    NOVA_CMPR_MIX(nova_tex_quality_salt()); /* see nova_tex_quality_salt */
    const uint8_t *p = (const uint8_t *) data;
    size_t i = 0;
    if (((uintptr_t) p & 3u) == 0) {
        const uint32_t *p32 = (const uint32_t *) p;
        size_t n32 = (size_t) size >> 2;
        for (size_t k = 0; k < n32; k++) NOVA_CMPR_MIX(p32[k]);
        i = n32 << 2;
    }
    for (; i < (size_t) size; i++) NOVA_CMPR_MIX(p[i]);
#undef NOVA_CMPR_MIX
    return hsh ? hsh : 0x9E3779B9u;
}

/* Shared head/tail of the CPU-decoded compressed paths (PVRTC/S3TC).
 * try: probe the rt store under the compressed hash — a hit skips the whole
 *      decode + downscale + demote + swizzle pipeline AND its transient
 *      multi-MB RGBA buffers (BC2 loads levels through exactly this path).
 * note: after a successful decode+upload, store the FINAL payload under the
 *      compressed hash so every later load takes the fast lane. */
static uint32_t nova_rt_cmpr_try(int width, int height, GLenum internalformat,
                                 const void *data, int imageSize, int *served) {
    *served = 0;
#ifndef NOVAGL_NO_RT_TEXCACHE
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return 0;
    TexSlot *slot = &g.textures[bound];
    if (data == NULL || slot->rt_volatile || g_tex_cache_dir[0] == 0) return 0;
    uint32_t hash = nova_rt_cmpr_hash(width, height, internalformat, data, imageSize);
    if (slot->rt_last_hash != 0 && slot->rt_last_hash != hash) {
        slot->rt_volatile = 1; /* video-ish: re-defined with different bytes */
        slot->rt_last_hash = 0;
        return 0;
    }
    slot->rt_last_hash = hash;
    if (nova_rt_try_load(hash)) {
        *served = 1;
        return hash;
    }
    return hash;
#else
    (void) width; (void) height; (void) internalformat; (void) data; (void) imageSize;
    return 0;
#endif
}

static void nova_rt_cmpr_note_stored(uint32_t hash) {
#ifndef NOVAGL_NO_RT_TEXCACHE
    if (hash == 0) return;
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[bound];
    if (!slot->allocated || slot->is_vram || slot->is_cube) return;
    nova_rt_enqueue_store(slot, hash);
    slot->disk_hash = hash;
    slot->disk_src = NOVA_TEX_DISK_RT;
#else
    (void) hash;
#endif
}

static int row_stride_bytes(int width, int bytes_per_pixel, int alignment) {
    int row = width * bytes_per_pixel;
    int align = alignment > 0 ? alignment : 1;
    int mask = align - 1;
    return (row + mask) & ~mask;
}

static inline int morton_offset_local(int x, int y, int pot_w, int pot_h) {
    int fy = pot_h - 1 - y;
    int tile_offset = ((fy >> 3) * (pot_w >> 3) + (x >> 3)) * 64;
    return tile_offset + (int) morton_interleave((uint32_t) (x & 7), (uint32_t) (fy & 7));
}

static void apply_slot_params_to_tex(C3D_Tex *tex, const TexSlot *slot) {
    GPU_TEXTURE_FILTER_PARAM mag = (slot->mag_filter == GL_LINEAR) ? GPU_LINEAR : GPU_NEAREST;

    // Decode the GL minification filter into separate per-level and inter-level
    // (mipmap) filters. If the texture doesn't actually have mip levels we MUST
    // pin the inter-level filter to NEAREST and clamp LOD to 0, otherwise
    // PICA200 happily samples beyond level 0 into uninitialised memory and
    // renders garbage tiled patterns.
    GPU_TEXTURE_FILTER_PARAM min_f;
    GPU_TEXTURE_FILTER_PARAM mip_f;
    int wants_mips = (slot->min_filter == GL_NEAREST_MIPMAP_NEAREST ||
                      slot->min_filter == GL_NEAREST_MIPMAP_LINEAR ||
                      slot->min_filter == GL_LINEAR_MIPMAP_NEAREST ||
                      slot->min_filter == GL_LINEAR_MIPMAP_LINEAR);
    int linear_within = (slot->min_filter == GL_LINEAR ||
                         slot->min_filter == GL_LINEAR_MIPMAP_NEAREST ||
                         slot->min_filter == GL_LINEAR_MIPMAP_LINEAR);
    int linear_between = (slot->min_filter == GL_NEAREST_MIPMAP_LINEAR ||
                          slot->min_filter == GL_LINEAR_MIPMAP_LINEAR);

    min_f = linear_within ? GPU_LINEAR : GPU_NEAREST;
    if (wants_mips && slot->has_mipmap) {
        mip_f = linear_between ? GPU_LINEAR : GPU_NEAREST;
    } else {
        // No mips available — force NEAREST mip filter and clamp LOD to 0
        // below so PICA can't reach beyond level 0.
        mip_f = GPU_NEAREST;
    }

    C3D_TexSetFilter(tex, mag, min_f);
    C3D_TexSetFilterMipmap(tex, mip_f);

    // Cap LOD so PICA never samples a non-existent level. The hard ceiling is
    // the texture's PHYSICAL pyramid depth — tex->maxLevel, which
    // C3D_TexInitMipmap derived from the POT dimensions (0 for 8x8, 1 for
    // 16x16, ... 7 for 1024). Telling PICA a larger maxLevel makes it sample
    // uninitialised memory past the real pyramid => garbage at distance. On
    // top of that physical ceiling we honour a tighter caller-supplied
    // GL_TEXTURE_MAX_LEVEL, but never a looser one.
    int real_max = slot->has_mipmap ? (int) tex->maxLevel : 0;
    int max_lod = real_max;
    /* A NON-mipmapping min filter (GL_NEAREST / GL_LINEAR) must sample level 0
     * and nothing else. PICA still derives a LOD from the texture-coordinate
     * derivatives and clamps it with MAX_LOD, so leaving MAX_LOD at the pyramid
     * depth let a mipmapped texture keep dropping to smaller levels at distance
     * even though the app had explicitly turned mipmapping off — over-blurred
     * surfaces with no way to disable them. The DMP CTR driver pins MAX_LOD to 0
     * for exactly these two filters (texmanager.c tx_validate2DTextureWUnit). */
    if (!wants_mips) max_lod = 0;
    if (slot->has_mipmap && slot->max_level >= 0 && slot->max_level < max_lod)
        max_lod = slot->max_level;
    /* Manual mip chains (glTexImage2D level>0) may still be mid-upload: clamp
     * to the highest CONTIGUOUS defined level so an un-uploaded level is never
     * sampled (same rule as the DMP driver's numLevels-1). mask==0 = legacy
     * path that didn't track uploads — trust the physical pyramid as before. */
    if (slot->has_mipmap && slot->mip_uploaded_mask) {
        int defined = 0;
        while (slot->mip_uploaded_mask & (1u << (defined + 1))) defined++;
        if (defined < max_lod) max_lod = defined;
    }
    if (max_lod < 0) max_lod = 0;
    if (max_lod > 7) max_lod = 7;
    /* GL_TEXTURE_MIN_LOD -> the PICA MIN_LOD field; the DMP driver feeds it the
     * same way (texmanager.c r_MIN_LOD_n, clamped at 0). Never above max_lod, or
     * the hardware would be told to sample a range that does not exist. */
    int min_lod = slot->min_lod > 0 ? slot->min_lod : 0;
    if (min_lod > max_lod) min_lod = max_lod;
    C3D_TexSetLodBias(tex, slot->lod_bias);
    // tex->lodParam: bits  0..7 = bias, 16..19 = maxLevel, 24..27 = minLevel.
    // citro3d has no public setter for max/min level on a non-mipmap-init'd
    // texture, so patch the field directly.
    tex->lodParam = (tex->lodParam & ~((0xFu << 16) | (0xFu << 24)))
                  | ((u32)(max_lod & 0xF) << 16)
                  | ((u32)(min_lod & 0xF) << 24);

    /* PICA has a REAL clamp-to-border address mode (TX_ADM_CLBD in the DMP
     * driver == GPU_CLAMP_TO_BORDER) plus a per-unit border-colour register that
     * citro3d emits from tex->border on every bind. Collapsing
     * GL_CLAMP_TO_BORDER onto CLAMP_TO_EDGE smeared the edge texel outwards
     * instead of showing the border colour — visible on atlas sprites and
     * projected/decal textures that rely on a transparent border to fade out.
     * GL_CLAMP (the legacy ES1 spelling) stays on CLAMP_TO_EDGE: with a single
     * texel border that is what GL itself degrades it to. */
    GPU_TEXTURE_WRAP_PARAM ws = (slot->wrap_s == GL_CLAMP_TO_BORDER) ? GPU_CLAMP_TO_BORDER
                                : (slot->wrap_s == GL_CLAMP_TO_EDGE || slot->wrap_s == GL_CLAMP) ? GPU_CLAMP_TO_EDGE
                                : (slot->wrap_s == GL_MIRRORED_REPEAT) ? GPU_MIRRORED_REPEAT : GPU_REPEAT;
    GPU_TEXTURE_WRAP_PARAM wt = (slot->wrap_t == GL_CLAMP_TO_BORDER) ? GPU_CLAMP_TO_BORDER
                                : (slot->wrap_t == GL_CLAMP_TO_EDGE || slot->wrap_t == GL_CLAMP) ? GPU_CLAMP_TO_EDGE
                                : (slot->wrap_t == GL_MIRRORED_REPEAT) ? GPU_MIRRORED_REPEAT : GPU_REPEAT;
    C3D_TexSetWrap(tex, ws, wt);

    /* GL_TEXTURE_BORDER_COLOR -> 0xAABBGGRR, same packing the DMP driver uses
     * for r_BORDER_n. */
    tex->border = ((u32) (clampf(slot->border_color[0], 0.0f, 1.0f) * 255.0f + 0.5f))
                | ((u32) (clampf(slot->border_color[1], 0.0f, 1.0f) * 255.0f + 0.5f) << 8)
                | ((u32) (clampf(slot->border_color[2], 0.0f, 1.0f) * 255.0f + 0.5f) << 16)
                | ((u32) (clampf(slot->border_color[3], 0.0f, 1.0f) * 255.0f + 0.5f) << 24);
}

/* ── Deferred texture deletion (orphaning) ────────────────────────────────
 *
 * NovaGL records draw commands all frame; the GPU executes them at
 * C3D_FrameEnd. Freeing or overwriting a texture's storage mid-frame
 * therefore corrupts any QUEUED draw that still references it. fast3d hits
 * this constantly: its LRU texture cache evicts and re-uploads texture ids
 * mid-frame while a level streams in — the "textures randomly swap to other
 * textures while moving" bug in PD. Desktop GL drivers orphan storage
 * internally; we do the same: old storage goes into this GC and is only
 * C3D_TexDelete'd once the frame that referenced it has fully executed
 * (novaSwapBuffers collects after C3D_FrameBegin's SYNCDRAW wait). */
#define NOVA_TEX_GC_SLOTS 128
#define NOVA_FRAME_SLOTS   3   /* max frame_buffers */
/* Orphans are bucketed by the frame slot that created them. A bucket is only
 * freed K (= frame_buffers) frames later, once the GPU has finished the frame
 * that referenced it — see novaSwapBuffers. (Single-buffer K=1 is the old
 * 1-frame deferral, safe because SYNCDRAW makes FrameBegin block.) */
static C3D_Tex s_tex_gc[NOVA_FRAME_SLOTS][NOVA_TEX_GC_SLOTS];
static int     s_tex_gc_count[NOVA_FRAME_SLOTS] = {0, 0, 0};

static void tex_gc_free_slot(int s) {
    for (int i = 0; i < s_tex_gc_count[s]; i++) C3D_TexDelete(&s_tex_gc[s][i]);
    s_tex_gc_count[s] = 0;
}

/* Free the orphans parked in the CURRENT slot. Called at swap AFTER rotating to
 * the next slot, so it reclaims the orphans from K frames ago (GPU done). */
void nova_tex_gc_collect(void) {
    tex_gc_free_slot(g.frame_slot);
}

/* Free every slot — only safe when the GPU is idle (nova_fini after FrameEnd +
 * gspWaitForP3D). */
void nova_tex_gc_collect_all(void) {
    for (int s = 0; s < NOVA_FRAME_SLOTS; s++) tex_gc_free_slot(s);
}

void nova_tex_gc_push(C3D_Tex *tex) {
    int s = g.frame_slot;
    if (s_tex_gc_count[s] >= NOVA_TEX_GC_SLOTS) {
        /* Slot full mid-frame (128 orphans in one frame — mass eviction, e.g.
         * a GUI scene swapping atlases while the resource cache flushes).
         * Retire the in-flight draws so this slot's entries become
         * reclaimable. Was a raw split+gspWaitForP3D — with citro3d's render
         * queue active that wait NEVER wakes (queue owns the P3D callback);
         * observed as the renderTrav park the moment the main menu opened
         * in-world. */
        nova_midframe_drain();
        tex_gc_free_slot(s);
    }
    s_tex_gc[s][s_tex_gc_count[s]++] = *tex;
    memset(tex, 0, sizeof(*tex));
}

static void free_texture_storage(TexSlot *slot) {
    /* Whatever happens next (redefinition, deletion), the on-disk copy no
     * longer describes this slot's storage — drop the eviction backing. */
    slot->disk_src = NOVA_TEX_DISK_NONE;
    slot->disk_hash = 0;
    slot->evicted = 0;
    if (slot->allocated) {
        /* Any FBO render target wrapping this storage would render into the
         * freed buffer — orphan them first (they're re-wired from the new
         * storage on the next glBindFramebuffer / glFramebufferTexture2D). */
        nova_fbo_orphan_texture_targets((GLuint) (slot - g.textures));
        if (slot->is_cube) {
            /* Cube face buffers are referenced by slot->cube (embedded in the
             * slot), so they can't go through the deferred orphan GC, which
             * stores C3D_Tex by value and would dangle when the slot is reused.
             * Cube maps are typically static (loaded once), so deleting now is
             * fine. */
            C3D_TexDelete(&slot->tex);
            memset(&slot->tex, 0, sizeof(slot->tex));
            memset(&slot->cube, 0, sizeof(slot->cube));
        } else {
            nova_tex_gc_push(&slot->tex);
        }
        /* Storage re-created at the same id ⇒ data pointer changes; the
         * TexBind skip-cache must not treat the id as "already bound". */
        nova_invalidate_tex_bind((GLuint) (slot - g.textures));
    }
    /* Clear storage-related state ONLY. The old memset(slot, 0, sizeof)
     * also wiped in_use and the sampler params, so re-defining a bound
     * texture silently "deleted" it: the next glBindTexture saw in_use==0
     * and re-created the slot with default filters/wrap. */
    slot->allocated = 0;
    slot->has_mipmap = 0;
    slot->is_solid_optimized = 0;
    slot->is_vram = 0;
    slot->is_cube = 0;
    slot->face_loaded[0] = slot->face_loaded[1] = slot->face_loaded[2] = 0;
    slot->face_loaded[3] = slot->face_loaded[4] = slot->face_loaded[5] = 0;
    slot->fmt = (GPU_TEXCOLOR) 0;
    slot->pot_w = 0;
    slot->pot_h = 0;
    slot->width = 0;
    slot->height = 0;
    slot->orig_width = 0;
    slot->orig_height = 0;
}

// Re-home a texture slot's storage in VRAM so it can serve as a PICA render
// target color buffer. Stock glTexImage2D allocates linear RAM, which
// C3D_RenderTargetCreateFromTex accepts but the GPU then renders to the wrong
// physical window (sampling reads back garbage — see the rationale on
// novaCreateRenderTextureFBO in framebuffer.c). glFramebufferTexture2D calls
// this the first time a texture is attached as a color buffer. A freshly
// created render-target texture has no meaningful pixels yet (callers pass NULL
// to glTexImage2D), so discarding the old linear storage and zeroing the new
// VRAM buffer is safe. No-op once VRAM-backed.
int nova_texture_make_vram_target(GLuint texture) {
    if (texture == 0 || texture >= NOVA_MAX_TEXTURES) return 0;
    TexSlot *slot = &g.textures[texture];
    if (slot->evicted) nova_tex_ensure_resident(texture); /* LRU reload first */
    if (!slot->in_use || !slot->allocated) return 0;
    if (slot->is_vram) return 1;
    if (slot->pot_w <= 0 || slot->pot_h <= 0) return 0;

    /* Colour attachments get promoted back to RGBA8. A 24-bit colour buffer
     * makes every downstream path that touches render-target memory (the clear
     * packer, glReadPixels' de-swizzle, the copy/blit quads) a special case for
     * a byte per pixel on the handful of surfaces that are render targets. The
     * memory win from RGB8 is in the many ordinary textures, not in these. */
    if (slot->fmt == GPU_RGB8) slot->fmt = GPU_RGBA8;

    C3D_Tex newtex;
    if (!C3D_TexInitVRAM(&newtex, (u16) slot->pot_w, (u16) slot->pot_h, slot->fmt)) {
        /* VRAM exhausted. Fall back to a linear-RAM colour buffer: the PICA
         * programs the colour target as a plain physical address, and the DMP
         * CTR driver likewise never requires an attachment to live in VRAM
         * (fb_attachTexture checks format and storage, not location) — it is
         * just slower.
         *
         * Stock citro3d REFUSES this (C3D_RenderTargetCreateFromTex opens with
         * `if (!addrIsVRAM(tex->data)) return NULL`), which is why this fallback
         * was dead code for so long. The patched citro3d in this tree accepts
         * it. Against an unpatched citro3d nothing silently breaks either:
         * fbo_create_target returns NULL and glFramebufferTexture2D reports
         * GL_OUT_OF_MEMORY, which is the honest answer.
         *
         * Reuse the existing linear storage when it's a flat base-level
         * allocation; re-init flat when it carries mips (targets are
         * single-level). */
        if (slot->has_mipmap || !slot->tex.data) {
            if (!C3D_TexInit(&newtex, (u16) slot->pot_w, (u16) slot->pot_h, slot->fmt)) {
                gl_set_error(GL_OUT_OF_MEMORY);
                return 0;
            }
            C3D_TexDelete(&slot->tex);
            slot->tex = newtex;
        }
        slot->has_mipmap = 0;
        slot->mip_uploaded_mask = 1;
        /* is_vram doubles as "storage is render-target-capable — never re-home
         * it again"; set it for the linear fallback too so repeat attaches
         * don't re-zero the texture every call. */
        slot->is_vram = 1;
        apply_slot_params_to_tex(&slot->tex, slot);
        if (slot->tex.data && slot->tex.size > 0) {
            memset(slot->tex.data, 0, slot->tex.size);
            GSPGPU_FlushDataCache(slot->tex.data, slot->tex.size);
        }
        return 1;
    }
    C3D_TexDelete(&slot->tex);
    slot->tex = newtex;
    slot->is_vram = 1;
    slot->has_mipmap = 0; // VRAM render targets are single-level
    slot->mip_uploaded_mask = 1;
    apply_slot_params_to_tex(&slot->tex, slot);

    if (slot->tex.data && slot->tex.size > 0) {
        memset(slot->tex.data, 0, slot->tex.size);
        GSPGPU_FlushDataCache(slot->tex.data, slot->tex.size);
    }
    return 1;
}

static void init_texture_defaults(TexSlot *slot) {
    slot->min_filter = GL_NEAREST_MIPMAP_LINEAR;
    slot->mag_filter = GL_LINEAR;
    slot->wrap_s = GL_REPEAT;
    slot->wrap_t = GL_REPEAT;
    slot->generate_mipmap = 0;
    slot->max_level = -1; // -1 = unset (no cap)
    slot->has_mipmap = 0;
    slot->mip_uploaded_mask = 0;
    slot->lod_bias = 0.0f;
}

/* Used only by the opt-in NOVAGL_SOLID_TEX_OPT path; tagged unused so the
 * default (spec-correct) build doesn't warn. */
__attribute__((unused))
static int is_texture_solid(const void *pixels, int width, int height, GLenum format, GLenum type, int alignment) {
    if (!pixels || width <= 0 || height <= 0) return 0;

    int bpp = 4;
    if (type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1 || type == GL_UNSIGNED_SHORT_5_6_5)
        bpp = 2;
    else if (format == GL_LUMINANCE_ALPHA && type == GL_UNSIGNED_BYTE) bpp = 2;
    else if (format == GL_LUMINANCE || format == GL_ALPHA || format == GL_LUMINANCE_ALPHA4_NOVA) bpp = 1;
    else if ((format == GL_RGB || format == GL_BGR) && type == GL_UNSIGNED_BYTE) bpp = 3;

    int stride = row_stride_bytes(width, bpp, alignment);

    // БЫСТРЫЙ ПУТЬ: Если данные лежат плотно (без паддинга), читаем целыми массивами
    if (bpp == 4 && stride == width * 4) {
        const uint32_t *p32 = (const uint32_t *) pixels;
        uint32_t first = p32[0];
        int total = width * height;
        for (int i = 1; i < total; i++) {
            if (p32[i] != first) return 0; // Нашли другой пиксель - отмена
        }
        return 1; // Текстура сплошная!
    } else if (bpp == 2 && stride == width * 2) {
        const uint16_t *p16 = (const uint16_t *) pixels;
        uint16_t first = p16[0];
        int total = width * height;
        for (int i = 1; i < total; i++) {
            if (p16[i] != first) return 0;
        }
        return 1;
    } else if (bpp == 1 && stride == width) {
        const uint8_t *p8 = (const uint8_t *) pixels;
        uint8_t first = p8[0];
        int total = width * height;
        for (int i = 1; i < total; i++) {
            if (p8[i] != first) return 0;
        }
        return 1;
    }

    // МЕДЛЕННЫЙ ПУТЬ: Только для экзотических 24-битных RGB текстур или если есть паддинг
    const uint8_t *p8 = (const uint8_t *) pixels;
    uint8_t first_px[4] = {0};
    memcpy(first_px, p8, bpp);

    for (int y = 0; y < height; y++) {
        const uint8_t *row = p8 + y * stride;
        int start_x = (y == 0) ? 1 : 0;
        for (int x = start_x; x < width; x++) {
            const uint8_t *px = row + x * bpp;
            if (px[0] != first_px[0]) return 0;
            if (bpp > 1 && px[1] != first_px[1]) return 0;
            if (bpp > 2 && px[2] != first_px[2]) return 0;
            if (bpp > 3 && px[3] != first_px[3]) return 0;
        }
    }
    return 1;
}

static void upload_solid_texture(C3D_Tex *tex, GPU_TEXCOLOR fmt, const GLvoid *pixels, GLenum format, GLenum type) {
    const uint8_t *px = (const uint8_t *) pixels; // Only 1st px
    int num_pixels = tex->width * tex->height;

    if (fmt == GPU_RGBA8) {
        uint32_t out_pixel = 0;
        if (format == GL_RGB) {
            out_pixel = ((uint32_t) px[0] << 24) | ((uint32_t) px[1] << 16) | ((uint32_t) px[2] << 8) | 0xFFu;
        } else if (format == GL_BGR) {
            out_pixel = ((uint32_t) px[2] << 24) | ((uint32_t) px[1] << 16) | ((uint32_t) px[0] << 8) | 0xFFu;
        } else if (format == GL_BGRA) {
            // BGRA byte order -> swap R/B into the GPU's RGBA8 packing
            out_pixel = ((uint32_t) px[2] << 24) | ((uint32_t) px[1] << 16) | ((uint32_t) px[0] << 8) | (uint32_t) px[3];
        } else {
            out_pixel = ((uint32_t) px[0] << 24) | ((uint32_t) px[1] << 16) | ((uint32_t) px[2] << 8) | (uint32_t) px[
                            3];
        }
        uint32_t *dst = (uint32_t *) tex->data;
        for (int i = 0; i < num_pixels; i++) dst[i] = out_pixel;
    } else if (fmt == GPU_RGB8) {
        /* 3 bytes per texel, PICA order B,G,R. Without this branch an RGB8
         * solid-colour stub fell into the 8-bit memset below and filled all
         * three channels with the red byte. */
        uint8_t r, g_c, b;
        if (format == GL_BGR || format == GL_BGRA) { b = px[0]; g_c = px[1]; r = px[2]; }
        else                                       { r = px[0]; g_c = px[1]; b = px[2]; }
        uint8_t *dst = (uint8_t *) tex->data;
        for (int i = 0; i < num_pixels; i++) {
            dst[i * 3 + 0] = b; dst[i * 3 + 1] = g_c; dst[i * 3 + 2] = r;
        }
    } else if (gpu_texfmt_bpp(fmt) == 2) {
        uint16_t val;
        if (fmt == GPU_LA8 && format == GL_ALPHA) {
            /* Alpha-only source: 1 byte/texel, L forced opaque. */
            val = 0xFF00u | px[0];
        } else if (fmt == GPU_LA8) {
            /* [L,A] source bytes -> PICA (L<<8)|A (see upload_page_16bit). */
            val = ((uint16_t) px[0] << 8) | px[1];
        } else {
            memcpy(&val, px, sizeof(uint16_t)); /* packed short, layouts match */
        }
        uint16_t *dst = (uint16_t *) tex->data;
        for (int i = 0; i < num_pixels; i++) dst[i] = val;
    } else {
        uint8_t val = px[0];
        memset(tex->data, val, num_pixels);
    }
    C3D_TexFlush(tex);
}

/* ===[ Texture RAM saver ]=== (see NovaGL.h for the contract) */
void novaSetTextureRamSaver(int min_dimension) {
    g.tex_ram_saver_min_dim = min_dimension > 0 ? min_dimension : 0;
}

/* ===[ Texture size cap ]=== (see NovaGL.h). Downscales anything larger at
 * upload; 0 restores the hardware limit (1024). */
void novaSetTextureMaxSize(int max_dimension) {
    if (max_dimension > 0 && max_dimension < 8) max_dimension = 8;
    if (max_dimension > 1024) max_dimension = 1024;
    g.tex_max_size = max_dimension;
}

/* ===[ Global upload downscale ]=== (see NovaGL.h). */
void novaSetTexDownscale(float factor) {
    if (!(factor > 1.0f)) factor = 0.0f; /* <=1 or NaN disables */
    if (factor > 8.0f) factor = 8.0f;
    g.tex_downscale = factor;
}

/* Box (area-average) downscale for byte-source texels, 1..4 interleaved
 * channels, honouring the source unpack row stride. Fixed-point spans make
 * every source texel contribute exactly once, so no detail is dropped even
 * at large factors — unlike the old nearest-neighbour subsample, which threw
 * away 3 of every 4 texels per halving and turned capped/saver textures into
 * aliased mush that bilinear magnification then smeared. */
static void tex_box_downscale_bytes(uint8_t *dst, const uint8_t *src,
                                    int src_w, int src_h, int src_stride,
                                    int dst_w, int dst_h, int comps) {
    for (int y = 0; y < dst_h; y++) {
        int sy0 = (int) ((int64_t) y * src_h / dst_h);
        int sy1 = (int) ((int64_t) (y + 1) * src_h / dst_h);
        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sy1 > src_h) sy1 = src_h;
        uint8_t *dst_row = dst + (size_t) y * dst_w * comps;
        for (int x = 0; x < dst_w; x++) {
            int sx0 = (int) ((int64_t) x * src_w / dst_w);
            int sx1 = (int) ((int64_t) (x + 1) * src_w / dst_w);
            if (sx1 <= sx0) sx1 = sx0 + 1;
            if (sx1 > src_w) sx1 = src_w;

            uint32_t sum[4] = {0, 0, 0, 0};
            uint32_t count = (uint32_t) ((sy1 - sy0) * (sx1 - sx0));
            for (int yy = sy0; yy < sy1; yy++) {
                const uint8_t *s = src + (size_t) yy * src_stride + (size_t) sx0 * comps;
                for (int xx = sx0; xx < sx1; xx++) {
                    for (int c = 0; c < comps; c++) sum[c] += s[c];
                    s += comps;
                }
            }
            for (int c = 0; c < comps; c++)
                dst_row[x * comps + c] = (uint8_t) (sum[c] / count);
        }
    }
}

/* Downscaled upload dimensions honouring both the global factor and the max
 * size cap. Small art (icons, fonts) stays intact: nothing shrinks below 32
 * per axis, and sources already at or below 32 are untouched. */
static void tex_apply_downscale(int width, int height, int *out_w, int *out_h) {
    int max_dim = g.tex_max_size > 0 ? g.tex_max_size : 1024;
    float w = (float) width;
    float h = (float) height;

    if (g.tex_downscale > 1.0f && (width > 32 || height > 32)) {
        w /= g.tex_downscale;
        h /= g.tex_downscale;
        if (w < 32.0f && width > 32) w = 32.0f;
        if (h < 32.0f && height > 32) h = 32.0f;
        if (w > (float) width) w = (float) width;
        if (h > (float) height) h = (float) height;
    }
    if (w > (float) max_dim || h > (float) max_dim) {
        float scale_w = (float) max_dim / w;
        float scale_h = (float) max_dim / h;
        float scale = (scale_w < scale_h) ? scale_w : scale_h;
        w *= scale;
        h *= scale;
    }
    *out_w = (int) w > 0 ? (int) w : 1;
    *out_h = (int) h > 0 ? (int) h : 1;
}

/* True for the byte-source colour (format,type) pairs the saver can demote. */
static int saver_source_ok(GLenum format, GLenum type) {
    if (type != GL_UNSIGNED_BYTE) return 0;
    return format == GL_RGBA || format == GL_RGBA8_OES || format == GL_BGRA ||
           format == GL_RGB || format == GL_BGR;
}

/* Observability counters for hosts (read-only; see NovaGL.h). */
int nova_stat_tex_demotions = 0;
int nova_stat_tex_oom = 0;

/* Demoted format for a byte-source upload, or the original fmt.
 * `all_opaque` (source alpha scanned as uniformly 255, or an alpha-less
 * format): opaque surfaces take RGB565 — 5/6/5 keeps visibly more colour
 * than 4/4/4/4 spent on an alpha channel that is constant anyway. */
static int saver_would_demote(GPU_TEXCOLOR fmt, GLenum format, GLenum type,
                              int target_w, int target_h) {
    /* RGB8 is demotable too (RGB8 -> RGB565 still halves it); before native
     * RGB8 existed every opaque upload arrived here as RGBA8. */
    if (g.tex_ram_saver_min_dim <= 0 || (fmt != GPU_RGBA8 && fmt != GPU_RGB8)) return 0;
    if (!saver_source_ok(format, type)) return 0;
    if (target_w < g.tex_ram_saver_min_dim && target_h < g.tex_ram_saver_min_dim) return 0;
    return 1;
}

static GPU_TEXCOLOR saver_demote_fmt(GPU_TEXCOLOR fmt, GLenum format, GLenum type,
                                     int target_w, int target_h, int all_opaque) {
    if (!saver_would_demote(fmt, format, type, target_w, target_h)) return fmt;
    nova_stat_tex_demotions++;
    return (format == GL_RGB || format == GL_BGR || all_opaque) ? GPU_RGB565 : GPU_RGBA4;
}

/* True when a 4-component byte source has a uniformly-255 alpha channel.
 * One byte-read pass; only runs when the saver is about to demote (the
 * swizzle that follows touches every texel anyway). */
static int saver_source_all_opaque(GLenum format, const GLvoid *pixels,
                                   int width, int height, int alignment) {
    if (!pixels) return 0;
    if (format == GL_RGB || format == GL_BGR) return 1;
    int stride = row_stride_bytes(width, 4, alignment);
    const uint8_t *rows = (const uint8_t *) pixels;
    for (int y = 0; y < height; y++) {
        const uint8_t *px = rows + (size_t) y * stride + 3; /* alpha byte for RGBA/BGRA */
        for (int x = 0; x < width; x++, px += 4)
            if (*px != 0xFF) return 0;
    }
    return 1;
}

/* 4x4 Bayer matrix for ordered dithering of the 8->4/5/6-bit truncation.
 * Plain truncation posterised every smooth gradient (RE4 mud/skies turned
 * into flat bands); dithering trades that for noise below the 240p screen's
 * resolvable detail. Colour channels get the spatial pattern; alpha rounds
 * to nearest instead — a dithered alpha sparkles under alpha test. */
static const uint8_t k_bayer4[4][4] = {
    { 0,  8,  2, 10},
    {12,  4, 14,  6},
    { 3, 11,  1,  9},
    {15,  7, 13,  5},
};

static inline uint32_t saver_dith(uint32_t v, uint32_t t, uint32_t shift) {
    v += t;
    if (v > 255) v = 255;
    return v >> shift;
}

static inline uint16_t saver_pack16(GPU_TEXCOLOR fmt, uint32_t r, uint32_t g_,
                                    uint32_t b, uint32_t a, int x, int y) {
    uint32_t t = k_bayer4[y & 3][x & 3];
    if (fmt == GPU_RGB565)
        return (uint16_t) ((saver_dith(r, t >> 1, 3) << 11) |
                           (saver_dith(g_, t >> 2, 2) << 5) |
                            saver_dith(b, t >> 1, 3));
    /* GPU_RGBA4: first component in the MSBs, same as the GL packed layout. */
    return (uint16_t) ((saver_dith(r, t, 4) << 12) |
                       (saver_dith(g_, t, 4) << 8) |
                       (saver_dith(b, t, 4) << 4) |
                        saver_dith(a, 8, 4));
}

/* Reads one byte-source texel honouring the R/B-swapped GL formats. (x,y) is
 * any stable texel coordinate — it only seeds the dither pattern. */
static inline uint16_t saver_read_pack16(GPU_TEXCOLOR fmt, GLenum format,
                                         const uint8_t *px, int x, int y) {
    switch (format) {
        case GL_RGB:  return saver_pack16(fmt, px[0], px[1], px[2], 255, x, y);
        case GL_BGR:  return saver_pack16(fmt, px[2], px[1], px[0], 255, x, y);
        case GL_BGRA: return saver_pack16(fmt, px[2], px[1], px[0], px[3], x, y);
        default:      return saver_pack16(fmt, px[0], px[1], px[2], px[3], x, y);
    }
}

/* Per-pixel morton offset inside an 8x8 tile, precomputed at file scope.
 * Replaces 4 mul/shift ops with a single LUT read in the swizzle inner loop. */
static const uint8_t k_tile_morton[64] = {
    0,  1,  4,  5, 16, 17, 20, 21,
    2,  3,  6,  7, 18, 19, 22, 23,
    8,  9, 12, 13, 24, 25, 28, 29,
   10, 11, 14, 15, 26, 27, 30, 31,
   32, 33, 36, 37, 48, 49, 52, 53,
   34, 35, 38, 39, 50, 51, 54, 55,
   40, 41, 44, 45, 56, 57, 60, 61,
   42, 43, 46, 47, 58, 59, 62, 63,
};

/* =========================================================================
 * Optimized Tiled Texture Uploaders
 * =========================================================================
 * PICA200 textures are stored in Morton (Z-Curve) order. Writing to them
 * using a standard linear (y, then x) loop causes massive L1 Cache Thrashing,
 * as consecutive X pixels land in distant memory addresses.
 *
 * These optimized uploaders traverse the destination texture in 8x8 macroblocks.
 * This guarantees sequential memory writes, saturating the memory bus and
 * reducing texture upload times (stutters) by orders of magnitude.
 * ========================================================================= */

static void upload_page_rgba8(C3D_Tex *tex, int pot_w, int pot_h, const uint8_t *pixels, int row_stride, int src_x0,
                              int src_y0, int copy_w, int copy_h, GLenum format) {
    uint32_t *dst = (uint32_t *) tex->data;
    for (int ty = 0; ty < pot_h; ty += 8) {
        for (int tx = 0; tx < pot_w; tx += 8) {
            uint32_t *tile = dst + ((pot_h - 8 - ty) >> 3) * (pot_w >> 3) * 64 + (tx >> 3) * 64;

            for (int py = 0; py < 8; py++) {
                int sy = ty + py;
                int fy = 7 - py;
                for (int px = 0; px < 8; px++) {
                    int sx = tx + px;
                    uint32_t out_pixel = 0;

                    if (sx < copy_w && sy < copy_h) {
                        const uint8_t *row = pixels + (src_y0 + sy) * row_stride;
                        if (format == GL_RGB) {
                            const uint8_t *px_ptr = row + (src_x0 + sx) * 3;
                            out_pixel = ((uint32_t) px_ptr[0] << 24) | ((uint32_t) px_ptr[1] << 16) | ((uint32_t) px_ptr[2] << 8) | 0xFFu;
                        } else if (format == GL_BGR) {
                            /* 3 bytes B,G,R -> opaque RGBA8. */
                            const uint8_t *px_ptr = row + (src_x0 + sx) * 3;
                            out_pixel = ((uint32_t) px_ptr[2] << 24) | ((uint32_t) px_ptr[1] << 16) | ((uint32_t) px_ptr[0] << 8) | 0xFFu;
                        } else if (format == GL_BGRA) {
                            const uint8_t *px_ptr = row + (src_x0 + sx) * 4;
                            out_pixel = ((uint32_t) px_ptr[2] << 24) | ((uint32_t) px_ptr[1] << 16) | ((uint32_t) px_ptr[0] << 8) | (
                                            uint32_t) px_ptr[3];
                        } else {
                            const uint8_t *px_ptr = row + (src_x0 + sx) * 4;
                            out_pixel = ((uint32_t) px_ptr[0] << 24) | ((uint32_t) px_ptr[1] << 16) | ((uint32_t) px_ptr[2] << 8) | (
                                            uint32_t) px_ptr[3];
                        }
                    }
                    tile[k_tile_morton[(fy << 3) | px]] = out_pixel;
                }
            }
        }
    }
    C3D_TexFlush(tex);
}

/* 24-bit RGB8 tiled uploader.
 *
 * PICA's TF_R8G8B8 texel is the 24-bit value (r<<16)|(g<<8)|b (DMP texform.c
 * __txf_texformat_packing), i.e. bytes B,G,R in ascending address order — the
 * reverse of the GL source. An 8x8 morton tile is 64*3 = 192 bytes. */
static void upload_page_rgb8(C3D_Tex *tex, int pot_w, int pot_h, const uint8_t *pixels, int row_stride, int src_x0,
                             int src_y0, int copy_w, int copy_h, GLenum format) {
    uint8_t *dst = (uint8_t *) tex->data;
    const int bgr_src = (format == GL_BGR || format == GL_BGRA);
    const int src_comps = (format == GL_BGRA || format == GL_RGBA) ? 4 : 3;
    for (int ty = 0; ty < pot_h; ty += 8) {
        for (int tx = 0; tx < pot_w; tx += 8) {
            uint8_t *tile = dst + ((size_t) ((pot_h - 8 - ty) >> 3) * (pot_w >> 3) + (tx >> 3)) * 64 * 3;
            for (int py = 0; py < 8; py++) {
                int sy = ty + py;
                int fy = 7 - py;
                for (int px = 0; px < 8; px++) {
                    int sx = tx + px;
                    uint8_t r = 0, g_c = 0, b = 0;
                    if (sx < copy_w && sy < copy_h) {
                        const uint8_t *p = pixels + (size_t) (src_y0 + sy) * row_stride
                                         + (size_t) (src_x0 + sx) * src_comps;
                        if (bgr_src) { b = p[0]; g_c = p[1]; r = p[2]; }
                        else         { r = p[0]; g_c = p[1]; b = p[2]; }
                    }
                    uint8_t *o = tile + (size_t) k_tile_morton[(fy << 3) | px] * 3;
                    o[0] = b; o[1] = g_c; o[2] = r;   /* PICA order: B,G,R */
                }
            }
        }
    }
}

static void upload_page_16bit(C3D_Tex *tex, int pot_w, int pot_h, const uint8_t *pixels, int row_stride, int src_x0,
                              int src_y0, int copy_w, int copy_h, GPU_TEXCOLOR fmt) {
    uint16_t *dst = (uint16_t *) tex->data;
    /* Two distinct kinds of 2-byte source land here:
     *  - PACKED colour shorts (RGB565 / RGBA5551 / RGBA4): the GL packed-pixel
     *    layout already matches PICA bit-for-bit (R in the MSBs — see the
     *    glReadPixels packer in copyTexImage), so a straight 16-bit copy is
     *    correct.
     *  - GPU_LA8 from GL_LUMINANCE_ALPHA + UNSIGNED_BYTE: this is NOT a packed
     *    short — the source is two independent bytes laid out [L, A]. PICA LA8
     *    wants luminance in the high byte / alpha in the low byte (u16 =
     *    (L<<8)|A), the same "first component in the MSBs" convention RGBA8
     *    uses. A raw copy would swap L and A. Reorder explicitly. */
    int is_la8 = (fmt == GPU_LA8);
    for (int ty = 0; ty < pot_h; ty += 8) {
        for (int tx = 0; tx < pot_w; tx += 8) {
            uint16_t *tile = dst + ((pot_h - 8 - ty) >> 3) * (pot_w >> 3) * 64 + (tx >> 3) * 64;

            for (int py = 0; py < 8; py++) {
                int sy = ty + py;
                int fy = 7 - py;
                for (int px = 0; px < 8; px++) {
                    int sx = tx + px;
                    uint16_t val = 0;

                    if (sx < copy_w && sy < copy_h) {
                        const uint8_t *row = pixels + (src_y0 + sy) * row_stride;
                        const uint8_t *p = row + (src_x0 + sx) * 2;
                        if (is_la8)
                            val = ((uint16_t) p[0] << 8) | p[1];   /* [L,A] -> (L<<8)|A */
                        else
                            memcpy(&val, p, sizeof(uint16_t));      /* packed short, layouts match */
                    }
                    tile[k_tile_morton[(fy << 3) | px]] = val;
                }
            }
        }
    }
    C3D_TexFlush(tex);
}

/* RAM-saver path: byte-source RGBA/RGB pixels morton-tiled straight into a
 * 16-bit texture (RGBA4/RGB565), converting during the swizzle so no
 * intermediate buffer is needed. */
static void upload_page_bytes_to16(C3D_Tex *tex, GPU_TEXCOLOR fmt, int pot_w, int pot_h, const uint8_t *pixels,
                                   int row_stride, int src_x0, int src_y0, int copy_w, int copy_h, GLenum format) {
    uint16_t *dst = (uint16_t *) tex->data;
    int comps = (format == GL_RGB || format == GL_BGR) ? 3 : 4;

    for (int ty = 0; ty < pot_h; ty += 8) {
        for (int tx = 0; tx < pot_w; tx += 8) {
            uint16_t *tile = dst + ((pot_h - 8 - ty) >> 3) * (pot_w >> 3) * 64 + (tx >> 3) * 64;

            for (int py = 0; py < 8; py++) {
                int sy = ty + py;
                int fy = 7 - py;
                for (int px = 0; px < 8; px++) {
                    int sx = tx + px;
                    uint16_t val = 0;

                    if (sx < copy_w && sy < copy_h) {
                        const uint8_t *row = pixels + (src_y0 + sy) * row_stride;
                        val = saver_read_pack16(fmt, format, row + (src_x0 + sx) * comps, sx, sy);
                    }
                    tile[k_tile_morton[(fy << 3) | px]] = val;
                }
            }
        }
    }
    C3D_TexFlush(tex);
}

/* GL_ALPHA source (1 byte/texel) into a GPU_LA8 page: L is forced to 0xFF so
 * MODULATE keeps the fragment colour (GLES1 ALPHA semantics — see
 * gl_to_gpu_texfmt). PICA LA8 packing is (L<<8)|A. */
static void upload_page_a8_to_la8(C3D_Tex *tex, int pot_w, int pot_h, const uint8_t *pixels, int row_stride,
                                  int src_x0, int src_y0, int copy_w, int copy_h) {
    uint16_t *dst = (uint16_t *) tex->data;
    for (int ty = 0; ty < pot_h; ty += 8) {
        for (int tx = 0; tx < pot_w; tx += 8) {
            uint16_t *tile = dst + ((pot_h - 8 - ty) >> 3) * (pot_w >> 3) * 64 + (tx >> 3) * 64;

            for (int py = 0; py < 8; py++) {
                int sy = ty + py;
                int fy = 7 - py;
                for (int px = 0; px < 8; px++) {
                    int sx = tx + px;
                    uint16_t val = 0;

                    if (sx < copy_w && sy < copy_h) {
                        const uint8_t *row = pixels + (src_y0 + sy) * row_stride;
                        val = 0xFF00u | row[src_x0 + sx];
                    }
                    tile[k_tile_morton[(fy << 3) | px]] = val;
                }
            }
        }
    }
    C3D_TexFlush(tex);
}

static void upload_page_8bit(C3D_Tex *tex, int pot_w, int pot_h, const uint8_t *pixels, int row_stride, int src_x0,
                             int src_y0, int copy_w, int copy_h) {
    uint8_t *dst = (uint8_t *) tex->data;

    for (int ty = 0; ty < pot_h; ty += 8) {
        for (int tx = 0; tx < pot_w; tx += 8) {
            uint8_t *tile = dst + ((pot_h - 8 - ty) >> 3) * (pot_w >> 3) * 64 + (tx >> 3) * 64;

            for (int py = 0; py < 8; py++) {
                int sy = ty + py;
                int fy = 7 - py;
                for (int px = 0; px < 8; px++) {
                    int sx = tx + px;
                    uint8_t val = 0;

                    if (sx < copy_w && sy < copy_h) {
                        const uint8_t *row = pixels + (src_y0 + sy) * row_stride;
                        val = row[src_x0 + sx];
                    }
                    tile[k_tile_morton[(fy << 3) | px]] = val;
                }
            }
        }
    }
    C3D_TexFlush(tex);
}

/* True iff the (src_w x src_h) source fully covers the (pot_w x pot_h) target
 * and the input pixel layout matches the hardware format byte-for-byte. When
 * this holds, GX DisplayTransfer can swizzle in hardware (~10x faster than the
 * per-pixel CPU morton loop on a 1024^2 texture). */
static int can_use_hw_swizzle(GPU_TEXCOLOR fmt, int pot_w, int pot_h, int width, int height,
                              int copy_w, int copy_h, int src_x0, int src_y0,
                              GLenum format, GLenum type, GLint unpack_alignment) {
    if (src_x0 != 0 || src_y0 != 0) return 0;
    if (width != copy_w || height != copy_h) return 0;
    if (width != pot_w || height != pot_h) return 0;
    if (unpack_alignment != 1 && unpack_alignment != 2 && unpack_alignment != 4) return 0;
    /* GX DisplayTransfer is unreliable below 64px per axis (sf2d gated its
     * hardware-tiling path the same way); small textures go through the CPU
     * swizzler, which is cheap at those sizes anyway. */
    if (width < 64 || height < 64) return 0;
    /* RGB-as-RGBA8 requires a CPU repack step (3→4 bytes) so HW path
     * doesn't apply; same for RGB565 fed via GL_RGB+UNSIGNED_BYTE. */
    if (fmt == GPU_RGBA8) {
        if (format != GL_RGBA && format != GL_RGBA8_OES) return 0;
        if (type != GL_UNSIGNED_BYTE) return 0;
        /* DisplayTransfer needs 8-byte row alignment of the linear source; a
         * 4-aligned row stride for 4 bpp ≥8 pixels wide always satisfies it. */
        return ((width & 7) == 0 && (height & 7) == 0);
    }
    if (fmt == GPU_RGB565 || fmt == GPU_RGBA5551 || fmt == GPU_RGBA4) {
        return ((width & 7) == 0 && (height & 7) == 0);
    }
    /* Single-channel paths: HW transfer formats don't include L8/A8/LA4, so
     * we keep the CPU swizzler. */
    return 0;
}

static void upload_texture_pixels(C3D_Tex *tex, GPU_TEXCOLOR fmt, int pot_w, int pot_h, const GLvoid *pixels, int width,
                                  int height, int src_x0, int src_y0, int copy_w, int copy_h, GLenum format,
                                  GLenum type, GLint unpack_alignment) {
    if (!pixels) {
        memset(tex->data, 0, (size_t) pot_w * (size_t) pot_h * (size_t) gpu_texfmt_bpp(fmt));
        C3D_TexFlush(tex);
        return;
    }
    (void) type; /* only the opt-in HW-swizzle path below consults it */
    /* HW-accelerated path — OPT-IN ONLY (-DNOVAGL_ENABLE_HW_SWIZZLE=1).
     *
     * Disabled by default because Citra's emulation of GX DisplayTransfer
     * linear→tiled for arbitrary texture dimensions is unreliable (it's a
     * path almost no homebrew exercises — Citra mainly emulates the
     * framebuffer-present transfer), producing black/garbage textures for
     * everything that takes this path while the CPU swizzler renders fine.
     * On real hardware the path is believed correct (byte order + flip are
     * handled in the staging copy below), but until it's validated on a
     * console, correctness beats the ~10x swizzle speedup.
     *
     * Source must be in **linear** RAM for the GX DMA engine to read it —
     * game-heap pointers will silently produce garbage or crash the GPU,
     * hence the tex_staging copy (which IS linearAlloc'd). */
#ifdef NOVAGL_ENABLE_HW_SWIZZLE
    if (can_use_hw_swizzle(fmt, pot_w, pot_h, width, height, copy_w, copy_h, src_x0, src_y0,
                           format, type, unpack_alignment)) {
        int bytes = pot_w * pot_h * gpu_texfmt_bpp(fmt);
        /* Cap HW staging at 1MB — bigger textures are rare on 3DS and we'd
         * rather pay the soft-swizzle CPU cost than balloon linear RAM. */
        if (bytes <= 1024 * 1024) {
            void *linear_src = get_tex_staging(bytes);
            if (linear_src) {
                /* The GX transfer engine only re-tiles — it does NOT apply
                 * NovaGL's texture conventions, so the staging copy must:
                 *  1. flip vertically (CPU swizzler stores row 0 at the
                 *     bottom, see morton_offset_local's fy = pot_h-1-y);
                 *  2. for RGBA8, swap GL byte order (R,G,B,A in memory) to
                 *     PICA's (A,B,G,R in memory) — a plain bswap32. The
                 *     16-bit packed formats (565/5551/4444) already match.
                 * A raw memcpy here scrambled every channel (alpha took the
                 * red value!) and flipped nothing — textured draws came out
                 * as transparent garbage. */
                if (fmt == GPU_RGBA8) {
                    const uint32_t *src32 = (const uint32_t *) pixels;
                    uint32_t *dst32 = (uint32_t *) linear_src;
                    for (int y = 0; y < pot_h; y++) {
                        const uint32_t *srow = src32 + (size_t) (pot_h - 1 - y) * pot_w;
                        uint32_t *drow = dst32 + (size_t) y * pot_w;
                        for (int x = 0; x < pot_w; x++) {
                            drow[x] = __builtin_bswap32(srow[x]);
                        }
                    }
                } else {
                    const uint8_t *src8 = (const uint8_t *) pixels;
                    uint8_t *dst8 = (uint8_t *) linear_src;
                    int row = pot_w * gpu_texfmt_bpp(fmt);
                    for (int y = 0; y < pot_h; y++) {
                        memcpy(dst8 + (size_t) y * row,
                               src8 + (size_t) (pot_h - 1 - y) * row, (size_t) row);
                    }
                }
                nova_hardware_swizzle(tex, linear_src, pot_w, pot_h, fmt);
                return;
            }
        }
        /* fall through to soft path */
    }
#endif
    if (fmt == GPU_RGBA8) {
        int row_stride = row_stride_bytes(width, (format == GL_RGB || format == GL_BGR) ? 3 : 4, unpack_alignment);
        upload_page_rgba8(tex, pot_w, pot_h, (const uint8_t *) pixels, row_stride, src_x0, src_y0, copy_w, copy_h,
                          format);
    } else if (fmt == GPU_RGB8) {
        int row_stride = row_stride_bytes(width, (format == GL_RGB || format == GL_BGR) ? 3 : 4, unpack_alignment);
        upload_page_rgb8(tex, pot_w, pot_h, (const uint8_t *) pixels, row_stride, src_x0, src_y0, copy_w, copy_h,
                         format);
    } else if ((fmt == GPU_RGBA4 || fmt == GPU_RGB565 || fmt == GPU_RGBA5551) &&
               saver_source_ok(format, type)) {
        /* RAM-saver demoted texture fed from byte-source pixels. */
        int comps = (format == GL_RGB || format == GL_BGR) ? 3 : 4;
        int row_stride = row_stride_bytes(width, comps, unpack_alignment);
        upload_page_bytes_to16(tex, fmt, pot_w, pot_h, (const uint8_t *) pixels, row_stride, src_x0, src_y0,
                               copy_w, copy_h, format);
    } else if (fmt == GPU_LA8 && format == GL_ALPHA) {
        /* Alpha-only source is still 1 byte/texel even though the GPU page is
         * 16-bit — expand during the swizzle. */
        int row_stride = row_stride_bytes(width, 1, unpack_alignment);
        upload_page_a8_to_la8(tex, pot_w, pot_h, (const uint8_t *) pixels, row_stride, src_x0, src_y0,
                              copy_w, copy_h);
    } else if (gpu_texfmt_bpp(fmt) == 2) {
        int row_stride = row_stride_bytes(width, 2, unpack_alignment);
        upload_page_16bit(tex, pot_w, pot_h, (const uint8_t *) pixels, row_stride, src_x0, src_y0, copy_w, copy_h,
                          fmt);
    } else {
        int row_stride = row_stride_bytes(width, 1, unpack_alignment);
        upload_page_8bit(tex, pot_w, pot_h, (const uint8_t *) pixels, row_stride, src_x0, src_y0, copy_w, copy_h);
    }
}

void glGenTextures(GLsizei n, GLuint *textures) {
    if (n < 0) { gl_set_error(GL_INVALID_VALUE); return; }
    if (!textures) return;
    for (GLsizei i = 0; i < n; i++) {
        GLuint id = 1;
        while (id < NOVA_MAX_TEXTURES && g.textures[id].in_use) id++;
        if (id == NOVA_MAX_TEXTURES) {
            gl_set_error(GL_OUT_OF_MEMORY);
            textures[i] = 0;
            break;
        }
        memset(&g.textures[id], 0, sizeof(g.textures[id]));
        g.textures[id].in_use = 1;
        init_texture_defaults(&g.textures[id]);
        textures[i] = id;

        /* High-water-mark breadcrumb (change 4): NOVA_MAX_TEXTURES was shrunk to
         * reclaim .bss. Warn ONCE if the live-id high-water passes 75% of the
         * cap so an over-small table is noticed before allocations start
         * failing. */
        {
            static int s_tex_hiwater = 0;
            static int s_warned_75 = 0;
            if ((int) id > s_tex_hiwater) s_tex_hiwater = (int) id;
            if (!s_warned_75 && s_tex_hiwater > (NOVA_MAX_TEXTURES * 3) / 4) {
                printf("[NOVA] Texture high-water %d/%d (>75%% of NOVA_MAX_TEXTURES) — table may be too small.\n",
                       s_tex_hiwater, NOVA_MAX_TEXTURES);
                s_warned_75 = 1;
            }
        }
    }
}

void glDeleteTextures(GLsizei n, const GLuint *textures) {
    if (n < 0) { gl_set_error(GL_INVALID_VALUE); return; }
    if (!textures) return;
    for (GLsizei i = 0; i < n; i++) {
        GLuint id = textures[i];
        if (id > 0 && id < NOVA_MAX_TEXTURES && g.textures[id].in_use) {
            free_texture_storage(&g.textures[id]);
            g.textures[id].in_use = 0;

            /* Unlike a re-spec, DELETING the texture detaches it from any FBO
             * (GL semantics) — otherwise a recycled id would silently re-wire
             * an unrelated texture into an old FBO on the next bind. The
             * targets themselves were already orphaned by free_texture_storage. */
            for (int f = 1; f < NOVA_MAX_FBOS; f++) {
                if (g.fbos[f].in_use && g.fbos[f].color_tex_id == id)
                    g.fbos[f].color_tex_id = 0;
            }

            /* Don't C3D_TexBind(unit, NULL) — passing NULL through libctru is
             * not universally safe; instead invalidate the bind cache so the
             * next apply_gpu_state re-binds whatever the caller binds next.
             * Logical state: clear the slot. */
            for (int u = 0; u < 3; u++) {
                if (g.bound_texture[u] == id) {
                    g.bound_texture[u] = 0;
                }
            }
            nova_invalidate_state_cache();
        }
    }
}

void glBindTexture(GLenum target, GLuint texture) {
    /* ES 1.1 has only GL_TEXTURE_2D; we also accept GL_TEXTURE_CUBE_MAP for
     * desktop-GL ports. NovaGL keeps a single binding slot per unit (a unit
     * samples one texture), so both targets share g.bound_texture[unit] — the
     * object's type is fixed by its first glTexImage2D. Anything else is
     * GL_INVALID_ENUM and must not change the binding. */
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) {
        gl_set_error(GL_INVALID_ENUM);
        return;
    }
    if (texture >= NOVA_MAX_TEXTURES) {
        /* Name outside NovaGL's fixed id space (NOVA_MAX_TEXTURES). Real GL would
         * create the object; we can't represent it — GL_INVALID_VALUE is the
         * closest spec error (a bad name value, not an allocation failure). */
        gl_set_error(GL_INVALID_VALUE);
        return;
    }

    /* Spec (GL ES 1.1 §3.8.10): binding an unused name CREATES a new texture
     * object with default state. Desktop-GL ports routinely skip
     * glGenTextures and just bind arbitrary ids — without this, the slot
     * had min_filter=0/wrap=0 and filtering silently degraded to NEAREST
     * with broken wrap modes. */
    if (texture != 0 && !g.textures[texture].in_use) {
        memset(&g.textures[texture], 0, sizeof(g.textures[texture]));
        g.textures[texture].in_use = 1;
        init_texture_defaults(&g.textures[texture]);
    }
    /* A name becomes a real texture OBJECT (glIsTexture == TRUE) only once bound. */
    if (texture != 0) {
        g.textures[texture].bound_once = 1;
        /* LRU touch: binding signals imminent use (uploads bind first), so a
         * freshly-defined texture is never evicted before its first draw. */
        g.textures[texture].last_used_frame = (uint32_t) g.frame_index;
    }

    g.bound_texture[g.active_texture_unit] = texture;
}

/* UV scale = logical / POT for a texture id. fast3d (and any GL client)
 * normalizes texcoords to the LOGICAL texture size, but PICA samples [0,1]
 * across the POT-padded storage, so NPOT textures (font glyphs!) need the
 * coords scaled down by this ratio or the image collapses into a fraction of
 * the rect — narrow glyphs degenerate to a vertical sliver ("t/i/l" → "'").
 * POT textures (most world tiles) return 1.0, so callers can multiply
 * unconditionally. Returns 1.0 for unknown/zero ids. */
void novaGetTexCoordScale(GLuint texture, float *su, float *sv) {
    float u = 1.0f, v = 1.0f;
    if (texture > 0 && texture < NOVA_MAX_TEXTURES && g.textures[texture].in_use &&
        g.textures[texture].allocated) {
        TexSlot *s = &g.textures[texture];
        /* `width`/`height` are the on-GPU logical extent (after any >1024
         * downscale); pot_w/pot_h the padded storage. Solid-optimized 8x8
         * stubs keep su=sv=1 (the whole stub is the colour). */
        if (s->pot_w > 0 && s->width > 0)  u = (float) s->width  / (float) s->pot_w;
        if (s->pot_h > 0 && s->height > 0) v = (float) s->height / (float) s->pot_h;
    }
    if (su) *su = u;
    if (sv) *sv = v;
}

// === [DIAG] dump first N glTexImage2D inputs to SD for offline inspection ===
// Set NOVA_DIAG_TEX_LIMIT=N at compile time to re-enable; default off.
#ifndef NOVA_DIAG_TEX_LIMIT
#define NOVA_DIAG_TEX_LIMIT 0
#endif
static int s_diag_tex_count = 0;

static int diag_input_bpp(GLenum format, GLenum type) {
    if (type == GL_UNSIGNED_SHORT_4_4_4_4 ||
        type == GL_UNSIGNED_SHORT_5_5_5_1 ||
        type == GL_UNSIGNED_SHORT_5_6_5) return 2;
    if (format == GL_RGBA) return 4;
    if (format == GL_RGB)  return 3;
    if (format == GL_LUMINANCE_ALPHA) return 2;
    if (format == GL_LUMINANCE || format == GL_ALPHA) return 1;
    return 4;
}

static void diag_dump_teximage(int idx, GLsizei w, GLsizei h, GLenum format, GLenum type,
                               const GLvoid *pixels, GLint align) {
    if (!pixels || w <= 0 || h <= 0) return;
    mkdir("sdmc:/3ds/arxlibertatis", 0777);
    mkdir("sdmc:/3ds/arxlibertatis/nova_dump", 0777);
    int bpp = diag_input_bpp(format, type);
    int stride = row_stride_bytes(w, bpp, align);
    char path[256];
    snprintf(path, sizeof(path),
             "sdmc:/3ds/arxlibertatis/nova_dump/tex%02d_%dx%d_f%04X_t%04X_bpp%d.raw",
             idx, (int)w, (int)h, (unsigned)format, (unsigned)type, bpp);
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        printf("[NovaDiag] tex#%d: failed to open %s\n", idx, path);
        return;
    }
    fwrite(pixels, (size_t)stride * (size_t)h, 1, fp);
    fclose(fp);
    printf("[NovaDiag] tex#%d: dumped %d bytes (stride=%d) -> %s\n",
           idx, stride * (int)h, stride, path);
}

/* === [DIAG] runtime texture-event log (novaSetTextureLogPath) ============
 * Opt-in, upload-time only (nothing per frame): one text line per
 * glTexImage2D / glTexSubImage2D / glCompressedTexImage2D / glCopyTex*,
 * plus min/mag filter and LOD-bias changes. Answers "what does the game
 * actually feed us and with which filters" without a debugger. Line count
 * is capped so a video player streaming TexSubImage frames can't grind the
 * SD forever. */
static FILE *g_texlog = NULL;
static int g_texlog_lines = 0;
#ifndef NOVA_TEXLOG_MAX_LINES
#define NOVA_TEXLOG_MAX_LINES 6000
#endif

void novaSetTextureLogPath(const char *path) {
    if (g_texlog) { fclose(g_texlog); g_texlog = NULL; }
    g_texlog_lines = 0;
    /* Append, not truncate: several guest processes load this GLES driver and
     * each one opens the same debug log; "w" let the first process (often a
     * short-lived one) create an empty file and every later opener wipe it. */
    if (path && path[0]) g_texlog = fopen(path, "a");
    if (g_texlog) setvbuf(g_texlog, NULL, _IOLBF, 512); /* line-flush to SD */
}

#define NOVA_TEXLOG(...) do { \
    if (g_texlog && g_texlog_lines < NOVA_TEXLOG_MAX_LINES) { \
        fprintf(g_texlog, __VA_ARGS__); \
        /* Flush per line: an app that uploads only a few dozen textures never \
         * fills the stdio buffer, and the earlier line-buffered setvbuf() did \
         * not take effect on bionic — the log stayed 0 bytes on the card. */ \
        fflush(g_texlog); \
        if (++g_texlog_lines == NOVA_TEXLOG_MAX_LINES) \
            fprintf(g_texlog, "-- line cap reached, log muted --\n"); \
    } \
} while (0)

/* Shared writer for out-of-file diagnostics (apply_gpu_state draw dumps). */
void nova_texlog_printf(const char *fmt, ...) {
    if (!g_texlog || g_texlog_lines >= NOVA_TEXLOG_MAX_LINES) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_texlog, fmt, ap);
    va_end(ap);
    if (++g_texlog_lines == NOVA_TEXLOG_MAX_LINES)
        fprintf(g_texlog, "-- line cap reached, log muted --\n");
}

/* ── Cube-map texture objects (GL_TEXTURE_CUBE_MAP) ───────────────────────
 * Backed by C3D_TexInitCube. Storage/upload/bind are complete; see api.md for
 * the one caveat: NovaGL's vertex path emits 2-component texcoords, so cube
 * sampling needs (s,t,r) — reflection/skybox texgen is a follow-up. */
static int cube_face_index(GLenum target) {
    switch (target) {
        case GL_TEXTURE_CUBE_MAP_POSITIVE_X: return 0;
        case GL_TEXTURE_CUBE_MAP_NEGATIVE_X: return 1;
        case GL_TEXTURE_CUBE_MAP_POSITIVE_Y: return 2;
        case GL_TEXTURE_CUBE_MAP_NEGATIVE_Y: return 3;
        case GL_TEXTURE_CUBE_MAP_POSITIVE_Z: return 4;
        case GL_TEXTURE_CUBE_MAP_NEGATIVE_Z: return 5;
        default: return -1;
    }
}

static void tex_image_cube_face(GLenum target, GLint level, GLsizei width, GLsizei height,
                                GLenum format, GLenum type, const GLvoid *pixels) {
    int face = cube_face_index(target);
    if (face < 0) return;
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[bound];

    if (level != 0) return;                 /* cube mips not generated: level 0 only */
    if (width <= 0 || height <= 0) { gl_set_error(GL_INVALID_VALUE); return; }

    GPU_TEXCOLOR gpu_fmt = gl_to_gpu_texfmt(format, type);
    int pot_w = nova_next_pow2(width);
    int pot_h = nova_next_pow2(height);
    if (pot_w < 8) pot_w = 8;
    if (pot_h < 8) pot_h = 8;
    /* PICA cube faces are square and all six share size+format. */
    if (pot_w != pot_h) { int m = pot_w > pot_h ? pot_w : pot_h; pot_w = pot_h = m; }

    /* (Re)allocate the cube on first use or when geometry/format changed. */
    if (slot->allocated && (!slot->is_cube || slot->pot_w != pot_w ||
                            slot->pot_h != pot_h || slot->fmt != gpu_fmt)) {
        free_texture_storage(slot);
    }
    if (!slot->allocated) {
        memset(&slot->cube, 0, sizeof(slot->cube));
        if (!C3D_TexInitCube(&slot->tex, &slot->cube, (u16) pot_w, (u16) pot_h, gpu_fmt)) {
            gl_set_error(GL_OUT_OF_MEMORY);
            return;
        }
        slot->allocated = 1;
        slot->is_cube = 1;
        slot->fmt = gpu_fmt;
        slot->pot_w = pot_w; slot->pot_h = pot_h;
        slot->width = width; slot->height = height;
        slot->orig_width = width; slot->orig_height = height;
        slot->has_mipmap = 0;
        slot->is_solid_optimized = 0;
        for (int i = 0; i < 6; i++) slot->face_loaded[i] = 0;
    }
    apply_slot_params_to_tex(&slot->tex, slot);

    if (pixels) {
        /* Reuse the tested 2D Morton uploader against a throwaway view whose
         * data pointer is this face's buffer — each cube face is laid out
         * exactly like a same-size 2D tiled image. */
        C3D_Tex faceview = slot->tex;
        faceview.data = slot->cube.data[face];
        int cw = width  < pot_w ? width  : pot_w;
        int ch = height < pot_h ? height : pot_h;
        upload_texture_pixels(&faceview, gpu_fmt, pot_w, pot_h, pixels, width, height,
                              0, 0, cw, ch, format, type, g.unpack_alignment);
        /* Flush this face directly rather than via C3D_TexFlush(&faceview):
         * faceview carries the CUBE texture type, so the (now cube-aware)
         * C3D_TexFlush would follow tex->cube — which in this view aliases the
         * face pointer, not a real C3D_TexCube. The face buffer is a flat tiled
         * image, so a plain cache flush over its size is exactly right. */
        if (slot->cube.data[face])
            GSPGPU_FlushDataCache(slot->cube.data[face],
                                  C3D_TexCalcTotalSize(slot->tex.size, slot->tex.maxLevel));
        slot->face_loaded[face] = 1;
    }
}

/* Pixel transfer format/type validation shared by glTexImage2D / glTexSubImage2D
 * / the cube path. Returns 1 only for combinations NovaGL's upload path actually
 * handles correctly, so the GPU_RGBA8 reader is never fed a mismatched buffer. */
__attribute__((unused)) static int tex_format_known(GLenum f) {
    switch (f) {
        case GL_RGBA: case GL_RGBA8_OES: case GL_RGB: case GL_BGRA: case GL_BGR:
        case GL_LUMINANCE: case GL_ALPHA: case GL_LUMINANCE_ALPHA:
        case GL_LUMINANCE_ALPHA4_NOVA:
            return 1;
        default: return 0;
    }
}
__attribute__((unused)) static int tex_type_known(GLenum t) {
    switch (t) {
        case GL_UNSIGNED_BYTE: case GL_UNSIGNED_SHORT_4_4_4_4:
        case GL_UNSIGNED_SHORT_5_5_5_1: case GL_UNSIGNED_SHORT_5_6_5:
            return 1;
        default: return 0;
    }
}
__attribute__((unused)) static int tex_format_type_supported(GLenum format, GLenum type) {
    switch (format) {
        case GL_RGBA: case GL_RGBA8_OES:
            return type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT_4_4_4_4 ||
                   type == GL_UNSIGNED_SHORT_5_5_5_1;
        case GL_RGB:
            return type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT_5_6_5;
        case GL_BGRA: case GL_BGR:
            return type == GL_UNSIGNED_BYTE;             /* R/B swapped at upload */
        case GL_LUMINANCE: case GL_ALPHA:
        case GL_LUMINANCE_ALPHA: case GL_LUMINANCE_ALPHA4_NOVA:
            return type == GL_UNSIGNED_BYTE;
        default: return 0;
    }
}
/* (format,type) validation. LENIENT by default: returns 1 (allow) for any
 * combination, so an unrecognized pair falls through to gl_to_gpu_texfmt's
 * RGBA8 default exactly as the historical code did — this keeps ports that use
 * formats outside NovaGL's explicit list (e.g. BGRA + UNSIGNED_INT_8_8_8_8_REV,
 * which reads 4 bytes/texel just like RGBA8) working. Define
 * -DNOVAGL_STRICT_TEX_FORMAT=1 to instead reject unsupported/mismatched pairs
 * with GL_INVALID_ENUM/OPERATION (catches the over-read on a genuinely wrong
 * combo like RGBA + UNSIGNED_SHORT_5_6_5). */
static int tex_check_format_type(GLenum format, GLenum type) {
#ifdef NOVAGL_STRICT_TEX_FORMAT
    if (tex_format_type_supported(format, type)) return 1;
    gl_set_error((tex_format_known(format) && tex_type_known(type))
                 ? GL_INVALID_OPERATION : GL_INVALID_ENUM);
    return 0;
#else
    (void) format; (void) type;
    return 1;
#endif
}

/* ── Manual mip-chain uploads (glTexImage2D with level > 0) ────────────────
 * The DMP GLES2 driver accepts per-level uploads and tracks numLevels; that's
 * how OSG/OpenMW, gluBuild2DMipmaps and most desktop ports provide mipmaps
 * (they generate them on the CPU and upload every level). NovaGL used to
 * accept-and-ignore these, so such ports silently lost mipmapping entirely
 * (LOD pinned to 0 → shimmer/aliasing at distance).
 *
 * Strategy: level 0 allocates flat as before (we can't know a chain is
 * coming). The FIRST accepted level>0 upload promotes the storage to a full
 * C3D mip pyramid, carrying level 0 over; each level is converted/swizzled
 * with the normal upload machinery into its pyramid slice. LOD stays clamped
 * to the highest contiguous uploaded level (see apply_slot_params_to_tex), so
 * a partial chain never samples uninitialised memory. */
static void tex_image_manual_mip(GLuint bound, TexSlot *slot, GLint level, GLsizei width, GLsizei height,
                                 GLenum format, GLenum type, const GLvoid *pixels) {
    if (slot->evicted) nova_tex_ensure_resident(bound); /* need the pyramid resident */
    NOVA_TEXLOG("TIm id=%u lvl=%d %dx%d fmt=%04X alloc=%d solid=%d\n",
                bound, (int) level, (int) width, (int) height, (unsigned) format,
                slot->allocated, slot->is_solid_optimized);
    if (!slot->allocated || slot->is_cube || slot->is_solid_optimized || slot->is_vram) return;
    if (level > 7 || !pixels) return;
    slot->disk_src = NOVA_TEX_DISK_NONE; /* pyramid diverges from the disk copy */
    if (!tex_check_format_type(format, type)) return;
    {
        /* Per-level format switches are unsupported — but a RAM-saver-demoted
         * texture legitimately receives byte-source levels whose natural fmt
         * is RGBA8; the converting uploader below handles those. */
        GPU_TEXCOLOR level_fmt = gl_to_gpu_texfmt(format, type);
        int demoted_ok = (slot->fmt == GPU_RGBA4 || slot->fmt == GPU_RGB565) &&
                         (level_fmt == GPU_RGBA8 || level_fmt == GPU_RGB8) &&
                         saver_source_ok(format, type);
        if (level_fmt != slot->fmt && !demoted_ok) return;
    }
    if (slot->fmt == GPU_ETC1 || slot->fmt == GPU_ETC1A4) return; /* compressed chains: other path */

    /* The chain must line up with the POT pyramid NovaGL actually allocated.
     * When level 0 was NPOT-padded or >1024-downscaled the app's level dims
     * won't match — keep base-only rather than corrupt the pyramid. */
    int ew = slot->pot_w >> level;
    int eh = slot->pot_h >> level;
    if (ew < 8 || eh < 8) return;              /* PICA's 8px level floor */
    if (width != ew || height != eh) {
        NOVA_TEXLOG("TIm id=%u lvl=%d REJECT dims %dx%d != pyramid %dx%d (pot %dx%d)\n",
                    bound, (int) level, (int) width, (int) height, ew, eh, slot->pot_w, slot->pot_h);
        return;
    }

    if (!slot->has_mipmap) {
        /* Promote flat storage to a mip pyramid, preserving level 0. */
        C3D_Tex newtex;
        memset(&newtex, 0, sizeof(newtex));
        if (!C3D_TexInitMipmap(&newtex, (u16) slot->pot_w, (u16) slot->pot_h, slot->fmt)) {
            gl_set_error(GL_OUT_OF_MEMORY);
            return;
        }
        size_t l0_bytes = (size_t) slot->pot_w * (size_t) slot->pot_h * (size_t) gpu_texfmt_bpp(slot->fmt);
        memcpy(newtex.data, slot->tex.data, l0_bytes);
        GSPGPU_FlushDataCache(newtex.data, (u32) l0_bytes);
        /* Old flat storage may still be referenced by this frame's queued
         * draws — orphan it (nova_tex_gc_push copies the struct and zeroes
         * slot->tex), then install the pyramid. */
        nova_tex_gc_push(&slot->tex);
        slot->tex = newtex;
        slot->has_mipmap = 1;
        if (slot->mip_uploaded_mask == 0) slot->mip_uploaded_mask = 1; /* level 0 is live */
        /* The C3D_Tex data pointer changed under the same id — drop the
         * per-unit bind skip-cache or the GPU keeps sampling the orphan. */
        nova_invalidate_tex_bind(bound);
    }

    /* Convert+swizzle this level into its pyramid slice. upload_texture_pixels
     * only touches tex->data / tex->size, so a shim C3D_Tex windowed onto the
     * level region reuses the whole machinery (incl. the C3D_TexFlush range). */
    u32 lsize = 0;
    void *lptr = C3D_TexGetImagePtr(&slot->tex, slot->tex.data, level, &lsize);
    if (!lptr) return;
    C3D_Tex shim = slot->tex;
    shim.data = lptr;
    shim.size = lsize;
    shim.width = (u16) ew;
    shim.height = (u16) eh;
    upload_texture_pixels(&shim, slot->fmt, ew, eh, pixels, width, height,
                          0, 0, width, height, format, type, g.unpack_alignment);

    slot->mip_uploaded_mask |= (uint16_t) (1u << level);
    /* Extend the LOD window to cover the newly-contiguous levels. */
    apply_slot_params_to_tex(&slot->tex, slot);
}

void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const GLvoid *pixels) {
    /* Cube-map face targets route to the dedicated cube path. */
    if (cube_face_index(target) >= 0) {
        (void) border; (void) internalformat;
        tex_image_cube_face(target, level, width, height, format, type, pixels);
        return;
    }
    (void) target;
    (void) level;
    (void) border;
    (void) internalformat;
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[bound];

    /* Pre-swizzled cache stub: hosts that can't reach the bind point (e.g.
     * OSG's texture apply owns the upload) pass a 64-byte pixel buffer that
     * starts with "NVSWSTUB" + u32 cache hash instead of real texels. Load
     * the .nsw straight into the bound slot — no decode, no swizzle. 8-byte
     * magic makes an accidental match in real pixel data implausible. */
    if (level == 0 && pixels != NULL && width >= 4 && height >= 4) {
        const unsigned char *p = (const unsigned char *) pixels;
        if (memcmp(p, "NVSWSTUB", 8) == 0) {
            uint32_t hash;
            memcpy(&hash, p + 8, 4);
            if (!nova_texture_cache_load(hash, NULL, NULL)) {
                /* Memory pressure (or a transient SD hiccup): queue the slot
                 * for the swap-time self-heal retry instead of losing the
                 * texture forever (the host uploads exactly once). */
                nova_nsw_retry_push(bound, hash);
                static int warned = 0;
                if (warned < 16) {
                    printf("[NOVA] NVSWSTUB %08x: cache load FAILED (queued for retry)\n", (unsigned) hash);
                    warned++;
                }
            } else {
                slot->nsw_hash = hash;
            }
            return;
        }
    }

    /* Spec: border must be 0 in GL ES (and effectively in modern GL).
     * GL_INVALID_VALUE, no state change. */
    if (border != 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    if (level < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    /* Manual mip uploads (level > 0): route into the pyramid (DMP-driver
     * parity — OSG/OpenMW and gluBuild2DMipmaps provide mips exactly this
     * way). Falls back to accept-and-ignore when the chain can't line up
     * with the allocated POT pyramid; LOD clamping keeps sampling correct
     * either way. */
    if (level > 0) {
        tex_image_manual_mip(bound, slot, level, width, height, format, type, pixels);
        return;
    }
    /* ES 1.1: internalformat must equal format (GL_INVALID_OPERATION
     * otherwise). Desktop ports pass sized formats (GL_RGBA8, 3, 4...), so
     * we accept those as aliases instead of erroring — leniency keeps ports
     * working — but a *conflicting* combination (e.g. internal=GL_RGB with
     * format=GL_ALPHA) is genuinely a caller bug worth surfacing. */

    if (width <= 0 || height <= 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    /* Reject unsupported / mismatched (format,type) BEFORE touching pixels or
     * allocating — previously gl_to_gpu_texfmt silently aliased anything to
     * RGBA8, which over-read mismatched buffers and created a bogus texture. */
    if (!tex_check_format_type(format, type)) return;
    /* width/height > GL_MAX_TEXTURE_SIZE (1024) is auto-downscaled below by
     * default (a graceful fallback for oversized desktop atlases — better than a
     * missing texture on a constrained device). The spec-strict behaviour
     * (GL_INVALID_VALUE, no upload) is opt-in via -DNOVAGL_STRICT_MAX_TEXTURE_SIZE=1. */
#ifdef NOVAGL_STRICT_MAX_TEXTURE_SIZE
    if (width > 1024 || height > 1024) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
#endif

    /* Runtime content-addressed cache: hash the incoming pixels and serve a
     * previously-converted .nsw if one exists — skips the solid scan, the
     * Morton swizzle and mip generation, and places the texture VRAM-first.
     * A slot whose content CHANGES between definitions (video frames,
     * streaming atlases) is marked volatile after the first mismatch and
     * never hashed again — one wasted hash+store, then zero overhead. */
    uint32_t rt_hash = 0;
#ifndef NOVAGL_NO_RT_TEXCACHE
    if (pixels != NULL && !slot->rt_volatile && g_tex_cache_dir[0] != 0 && !s_rt_suppress) {
        rt_hash = nova_rt_content_hash(width, height, format, type, g.unpack_alignment,
                                       slot->generate_mipmap, pixels);
        if (slot->rt_last_hash != 0 && slot->rt_last_hash != rt_hash) {
            slot->rt_volatile = 1;
            slot->rt_last_hash = 0;
            rt_hash = 0;
        } else {
            slot->rt_last_hash = rt_hash;
        }
        if (rt_hash != 0 && nova_rt_try_load(rt_hash)) {
            NOVA_TEXLOG("TI  id=%u lvl=0 %dx%d fmt=%04X type=%04X CACHE-SERVED (gpu=%d pot=%dx%d mips=%d)\n",
                        bound, (int) width, (int) height, (unsigned) format, (unsigned) type,
                        (int) slot->fmt, slot->pot_w, slot->pot_h,
                        slot->has_mipmap ? slot->tex.maxLevel + 1 : 1);
            return; /* logical/orig dims restored from the stored header */
        }
        if (slot->rt_volatile)
            NOVA_TEXLOG("TI  id=%u marked VOLATILE (content changed between definitions)\n", bound);
    }
#endif

    GPU_TEXCOLOR gpu_fmt = gl_to_gpu_texfmt(format, type);

    int diag_idx = -1;
    if (s_diag_tex_count < NOVA_DIAG_TEX_LIMIT) {
        diag_idx = s_diag_tex_count++;
        printf("[NovaDiag] tex#%d glTexImage2D: tex_id=%u w=%d h=%d format=0x%04X type=0x%04X "
               "internal=0x%04X align=%d pixels=%p gpu_fmt=%d\n",
               diag_idx, (unsigned)bound, (int)width, (int)height,
               (unsigned)format, (unsigned)type, (unsigned)internalformat,
               (int)g.unpack_alignment, pixels, (int)gpu_fmt);
        diag_dump_teximage(diag_idx, width, height, format, type, pixels, g.unpack_alignment);
    }

    slot->orig_width = width;
    slot->orig_height = height;

    /* Single-colour textures are collapsed to an 8x8 stub to save VRAM. This is
     * ON by default (it is bit-exact for plain sampling, and the glTexSubImage2D
     * / glCopyTexSubImage2D paths now un-optimize a solid dest before writing,
     * so the previously-observable cases are handled). Turning it OFF
     * (-DNOVAGL_NO_SOLID_TEX_OPT=1) uploads real-size solids — more VRAM, which
     * on VRAM-tight scenes can fail later texture allocations (= missing
     * textures / holes), so keep it on unless you have a reason. */
#ifndef NOVAGL_NO_SOLID_TEX_OPT
    int is_solid = is_texture_solid(pixels, width, height, format, type, g.unpack_alignment);
#else
    int is_solid = 0;
#endif

    int target_w = width;
    int target_h = height;

    if (is_solid) {
        target_w = 8; // Сжимаем до аппаратного минимума 3DS
        target_h = 8;
        slot->is_solid_optimized = 1;
    } else {
        slot->is_solid_optimized = 0;
        tex_apply_downscale(width, height, &target_w, &target_h);
    }

    int pot_w = nova_next_pow2(target_w);
    int pot_h = nova_next_pow2(target_h);
    if (pot_w < 8) pot_w = 8;
    if (pot_h < 8) pot_h = 8;

    /* Re-definition ALWAYS orphans the old storage — even when format and
     * size match. Overwriting the texel data in place corrupts queued draws
     * that still sample the old image this frame (see tex_gc_push above).
     * Fresh linearAlloc per re-upload; the old block is reclaimed once the
     * frame completes. */
    if (slot->allocated) {
        free_texture_storage(slot);
    }

    /* RAM saver: demote big byte-source colour textures to 16 bpp. Textures
     * defined with pixels == NULL are render-target candidates (FBO colour
     * attachments) and keep RGBA8; solid-collapsed stubs are 8x8 anyway.
     * The alpha scan only runs when a demotion would actually happen (saver
     * on, RGBA8, size over the threshold) — checked by probing with 0. */
    if (pixels && !is_solid && saver_would_demote(gpu_fmt, format, type, target_w, target_h)) {
        int all_opaque = saver_source_all_opaque(format, pixels, width, height, g.unpack_alignment);
        gpu_fmt = saver_demote_fmt(gpu_fmt, format, type, target_w, target_h, all_opaque);
    }

    slot->fmt = gpu_fmt;
    /* Base-format rule marker for apply_gpu_state's TEV override (context.h). */
    slot->alpha_only = (format == GL_ALPHA);
    // Оставляем логический размер оригинальным, чтобы glGet и UV-координаты работали корректно
    slot->width = is_solid ? width : target_w;
    slot->height = is_solid ? height : target_h;

    // Decide up-front whether this texture needs a mip pyramid. Arx sets
    // GL_GENERATE_MIPMAP before glTexImage2D (OpenGL 1.4 semantics) when it
    // wants auto-generated mips, otherwise it pins GL_TEXTURE_MAX_LEVEL=0.
    // is_solid textures stay 8x8 — never worth mipping.
    // C3D_TexGenerateMipmap can only downscale GPU_RGBA8 / GPU_RGB8 — for every
    // other PICA format its inner switch hits `default: break`, so the mip
    // levels are left as uninitialised linearAlloc memory (garbage at distance)
    // while we still burn CPU walking the empty downscale loop. gl_to_gpu_texfmt
    // only ever yields RGBA8 of those two (GL_RGB+UB also maps to RGBA8), so in
    // practice this gates on RGBA8. Mip pyramids for 16-/8-bit formats would
    // need custom tiled (Morton) downscalers — TODO, see C3Di_DownscaleRGBA8.
    //
    // Also require min dimension >= 16: C3D_TexCalcMaxLevel returns 0 below
    // that (8x8 -> level 0 only), so a sub-16 "mipmapped" texture has no real
    // pyramid to generate and shouldn't claim has_mipmap.
    /* Formats the patched citro3d's C3D_TexGenerateMipmap can downscale —
     * see glGenerateMipmap for the full note. L4/A4 stay out (two texels
     * per byte), as do the compressed formats. */
    int fmt_mipmappable = (gpu_fmt == GPU_RGBA8 || gpu_fmt == GPU_RGB8 ||
                           gpu_fmt == GPU_RGB565 || gpu_fmt == GPU_RGBA5551 ||
                           gpu_fmt == GPU_RGBA4 || gpu_fmt == GPU_LA8 ||
                           gpu_fmt == GPU_L8 || gpu_fmt == GPU_A8 ||
                           gpu_fmt == GPU_LA4);
    int want_mips = slot->generate_mipmap && fmt_mipmappable && !is_solid &&
                    pot_w >= 16 && pot_h >= 16;

    /* (The old "mip-state changed → re-init" check is gone: re-definition
     * orphans unconditionally above, so the slot is never allocated here.) */
    if (!slot->allocated) {
        bool ok = want_mips
            ? C3D_TexInitMipmap(&slot->tex, pot_w, pot_h, gpu_fmt)
            : C3D_TexInit(&slot->tex, pot_w, pot_h, gpu_fmt);
        if (!ok) {
            /* Same pressure protocol as the .nsw loader / vbo_alloc_storage:
             * collect every deferred-free bucket and retry once before
             * declaring OOM (GUI/font atlases die in cell-transition storms
             * otherwise, and the host never re-uploads after a silent fail). */
            nova_emergency_reclaim();
            ok = want_mips
                ? C3D_TexInitMipmap(&slot->tex, pot_w, pot_h, gpu_fmt)
                : C3D_TexInit(&slot->tex, pot_w, pot_h, gpu_fmt);
        }
        if (!ok) {
            /* LRU escape hatch: the reclaim above only collects what is
             * already queued for free. If cold disk-backed textures still
             * hold the arena, evict enough of them for THIS texture (plus
             * slack for 0x1000-aligned fragmentation) and retry once more
             * before declaring OOM. Evictability is texture.c's own gate -
             * disk-backed, old enough, not bound/attached - never widened
             * here; min_age=2 only, so a few frames of history suffice on
             * this emergency path. nova_tex_evict_slot defers the actual
             * free through the tex GC, so collect before the final try
             * (the drain in nova_emergency_reclaim already retired every
             * queued command list, so nothing can still be reading them). */
            uint32_t evict_mips = 1;
            unsigned int need;
            if (want_mips) {
                int w = pot_w, h = pot_h;
                while (evict_mips < 8 && w >= 8 && h >= 8) {
                    w >>= 1; h >>= 1; evict_mips++;
                }
            }
            need = (unsigned int) nova_texcache_total_size(pot_w, pot_h,
                                                           gpu_fmt, evict_mips)
                   + 256u * 1024u;
            if (nova_tex_evict_pass(need, 2) != 0) {
                nova_emergency_reclaim(); /* drain + collect the evicted tex */
                ok = want_mips
                    ? C3D_TexInitMipmap(&slot->tex, pot_w, pot_h, gpu_fmt)
                    : C3D_TexInit(&slot->tex, pot_w, pot_h, gpu_fmt);
            }
        }
        if (!ok) {
            /* Silent before: a texture whose VRAM allocation failed kept the
             * GL_OUT_OF_MEMORY error only, the app never re-uploaded, and the
             * GPU then sampled whatever was in that VRAM (colour speckle that
             * looks like a decode bug).  Say it out loud in the texlog. */
            nova_stat_tex_oom++;
            NOVA_TEXLOG("TI  id=%u lvl=0 %dx%d fmt=%04X type=%04X OOM pot=%dx%d gpu=%d\n",
                        bound, (int) width, (int) height, (unsigned) format, (unsigned) type,
                        pot_w, pot_h, (int) gpu_fmt);
            gl_set_error(GL_OUT_OF_MEMORY);
            return;
        }
        slot->allocated = 1;
        slot->has_mipmap = want_mips;
        /* Fresh storage: an EVICTED slot being redefined is resident again,
         * and no disk copy describes the new bytes yet (the rt store at the
         * end of this function re-marks it once enqueued). */
        slot->evicted = 0;
        slot->disk_src = NOVA_TEX_DISK_NONE;
        slot->last_used_frame = (uint32_t) g.frame_index;
    }
    slot->mip_uploaded_mask = 1; /* base level defined below; grows via
                                  * generation or manual level uploads */

    slot->pot_w = pot_w;
    slot->pot_h = pot_h;
    apply_slot_params_to_tex(&slot->tex, slot);

    // УМНАЯ ЗАГРУЗКА
    if (is_solid) {
        upload_solid_texture(&slot->tex, gpu_fmt, pixels, format, type);
    } else {
        const GLvoid *upload_pixels = pixels;

        void *transient_staging = NULL; /* set only for a downscaled upload */
        GLint upload_alignment = g.unpack_alignment;
        if ((width != target_w || height != target_h) && pixels) {
            /* The downscale must respect the SOURCE texel layout (the demoted
             * gpu format says nothing about it): GL_RGB rows are 3 bytes per
             * texel and pad to the unpack alignment; reading them as RGBA8
             * words shredded every non-RGBA splash screen into stripes. */
            int comps;
            switch (format) {
                case GL_RGB: case GL_BGR: comps = 3; break;
                case GL_LUMINANCE_ALPHA: comps = 2; break;
                case GL_LUMINANCE: case GL_ALPHA:
                case GL_LUMINANCE_ALPHA4_NOVA: comps = 1; break;
                default:
                    comps = (type == GL_UNSIGNED_SHORT_5_6_5 ||
                             type == GL_UNSIGNED_SHORT_4_4_4_4 ||
                             type == GL_UNSIGNED_SHORT_5_5_5_1) ? 2 : 4;
                    break;
            }
            if (type != GL_UNSIGNED_BYTE) comps = 2; /* packed shorts */

            int src_stride = row_stride_bytes(width, comps, g.unpack_alignment);
            int need = target_w * target_h * comps;
            void *temp_pixels = get_tex_staging(need);
            if (!temp_pixels) {
                transient_staging = malloc((size_t) need);
                temp_pixels = transient_staging;
            }
            if (temp_pixels) {
                if (type == GL_UNSIGNED_BYTE) {
                    /* Byte channels: proper box filter (area average). */
                    tex_box_downscale_bytes((uint8_t *) temp_pixels,
                                            (const uint8_t *) pixels,
                                            width, height, src_stride,
                                            target_w, target_h, comps);
                } else {
                    /* Packed-short sources (565/4444/5551): channel averaging
                     * needs an unpack step — keep the old nearest-neighbour
                     * texel copy for these rare uploads. */
                    uint8_t *dst_bytes = (uint8_t *) temp_pixels;
                    const uint8_t *src_bytes = (const uint8_t *) pixels;
                    for (int y = 0; y < target_h; y++) {
                        const uint8_t *src_row = src_bytes + (size_t) (y * height / target_h) * src_stride;
                        uint8_t *dst_row = dst_bytes + (size_t) y * target_w * comps;
                        for (int x = 0; x < target_w; x++) {
                            const uint8_t *s = src_row + (size_t) (x * width / target_w) * comps;
                            for (int c = 0; c < comps; c++) dst_row[x * comps + c] = s[c];
                        }
                    }
                }
                upload_pixels = temp_pixels;
                upload_alignment = 1; /* staging rows are tightly packed */
            }
        }

        upload_texture_pixels(&slot->tex, gpu_fmt, pot_w, pot_h, upload_pixels, target_w, target_h, 0, 0, target_w,
                              target_h, format, type, upload_alignment);
        /* The persistent tex_staging is owned by global state (nothing to free);
         * a transient over-cap buffer, if used, is freed here. */
        if (transient_staging) free(transient_staging);
    }

    // Auto-generate mip levels 1..N for the freshly-uploaded level 0.
    if (slot->has_mipmap && !is_solid) {
        C3D_TexGenerateMipmap(&slot->tex, GPU_TEXFACE_2D);
        slot->mip_uploaded_mask = (uint16_t) ((1u << (slot->tex.maxLevel + 1)) - 1u);
        // Re-apply filter/LOD: max_level may need to reflect the actual pyramid depth now.
        apply_slot_params_to_tex(&slot->tex, slot);
    }

    NOVA_TEXLOG("TI  id=%u lvl=0 %dx%d fmt=%04X type=%04X -> gpu=%d tgt=%dx%d pot=%dx%d mips=%d genmip=%d solid=%d\n",
                bound, (int) width, (int) height, (unsigned) format, (unsigned) type,
                (int) slot->fmt, slot->width, slot->height, slot->pot_w, slot->pot_h,
                slot->has_mipmap ? slot->tex.maxLevel + 1 : 1,
                slot->generate_mipmap, slot->is_solid_optimized);

#ifndef NOVAGL_NO_RT_TEXCACHE
    /* The converted texel data (level 0 + any generated mips) is final —
     * persist it so the next boot skips this entire path. Async: memcpy'd
     * blob, low-priority worker does the SD write. Also makes the slot LRU-
     * evictable (once the write commits — nova_rt_store_committed gates). */
    if (rt_hash != 0) {
        nova_rt_enqueue_store(slot, rt_hash);
        slot->disk_hash = rt_hash;
        slot->disk_src = NOVA_TEX_DISK_RT;
    }
#endif

    if (diag_idx >= 0) {
        printf("[NovaDiag] tex#%d settled: slot->{width=%d height=%d orig=%dx%d pot=%dx%d fmt=%d "
               "solid=%d} wrap=(s=0x%X t=0x%X) filter=(min=0x%X mag=0x%X)\n",
               diag_idx, slot->width, slot->height, slot->orig_width, slot->orig_height,
               slot->pot_w, slot->pot_h, (int)slot->fmt, slot->is_solid_optimized,
               (unsigned)slot->wrap_s, (unsigned)slot->wrap_t,
               (unsigned)slot->min_filter, (unsigned)slot->mag_filter);

        // Dump SWIZZLED contents of the C3D_Tex so we can compare against the raw input.
        // If raw is readable in GIMP but this swizzled dump (de-swizzled offline) is garbled,
        // the bug is inside upload_page_*. If both look correct, the bug is at draw/UV time.
        if (slot->allocated && slot->tex.data) {
            int bpp = gpu_texfmt_bpp(slot->fmt);
            size_t bytes = (size_t)slot->pot_w * (size_t)slot->pot_h * (size_t)bpp;
            char spath[256];
            snprintf(spath, sizeof(spath),
                     "sdmc:/3ds/arxlibertatis/nova_dump/tex%02d_SWIZZLED_%dx%d_bpp%d.bin",
                     diag_idx, slot->pot_w, slot->pot_h, bpp);
            FILE *sf = fopen(spath, "wb");
            if (sf) {
                fwrite(slot->tex.data, bytes, 1, sf);
                fclose(sf);
                printf("[NovaDiag] tex#%d swizzled dump: %zu bytes -> %s\n",
                       diag_idx, bytes, spath);
            }
        }
    }
}

void glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height,
                     GLenum format, GLenum type, const GLvoid *pixels) {
    (void) target;
    /* See glTexImage2D: only level 0 is stored; manual mip uploads are
     * accepted-and-ignored so they can't corrupt the base level. */
    if (level < 0 || width < 0 || height < 0 || xoffset < 0 || yoffset < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    if (level > 0) return;
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[bound];
    /* Evicted by the LRU layer? Reload the base image first — the sub-update
     * needs the surrounding texels. */
    if (slot->evicted) nova_tex_ensure_resident(bound);
    if (!slot->allocated) {
        /* Spec: texture has no defined image to update. */
        gl_set_error(GL_INVALID_OPERATION);
        return;
    }
    /* CPU write into the storage — the disk copy no longer matches; a
     * volatile-updated texture must not be evicted-and-restored to stale
     * bytes. (RAM_SAVING may later re-spill the settled content.) */
    slot->disk_src = NOVA_TEX_DISK_NONE;
    /* Cube faces aren't sub-updatable through this 2D path — slot->tex.data is
     * the C3D_TexCube pointer for a cube, so the 2D Morton writes below would
     * corrupt the cube struct. Cube faces are upload-once via glTexImage2D.
     * (A full cube sub-update path can be added later if a port needs it.) */
    if (slot->is_cube || cube_face_index(target) >= 0) {
        gl_set_error(GL_INVALID_OPERATION);
        return;
    }
    /* Spec: the sub-rectangle must lie within the texture's defined dimensions
     * (the original glTexImage2D width/height); otherwise GL_INVALID_VALUE. */
    if ((GLint)(xoffset + width) > slot->orig_width ||
        (GLint)(yoffset + height) > slot->orig_height) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    if (!tex_check_format_type(format, type)) return;
    if (!pixels) return;

    NOVA_TEXLOG("TS  id=%u %d,%d %dx%d fmt=%04X type=%04X\n",
                bound, (int) xoffset, (int) yoffset, (int) width, (int) height,
                (unsigned) format, (unsigned) type);

    // If game wanna draw on full tex -> uncompressing it.
    if (slot->is_solid_optimized) {
        C3D_Tex old_tex = slot->tex;

        int full_target_w = slot->orig_width;
        int full_target_h = slot->orig_height;
        if (full_target_w > 1024 || full_target_h > 1024) {
            float sw = 1024.0f / full_target_w;
            float sh = 1024.0f / full_target_h;
            float s = (sw < sh) ? sw : sh;
            full_target_w = (int) (full_target_w * s);
            full_target_h = (int) (full_target_h * s);
        }

        int full_pot_w = nova_next_pow2(full_target_w);
        int full_pot_h = nova_next_pow2(full_target_h);
        if (full_pot_w < 8) full_pot_w = 8;
        if (full_pot_h < 8) full_pot_h = 8;

        C3D_Tex new_tex;
        if (C3D_TexInit(&new_tex, full_pot_w, full_pot_h, slot->fmt)) {
            // Заливаем новую текстуру старым цветом
            int bpp = gpu_texfmt_bpp(slot->fmt);
            if (bpp == 4) {
                uint32_t col = ((uint32_t *) old_tex.data)[0];
                for (int i = 0; i < full_pot_w * full_pot_h; i++) ((uint32_t *) new_tex.data)[i] = col;
            } else if (bpp == 2) {
                uint16_t col = ((uint16_t *) old_tex.data)[0];
                for (int i = 0; i < full_pot_w * full_pot_h; i++) ((uint16_t *) new_tex.data)[i] = col;
            } else {
                uint8_t col = ((uint8_t *) old_tex.data)[0];
                memset(new_tex.data, col, full_pot_w * full_pot_h);
            }

            /* Deferred delete via the texture GC — the old gspWaitForP3D
             * here didn't even flush the still-CPU-side command buffer
             * (no FrameSplit), so it stalled without protecting anything.
             * The GC keeps the old storage alive until the frame's queued
             * draws have executed. */
            nova_tex_gc_push(&old_tex);
            nova_invalidate_tex_bind((GLuint) (slot - g.textures));

            slot->tex = new_tex;
            slot->pot_w = full_pot_w;
            slot->pot_h = full_pot_h;
            slot->width = full_target_w;
            slot->height = full_target_h;
            slot->is_solid_optimized = 0;
            apply_slot_params_to_tex(&slot->tex, slot);
        }
    }

    float scale_x = slot->orig_width > 0 ? ((float) slot->width / (float) slot->orig_width) : 1.0f;
    float scale_y = slot->orig_height > 0 ? ((float) slot->height / (float) slot->orig_height) : 1.0f;
    float step_x = slot->width > 0 ? ((float) slot->orig_width / (float) slot->width) : 1.0f;
    float step_y = slot->height > 0 ? ((float) slot->orig_height / (float) slot->height) : 1.0f;

    int real_xoffset = (int) (xoffset * scale_x);
    int real_yoffset = (int) (yoffset * scale_y);
    int real_width = (int) (width * scale_x);
    int real_height = (int) (height * scale_y);
    if (real_width < 1) real_width = 1;
    if (real_height < 1) real_height = 1;

    if (slot->fmt == GPU_RGBA8) {
        int row_stride = row_stride_bytes(width, (format == GL_RGB || format == GL_BGR) ? 3 : 4, g.unpack_alignment);
        uint32_t *tex_data = (uint32_t *) slot->tex.data;

        for (int y = 0; y < real_height; y++) {
            int src_y = (int) (y * step_y);
            if (src_y >= height) src_y = height - 1;
            const uint8_t *row = (const uint8_t *) pixels + src_y * row_stride;
            int dy = real_yoffset + y;

            for (int x = 0; x < real_width; x++) {
                int src_x = (int) (x * step_x);
                if (src_x >= width) src_x = width - 1;
                int dx = real_xoffset + x;
                if (dx < 0 || dy < 0 || dx >= slot->pot_w || dy >= slot->pot_h) continue;

                uint32_t out_pixel;
                if (format == GL_RGB) {
                    const uint8_t *px = row + src_x * 3;
                    out_pixel = ((uint32_t) px[0] << 24) | ((uint32_t) px[1] << 16) | ((uint32_t) px[2] << 8) | 0xFFu;
                } else if (format == GL_BGR) {
                    const uint8_t *px = row + src_x * 3;
                    out_pixel = ((uint32_t) px[2] << 24) | ((uint32_t) px[1] << 16) | ((uint32_t) px[0] << 8) | 0xFFu;
                } else if (format == GL_BGRA) {
                    const uint8_t *px = row + src_x * 4;
                    out_pixel = ((uint32_t) px[2] << 24) | ((uint32_t) px[1] << 16) | ((uint32_t) px[0] << 8) | (
                                    uint32_t) px[3];
                } else {
                    const uint8_t *px = row + src_x * 4;
                    out_pixel = ((uint32_t) px[0] << 24) | ((uint32_t) px[1] << 16) | ((uint32_t) px[2] << 8) | (
                                    uint32_t) px[3];
                }
                tex_data[morton_offset_local(dx, dy, slot->pot_w, slot->pot_h)] = out_pixel;
            }
        }
        C3D_TexFlush(&slot->tex);
    } else if (slot->fmt == GPU_RGB8) {
        /* 24-bit page: 3 bytes/texel in PICA order B,G,R. */
        int comps = (format == GL_RGB || format == GL_BGR) ? 3 : 4;
        int bgr_src = (format == GL_BGR || format == GL_BGRA);
        int row_stride = row_stride_bytes(width, comps, g.unpack_alignment);
        uint8_t *tex_data = (uint8_t *) slot->tex.data;

        for (int y = 0; y < real_height; y++) {
            int src_y = (int) (y * step_y);
            if (src_y >= height) src_y = height - 1;
            const uint8_t *row = (const uint8_t *) pixels + src_y * row_stride;
            int dy = real_yoffset + y;

            for (int x = 0; x < real_width; x++) {
                int src_x = (int) (x * step_x);
                if (src_x >= width) src_x = width - 1;
                int dx = real_xoffset + x;
                if (dx < 0 || dy < 0 || dx >= slot->pot_w || dy >= slot->pot_h) continue;

                const uint8_t *p = row + src_x * comps;
                uint8_t r, g_c, b;
                if (bgr_src) { b = p[0]; g_c = p[1]; r = p[2]; }
                else         { r = p[0]; g_c = p[1]; b = p[2]; }
                uint8_t *o = tex_data + (size_t) morton_offset_local(dx, dy, slot->pot_w, slot->pot_h) * 3;
                o[0] = b; o[1] = g_c; o[2] = r;
            }
        }
        C3D_TexFlush(&slot->tex);
    } else if ((slot->fmt == GPU_RGBA4 || slot->fmt == GPU_RGB565 || slot->fmt == GPU_RGBA5551) &&
               saver_source_ok(format, type)) {
        /* Sub-update of a RAM-saver-demoted texture: convert byte-source
         * texels to the demoted 16-bit format on the fly. */
        int comps = (format == GL_RGB || format == GL_BGR) ? 3 : 4;
        int row_stride = row_stride_bytes(width, comps, g.unpack_alignment);
        uint16_t *tex_data = (uint16_t *) slot->tex.data;

        for (int y = 0; y < real_height; y++) {
            int src_y = (int) (y * step_y);
            if (src_y >= height) src_y = height - 1;
            const uint8_t *row = (const uint8_t *) pixels + src_y * row_stride;
            int dy = real_yoffset + y;

            for (int x = 0; x < real_width; x++) {
                int src_x = (int) (x * step_x);
                if (src_x >= width) src_x = width - 1;
                int dx = real_xoffset + x;
                if (dx < 0 || dy < 0 || dx >= slot->pot_w || dy >= slot->pot_h) continue;

                tex_data[morton_offset_local(dx, dy, slot->pot_w, slot->pot_h)] =
                    saver_read_pack16(slot->fmt, format, row + src_x * comps, dx, dy);
            }
        }
        C3D_TexFlush(&slot->tex);
    } else if (gpu_texfmt_bpp(slot->fmt) == 2) {
        /* GL_ALPHA feeding an LA8 page is a 1-byte/texel source (expanded to
         * (0xFF<<8)|A below); everything else here is a genuine 2-byte texel. */
        int src_bpp = (slot->fmt == GPU_LA8 && format == GL_ALPHA) ? 1 : 2;
        int row_stride = row_stride_bytes(width, src_bpp, g.unpack_alignment);

        if (xoffset == 0 && yoffset == 0 &&
            width == slot->orig_width && height == slot->orig_height &&
            slot->width == slot->orig_width && slot->height == slot->orig_height &&
            row_stride == width * 2 && slot->fmt != GPU_LA8) {
            swizzle_16bit((uint16_t *) slot->tex.data, (const uint16_t *) pixels,
                          width, height, slot->pot_w, slot->pot_h);
        } else {
            uint16_t *tex_data = (uint16_t *) slot->tex.data;
            for (int y = 0; y < real_height; y++) {
                int src_y = (int) (y * step_y);
                if (src_y >= height) src_y = height - 1;
                const uint8_t *row = (const uint8_t *) pixels + src_y * row_stride;
                int dy = real_yoffset + y;
                for (int x = 0; x < real_width; x++) {
                    int src_x = (int) (x * step_x);
                    if (src_x >= width) src_x = width - 1;
                    int dx = real_xoffset + x;
                    if (dx < 0 || dy < 0 || dx >= slot->pot_w || dy >= slot->pot_h) continue;

                    uint16_t val;
                    const uint8_t *sp = row + src_x * src_bpp;
                    if (src_bpp == 1)
                        val = 0xFF00u | sp[0];                   /* alpha-only, L opaque */
                    else if (slot->fmt == GPU_LA8)
                        val = ((uint16_t) sp[0] << 8) | sp[1];   /* [L,A] -> (L<<8)|A, see upload_page_16bit */
                    else
                        memcpy(&val, sp, sizeof(uint16_t));       /* packed short, layouts match */
                    // И здесь убран переворот
                    tex_data[morton_offset_local(dx, dy, slot->pot_w, slot->pot_h)] = val;
                }
            }
        }
        C3D_TexFlush(&slot->tex);
    } else {
        int row_stride = row_stride_bytes(width, 1, g.unpack_alignment);
        uint8_t *tex_data = (uint8_t *) slot->tex.data;
        for (int y = 0; y < real_height; y++) {
            int src_y = (int) (y * step_y);
            if (src_y >= height) src_y = height - 1;
            const uint8_t *row = (const uint8_t *) pixels + src_y * row_stride;
            int dy = real_yoffset + y;
            for (int x = 0; x < real_width; x++) {
                int src_x = (int) (x * step_x);
                if (src_x >= width) src_x = width - 1;
                int dx = real_xoffset + x;
                if (dx < 0 || dy < 0 || dx >= slot->pot_w || dy >= slot->pot_h) continue;
                tex_data[morton_offset_local(dx, dy, slot->pot_w, slot->pot_h)] = row[src_x];
            }
        }
        C3D_TexFlush(&slot->tex);
    }

    /* GL 1.4 / ES 1.1 GL_GENERATE_MIPMAP semantics: mip levels regenerate on
     * ANY modification of level 0, including subimage updates. Without this,
     * a texture-atlas update leaves stale mips that bleed old pixels at
     * distance. */
    if (slot->has_mipmap && slot->generate_mipmap) {
        C3D_TexGenerateMipmap(&slot->tex, GPU_TEXFACE_2D);
    }
}

/* GL3-style explicit mipmap generation. NovaGL builds mip levels at
 * glTexImage2D time when GL_GENERATE_MIPMAP is enabled, so here we only need to
 * validate the target. (Full on-demand regeneration could be added later.) */
void glGenerateMipmap(GLenum target) {
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) {
        gl_set_error(GL_INVALID_ENUM);
        return;
    }
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[bound];
    if (slot->evicted) nova_tex_ensure_resident(bound);
    if (!slot->allocated) return;
    slot->disk_src = NOVA_TEX_DISK_NONE; /* regenerated mips diverge from disk */
    /* If the texture already owns a mip pyramid (allocated via C3D_TexInitMipmap)
     * and the format is HW-downscalable, regenerate levels 1..N from the current
     * level 0 — this is the real on-demand path (e.g. after glTexSubImage2D
     * changed the base level). Without an existing pyramid there is nothing to
     * write into (and PICA texture memory isn't cheaply readable to re-init), so
     * just arm GL_GENERATE_MIPMAP for the next upload as a best effort. */
    /* The patched citro3d in this tree downscales every sampleable format, not
     * just RGBA8/RGB8 (source/texture.c C3D_TexGenerateMipmap) — so RAM-saver
     * demoted RGB565/RGBA4/RGBA5551 textures and L8/A8/LA8/LA4 fonts finally
     * get real mip chains instead of being left aliasing at distance. L4/A4 are
     * still excluded: two texels share a byte and there is no in-place quad
     * average for them. Against an unpatched citro3d the extra formats are
     * no-ops that leave levels untouched, which the mip_uploaded_mask clamp
     * below already handles. */
    int fmt_gen_ok = (slot->fmt == GPU_RGBA8 || slot->fmt == GPU_RGB8 ||
                      slot->fmt == GPU_RGB565 || slot->fmt == GPU_RGBA5551 ||
                      slot->fmt == GPU_RGBA4 || slot->fmt == GPU_LA8 ||
                      slot->fmt == GPU_L8 || slot->fmt == GPU_A8 ||
                      slot->fmt == GPU_LA4);
    if (slot->has_mipmap && fmt_gen_ok && !slot->is_cube) {
        C3D_TexGenerateMipmap(&slot->tex, GPU_TEXFACE_2D);
        apply_slot_params_to_tex(&slot->tex, slot);
    } else {
        slot->generate_mipmap = 1;
        /* We could NOT fill levels 1..N: citro3d's C3D_TexGenerateMipmap only
         * implements the RGBA8/RGB8 downscalers and silently leaves every other
         * format's levels uninitialised (source/texture.c — the switch has no
         * case for the 16-bit formats). If such a texture already owns a
         * pyramid, MAX_LOD would still be its physical depth and PICA would
         * sample that uninitialised memory at distance (garbage tiling). Pin the
         * uploaded-level mask to "level 0 only" so the LOD clamp in
         * apply_slot_params_to_tex holds sampling at the base level. Only for
         * mask==0 (legacy uploads that never tracked levels) — a real manual mip
         * chain has its own mask and must keep it. */
        if (slot->has_mipmap && slot->mip_uploaded_mask == 0) {
            slot->mip_uploaded_mask = 1;
            apply_slot_params_to_tex(&slot->tex, slot);
            nova_tex_params_changed(bound);
        }
    }
}

/* Desktop-GL texture readback. PICA200 texture memory is Morton-tiled in VRAM
 * and not cheaply/portably readable here; these are no-op stubs so gl3 readback
 * paths (needToReadBackTextures == false on this profile) link and run. */
void glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels) {
    (void)target; (void)level; (void)format; (void)type; (void)pixels;
}

void glGetCompressedTexImage(GLenum target, GLint level, GLvoid *pixels) {
    (void)target; (void)level; (void)pixels;
}

/* ---- per-level texture queries ----
 * Mirrors the DMP CTR driver's tx_getTexLevelParameter (texmanager.c): width
 * and height are the LOGICAL level-0 dimensions shifted down by `level`, and
 * the internal format is reported as the GL enum the storage corresponds to.
 * NovaGL answers from its own slot bookkeeping; the POT padding it applies
 * internally is invisible to GL, so `width`/`height` (not pot_w/pot_h) are the
 * right source. */
#ifndef GL_TEXTURE_WIDTH
#define GL_TEXTURE_WIDTH            0x1000
#define GL_TEXTURE_HEIGHT           0x1001
#define GL_TEXTURE_INTERNAL_FORMAT  0x1003
#define GL_TEXTURE_BORDER           0x1005
#endif
#ifndef GL_TEXTURE_DEPTH
#define GL_TEXTURE_DEPTH            0x8071
#endif
#ifndef GL_TEXTURE_COMPRESSED
#define GL_TEXTURE_COMPRESSED       0x86A1
#endif
#ifndef GL_RGB565
#define GL_RGB565                   0x8D62
#endif
#ifndef GL_RGBA4
#define GL_RGBA4                    0x8056
#endif

static GLint tex_level_param(GLenum target, GLint level, GLenum pname, int *ok) {
    *ok = 1;
    if (target != GL_TEXTURE_2D &&
        !(target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)) {
        gl_set_error(GL_INVALID_ENUM); *ok = 0; return 0;
    }
    if (level < 0) { gl_set_error(GL_INVALID_VALUE); *ok = 0; return 0; }

    GLuint bound = active_bound_texture();
    const TexSlot *slot = (bound > 0 && bound < NOVA_MAX_TEXTURES) ? &g.textures[bound] : NULL;
    if (!slot || !slot->allocated) {
        /* No storage: GL reports a zero-sized level rather than erroring. */
        switch (pname) {
            case GL_TEXTURE_WIDTH: case GL_TEXTURE_HEIGHT: case GL_TEXTURE_DEPTH:
            case GL_TEXTURE_BORDER: case GL_TEXTURE_COMPRESSED:
                return 0;
            case GL_TEXTURE_INTERNAL_FORMAT:
                return GL_RGBA;
            default:
                gl_set_error(GL_INVALID_ENUM); *ok = 0; return 0;
        }
    }

    switch (pname) {
        case GL_TEXTURE_WIDTH:  return slot->width  >> level;
        case GL_TEXTURE_HEIGHT: return slot->height >> level;
        case GL_TEXTURE_DEPTH:  return 0;
        case GL_TEXTURE_BORDER: return 0;
        case GL_TEXTURE_COMPRESSED:
            return (slot->fmt == GPU_ETC1 || slot->fmt == GPU_ETC1A4) ? 1 : 0;
        case GL_TEXTURE_INTERNAL_FORMAT:
            switch (slot->fmt) {
                case GPU_RGBA8:    return GL_RGBA;
                case GPU_RGB8:     return GL_RGB;
                case GPU_RGBA5551: return GL_RGB5_A1;
                case GPU_RGB565:   return GL_RGB565;
                case GPU_RGBA4:    return GL_RGBA4;
                case GPU_LA8:      return GL_LUMINANCE_ALPHA;
                case GPU_L8:       return GL_LUMINANCE;
                case GPU_A8:       return GL_ALPHA;
                case GPU_LA4:      return GL_LUMINANCE_ALPHA;
                default:           return GL_RGBA;
            }
        default:
            gl_set_error(GL_INVALID_ENUM); *ok = 0; return 0;
    }
}

void glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params) {
    if (!params) return;
    int ok;
    GLint v = tex_level_param(target, level, pname, &ok);
    if (ok) params[0] = v;
}

void glGetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat *params) {
    if (!params) return;
    int ok;
    GLint v = tex_level_param(target, level, pname, &ok);
    if (ok) params[0] = (GLfloat) v;
}

/* A parameter change on a texture that is CURRENTLY bound must reach the
 * GPU: apply_slot_params_to_tex only rewrites the C3D_Tex struct, and the
 * per-unit bind skip-cache would swallow the re-bind — the PICA keeps
 * sampling with the OLD filter/wrap/LOD word until some other texture
 * rotates through the unit. mce-style engines (RE4) toggle NEAREST<->LINEAR
 * per draw on the same texture id, so "whichever filter the first draw
 * emitted" stuck permanently — the blurry-ground class of bug. Flush the
 * open batch first (already-queued draws keep the old params, in command
 * order), then force the next draw to re-emit the bind. */
static void nova_tex_params_changed(GLuint id) {
    for (int u = 0; u < 3; u++) { /* 3 = PICA texture units (bind skip-cache size) */
        if (g.bound_texture[u] == id) {
            nova_batch_flush();
            nova_invalidate_tex_bind(id);
            return;
        }
    }
}

void glTexParameteri(GLenum target, GLenum pname, GLint param) {
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) {
        gl_set_error(GL_INVALID_ENUM);
        return;
    }
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[bound];

    /* Spec: invalid enum values are GL_INVALID_ENUM and must NOT modify
     * state. Previously garbage params were stored verbatim and silently
     * decoded as NEAREST / REPEAT downstream.
     *
     * Unchanged-value early-outs: the fast3d backend re-applies sampler
     * params unconditionally per draw flush (per-texture state has no
     * reliable cross-draw cache on its side), so the common case here is
     * "same value again" — skip the apply_slot_params_to_tex recompute. */
    switch (pname) {
        case GL_TEXTURE_MIN_FILTER:
            switch (param) {
                case GL_NEAREST: case GL_LINEAR:
                case GL_NEAREST_MIPMAP_NEAREST: case GL_NEAREST_MIPMAP_LINEAR:
                case GL_LINEAR_MIPMAP_NEAREST: case GL_LINEAR_MIPMAP_LINEAR:
                    if (slot->min_filter == param) return;
                    slot->min_filter = param; break;
                default: gl_set_error(GL_INVALID_ENUM); return;
            }
            break;
        case GL_TEXTURE_MAG_FILTER:
            if (param == GL_NEAREST || param == GL_LINEAR) {
                if (slot->mag_filter == param) return;
                slot->mag_filter = param;
            }
            else { gl_set_error(GL_INVALID_ENUM); return; }
            break;
        case GL_TEXTURE_WRAP_S:
            if (param == GL_REPEAT || param == GL_CLAMP_TO_EDGE ||
                param == GL_CLAMP || param == GL_MIRRORED_REPEAT ||
                param == GL_CLAMP_TO_BORDER) {
                if (slot->wrap_s == param) return;
                slot->wrap_s = param;
            }
            else { gl_set_error(GL_INVALID_ENUM); return; }
            break;
        case GL_TEXTURE_WRAP_T:
            if (param == GL_REPEAT || param == GL_CLAMP_TO_EDGE ||
                param == GL_CLAMP || param == GL_MIRRORED_REPEAT ||
                param == GL_CLAMP_TO_BORDER) {
                if (slot->wrap_t == param) return;
                slot->wrap_t = param;
            }
            else { gl_set_error(GL_INVALID_ENUM); return; }
            break;
        case GL_GENERATE_MIPMAP:
            slot->generate_mipmap = (param != 0);
            break;
        case GL_TEXTURE_MAX_LEVEL:
            if (param < -1) { gl_set_error(GL_INVALID_VALUE); return; }
            slot->max_level = param;
            break;
        case GL_TEXTURE_MIN_LOD:
            if (slot->min_lod == param) return;
            slot->min_lod = param;
            break;
        case 0x8501: /* GL_TEXTURE_LOD_BIAS (EXT_texture_lod_bias) — integer path;
                      * fractional biases come through glTexParameterf below. */
            if (slot->lod_bias == (float) param) return;
            slot->lod_bias = (float) param;
            break;
        default:
            gl_set_error(GL_INVALID_ENUM);
            return;
    }

    if (pname == GL_TEXTURE_MIN_FILTER || pname == GL_TEXTURE_MAG_FILTER)
        NOVA_TEXLOG("TP  id=%u %s=0x%04X\n", bound,
                    pname == GL_TEXTURE_MIN_FILTER ? "min" : "mag", (unsigned) param);

    if (!slot->allocated) return;
    apply_slot_params_to_tex(&slot->tex, slot);
    nova_tex_params_changed(bound);
}

void glTexParameterf(GLenum target, GLenum pname, GLfloat param) {
    /* LOD bias is the one genuinely-float texture parameter — keep the
     * fraction (PICA's register is fixed-point with 8 fractional bits). */
    if (pname == 0x8501 /* GL_TEXTURE_LOD_BIAS */) {
        if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) {
            gl_set_error(GL_INVALID_ENUM);
            return;
        }
        GLuint bound = active_bound_texture();
        if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
        TexSlot *slot = &g.textures[bound];
        if (slot->lod_bias == param) return;
        slot->lod_bias = param;
        if (slot->allocated) {
            apply_slot_params_to_tex(&slot->tex, slot);
            nova_tex_params_changed(bound);
        }
        return;
    }
    glTexParameteri(target, pname, (GLint) param);
}

/* GL_TEXTURE_BORDER_COLOR is the one texture parameter that takes FOUR values,
 * so it can only arrive through the vector entry points. Shared by both. */
static int tex_param_border_color(GLenum target, GLenum pname, const GLfloat *v) {
    if (pname != GL_TEXTURE_BORDER_COLOR) return 0;
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) {
        gl_set_error(GL_INVALID_ENUM);
        return 1;
    }
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return 1;
    TexSlot *slot = &g.textures[bound];
    int changed = 0;
    for (int i = 0; i < 4; i++) {
        float c = clampf(v[i], 0.0f, 1.0f);
        if (slot->border_color[i] != c) { slot->border_color[i] = c; changed = 1; }
    }
    if (!changed || !slot->allocated) return 1;
    apply_slot_params_to_tex(&slot->tex, slot);
    nova_tex_params_changed(bound);
    return 1;
}

void glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params) {
    if (!params) return;
    if (tex_param_border_color(target, pname, params)) return;
    glTexParameterf(target, pname, params[0]);
}

void glTexParameteriv(GLenum target, GLenum pname, const GLint *params) {
    if (!params) return;
    if (pname == GL_TEXTURE_BORDER_COLOR) {
        /* DMP casts and clamps rather than applying the int->float normalization
         * (texmanager.c: UTL_CLAMP(UTL_INT2FLOAT(...))); match it, since the
         * values apps actually pass here are 0/1. */
        GLfloat f[4] = {(GLfloat) params[0], (GLfloat) params[1],
                        (GLfloat) params[2], (GLfloat) params[3]};
        tex_param_border_color(target, pname, f);
        return;
    }
    glTexParameteri(target, pname, params[0]);
}

/* ── Texture parameter / tex-env state queries (GLES 1.1) ─────────────────
 * Engines query sampler/tex-env state they previously set; returning the
 * tracked value keeps glGet round-trips honest. */
static GLint get_tex_param(const TexSlot *slot, GLenum pname) {
    switch (pname) {
        case GL_TEXTURE_MIN_LOD: return slot->min_lod;
        case GL_TEXTURE_MIN_FILTER: return slot->min_filter;
        case GL_TEXTURE_MAG_FILTER: return slot->mag_filter;
        case GL_TEXTURE_WRAP_S:     return slot->wrap_s;
        case GL_TEXTURE_WRAP_T:     return slot->wrap_t;
        case GL_GENERATE_MIPMAP:    return slot->generate_mipmap;
        case GL_TEXTURE_MAX_LEVEL:  return slot->max_level < 0 ? 0 : slot->max_level;
        case 0x8501 /*GL_TEXTURE_LOD_BIAS*/: return (GLint) slot->lod_bias;
        default:                    return 0;
    }
}

void glGetTexParameteriv(GLenum target, GLenum pname, GLint *params) {
    if ((target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) || !params) {
        if (!params) return;
        gl_set_error(GL_INVALID_ENUM); return;
    }
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    params[0] = get_tex_param(&g.textures[bound], pname);
}

void glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params) {
    if (!params) return;
    GLint v = 0;
    glGetTexParameteriv(target, pname, &v);
    params[0] = (GLfloat) v;
}

static GLint get_tex_env_param(int unit, GLenum pname) {
    switch (pname) {
        case GL_TEXTURE_ENV_MODE:  return g.tex_env_mode[unit];
        case GL_COMBINE_RGB:       return g.tex_env_combine_rgb[unit];
        case GL_COMBINE_ALPHA:     return g.tex_env_combine_alpha[unit];
        case GL_SRC0_RGB:          return g.tex_env_src0_rgb[unit];
        case GL_SRC1_RGB:          return g.tex_env_src1_rgb[unit];
        case GL_SRC2_RGB:          return g.tex_env_src2_rgb[unit];
        case GL_SRC0_ALPHA:        return g.tex_env_src0_alpha[unit];
        case GL_SRC1_ALPHA:        return g.tex_env_src1_alpha[unit];
        case GL_SRC2_ALPHA:        return g.tex_env_src2_alpha[unit];
        case GL_OPERAND0_RGB:      return g.tex_env_operand0_rgb[unit];
        case GL_OPERAND1_RGB:      return g.tex_env_operand1_rgb[unit];
        case GL_OPERAND2_RGB:      return g.tex_env_operand2_rgb[unit];
        case GL_OPERAND0_ALPHA:    return g.tex_env_operand0_alpha[unit];
        case GL_OPERAND1_ALPHA:    return g.tex_env_operand1_alpha[unit];
        case GL_OPERAND2_ALPHA:    return g.tex_env_operand2_alpha[unit];
        case GL_RGB_SCALE:         return g.tex_env_rgb_scale[unit];
        case GL_ALPHA_SCALE:       return g.tex_env_alpha_scale[unit];
        default:                   return 0;
    }
}

void glGetTexEnviv(GLenum target, GLenum pname, GLint *params) {
    if (target != GL_TEXTURE_ENV || !params) return;
    int unit = g.active_texture_unit;
    if (unit < 0 || unit >= 3) return;
    params[0] = get_tex_env_param(unit, pname);
}

void glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *params) {
    if (target != GL_TEXTURE_ENV || !params) return;
    int unit = g.active_texture_unit;
    if (unit < 0 || unit >= 3) return;
    if (pname == GL_TEXTURE_ENV_COLOR) {
        params[0] = g.tex_env_color[unit][0]; params[1] = g.tex_env_color[unit][1];
        params[2] = g.tex_env_color[unit][2]; params[3] = g.tex_env_color[unit][3];
        return;
    }
    params[0] = (GLfloat) get_tex_env_param(unit, pname);
}

/* Vector form of glTexEnvi. GL_TEXTURE_ENV_COLOR takes a 4-int colour
 * (0..255 → 0..1); everything else is scalar and forwards to glTexEnvi. */
void glTexEnviv(GLenum target, GLenum pname, const GLint *params) {
    if (!params) return;
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_COLOR) {
        int unit = g.active_texture_unit;
        if (unit < 0 || unit >= 3) return;
        for (int i = 0; i < 4; i++) g.tex_env_color[unit][i] = (GLfloat) params[i] / 255.0f;
        g.tev_dirty = 1;
        return;
    }
    glTexEnvi(target, pname, params[0]);
}

// ETC1 enum, not in our header but it constant in the spec so define inline
#ifndef GL_ETC1_RGB8_OES
#define GL_ETC1_RGB8_OES 0x8D64
#endif

/* ── S3TC / DXT CPU decompression ─────────────────────────────────────────
 * PICA can only sample ETC1, so DXT1/3/5 (BC1/2/3) are decompressed to RGBA8
 * here and pushed through the normal glTexImage2D path (which Morton-swizzles,
 * pads to POT and can build mips). Output is row-major [R,G,B,A] bytes, exactly
 * what GL_RGBA + GL_UNSIGNED_BYTE expects. This is where DXT-shipping desktop
 * ports (re3 et al.) get their textures back instead of the old transparent
 * placeholder. */
static void dxt_color_palette(const uint8_t *cb, int allow_3color, uint8_t pal[4][4]) {
    uint16_t c0 = (uint16_t) (cb[0] | (cb[1] << 8));
    uint16_t c1 = (uint16_t) (cb[2] | (cb[3] << 8));
    uint8_t r0 = (uint8_t) ((c0 >> 11) & 0x1F), g0 = (uint8_t) ((c0 >> 5) & 0x3F), b0 = (uint8_t) (c0 & 0x1F);
    uint8_t r1 = (uint8_t) ((c1 >> 11) & 0x1F), g1 = (uint8_t) ((c1 >> 5) & 0x3F), b1 = (uint8_t) (c1 & 0x1F);
    pal[0][0] = (uint8_t) ((r0 << 3) | (r0 >> 2)); pal[0][1] = (uint8_t) ((g0 << 2) | (g0 >> 4));
    pal[0][2] = (uint8_t) ((b0 << 3) | (b0 >> 2)); pal[0][3] = 255;
    pal[1][0] = (uint8_t) ((r1 << 3) | (r1 >> 2)); pal[1][1] = (uint8_t) ((g1 << 2) | (g1 >> 4));
    pal[1][2] = (uint8_t) ((b1 << 3) | (b1 >> 2)); pal[1][3] = 255;
    /* c0 > c1 selects the 4-colour (opaque) interpolation; otherwise the
     * 3-colour + transparent-black mode. DXT3/DXT5 carry alpha separately and
     * are always 4-colour, so they pass allow_3color = 0. */
    if (c0 > c1 || !allow_3color) {
        for (int k = 0; k < 3; k++) {
            pal[2][k] = (uint8_t) ((2 * pal[0][k] + pal[1][k]) / 3);
            pal[3][k] = (uint8_t) ((pal[0][k] + 2 * pal[1][k]) / 3);
        }
        pal[2][3] = 255; pal[3][3] = 255;
    } else {
        for (int k = 0; k < 3; k++) pal[2][k] = (uint8_t) ((pal[0][k] + pal[1][k]) / 2);
        pal[2][3] = 255;
        pal[3][0] = pal[3][1] = pal[3][2] = 0; pal[3][3] = 0; /* transparent black */
    }
}

/* kind: 1 = DXT1, 3 = DXT3, 5 = DXT5. force_opaque pins alpha to 255 (the
 * GL_COMPRESSED_RGB_S3TC_DXT1 token, which ignores the 1-bit alpha). */
static void decode_s3tc_image(const uint8_t *src, int w, int h, int kind, int force_opaque, uint8_t *out) {
    int bw = (w + 3) / 4, bh = (h + 3) / 4;
    int block_bytes = (kind == 1) ? 8 : 16;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            const uint8_t *blk = src + (size_t) (by * bw + bx) * block_bytes;
            const uint8_t *cb = (kind == 1) ? blk : blk + 8;   /* colour half */
            uint8_t pal[4][4];
            dxt_color_palette(cb, kind == 1, pal);
            uint32_t cidx = (uint32_t) cb[4] | ((uint32_t) cb[5] << 8) | ((uint32_t) cb[6] << 16) | ((uint32_t) cb[7] << 24);

            uint8_t a8[16];
            if (kind == 3) {
                for (int i = 0; i < 16; i++) {
                    uint8_t nib = (uint8_t) ((blk[i >> 1] >> ((i & 1) * 4)) & 0xF);
                    a8[i] = (uint8_t) (nib * 17);              /* 0..15 -> 0..255 */
                }
            } else if (kind == 5) {
                uint8_t a0 = blk[0], a1 = blk[1], ap[8];
                ap[0] = a0; ap[1] = a1;
                if (a0 > a1) {
                    for (int k = 1; k <= 6; k++) ap[1 + k] = (uint8_t) (((7 - k) * a0 + k * a1) / 7);
                } else {
                    for (int k = 1; k <= 4; k++) ap[1 + k] = (uint8_t) (((5 - k) * a0 + k * a1) / 5);
                    ap[6] = 0; ap[7] = 255;
                }
                uint64_t bits = 0;
                for (int i = 0; i < 6; i++) bits |= (uint64_t) blk[2 + i] << (8 * i);
                for (int i = 0; i < 16; i++) a8[i] = ap[(bits >> (3 * i)) & 7];
            }

            for (int py = 0; py < 4; py++) {
                int y = by * 4 + py;
                if (y >= h) continue;
                for (int px = 0; px < 4; px++) {
                    int x = bx * 4 + px;
                    if (x >= w) continue;
                    int i = py * 4 + px;
                    int s = (cidx >> (2 * i)) & 3;
                    uint8_t *o = out + ((size_t) y * w + x) * 4;
                    o[0] = pal[s][0]; o[1] = pal[s][1]; o[2] = pal[s][2];
                    if (force_opaque)      o[3] = 255;
                    else if (kind == 1)    o[3] = pal[s][3];
                    else                   o[3] = a8[i];
                }
            }
        }
    }
}

/* PVRTC1 (see pvrtc.c). Returns 0 if the token is not PVRTC. */
int nova_pvrtc_decompress(const void *comp, int is_2bpp,
                          uint32_t width, uint32_t height, uint8_t *out_rgba);
static int pvrtc_describe(GLenum internalformat, int *is_2bpp) {
    switch (internalformat) {
        case 0x8C00: case 0x8C02: *is_2bpp = 0; return 1; /* RGB/RGBA 4bpp */
        case 0x8C01: case 0x8C03: *is_2bpp = 1; return 1; /* RGB/RGBA 2bpp */
        default: return 0;
    }
}

/* Maps an S3TC token to (kind, force_opaque, block_bytes); returns 0 if not S3TC. */
static int s3tc_describe(GLenum internalformat, int *kind, int *force_opaque, int *block_bytes) {
    switch (internalformat) {
        case GL_COMPRESSED_RGB_S3TC_DXT1_EXT:  *kind = 1; *force_opaque = 1; *block_bytes = 8;  return 1;
        case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: *kind = 1; *force_opaque = 0; *block_bytes = 8;  return 1;
        case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: *kind = 3; *force_opaque = 0; *block_bytes = 16; return 1;
        case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: *kind = 5; *force_opaque = 0; *block_bytes = 16; return 1;
        default: return 0;
    }
}

/* ETC1/ETC1A4 block re-tiler.
 *
 * A GLES1 app hands us ETC1 (or ETC1A4) as *linear* 4x4 blocks: block row by
 * block row, left to right, starting from the image's bottom-left (GL's
 * origin). The PICA200 does not sample that: it reads compressed textures out
 * of the same 8x8-tile + Z-order layout as the uncompressed formats, i.e.
 *
 *     storage = [ tile(0,0) | tile(1,0) | ... | tile(0,1) | ... ]
 *     tile     = 4 blocks, each 8 (ETC1) or 16 (ETC1A4) bytes, ordered
 *                (0,0) (1,0) (0,1) (1,1)      <- Z-order over the 2x2 grid
 *
 * and row 0 of storage is the TOP image row (same convention as the pixel
 * swizzler and the texcache v4 payloads). Dropping the app's bytes in with
 * memcpy (what this path used to do) therefore leaves every 8x8 tile holding
 * four horizontally adjacent source blocks: the picture survives as a
 * silhouette but comes out as a saturated mosaic with 8px seams — the
 * "garbage menu background" of 2026-11-12i/12j. The pre-tiled 3DS atlases this
 * path was written for are already in the layout above, which is why nobody
 * noticed.
 *
 * Only `blk_bytes`-sized units move, so ETC1A4 (8-byte alpha word followed by
 * the 8-byte colour word) works through the same permutation. */
static void nova_etc1_retile(const uint8_t *src, uint8_t *dst, int src_w, int src_h,
                             int pot_w, int pot_h, int blk_bytes) {
    const int src_bw = src_w >> 2, src_bh = src_h >> 2;   /* blocks in the source */
    const int pot_tw = pot_w >> 3;                        /* 8x8 tiles across the storage */
    const int pot_bh = pot_h >> 2;                        /* block rows in the storage */

    memset(dst, 0, (size_t) pot_w * (size_t) pot_h * (size_t) blk_bytes / 16u);

    for (int sby = 0; sby < src_bh; sby++) {
        for (int sbx = 0; sbx < src_bw; sbx++) {
            const uint8_t *sb = src + ((size_t) sby * (size_t) src_bw + (size_t) sbx) * (size_t) blk_bytes;
            /* same vertical flip as morton_offset_local(): GL data is
             * bottom-up, PICA storage is top-down. */
            const int dby = pot_bh - 1 - sby;
            uint8_t *db = dst + (((size_t) (dby >> 1) * (size_t) pot_tw + (size_t) (sbx >> 1)) * 4
                                 + (size_t) ((dby & 1) * 2 + (sbx & 1))) * (size_t) blk_bytes;
            memcpy(db, sb, (size_t) blk_bytes);
        }
    }
}

void glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height,
                            GLint border, GLsizei imageSize, const GLvoid *data) {
    (void) target; (void) level; (void) border;

    NOVA_TEXLOG("TC  id=%u lvl=%d %dx%d ifmt=%04X size=%d\n",
                active_bound_texture(), (int) level, (int) width, (int) height,
                (unsigned) internalformat, (int) imageSize);

    /* PVRTC1: CPU-decode to RGBA8 and re-enter through the normal path (the
     * RAM saver then demotes big surfaces to 16 bpp as usual). PICA has no
     * PVRTC sampler, but SGX-targeted Android data ships characters/effects
     * in it and skips the upload entirely when support is not advertised. */
    {
        int is_2bpp;
        if (pvrtc_describe(internalformat, &is_2bpp)) {
            if (width <= 0 || height <= 0) { gl_set_error(GL_INVALID_VALUE); return; }
            /* The decode below re-enters glTexImage2D, which orphans and
             * rebuilds the texture; doing that for every level of a chain
             * leaves the smallest level as the base texture (see the ETC1
             * branch). Keep level 0 and let the sampler clamp LOD to it. */
            if (level > 0) {
                static int s_pvrtc_note = 0;
                if (!s_pvrtc_note) {
                    NOVA_TEXLOG("TC  id=%u lvl=%d PVRTC ignored (level 0 only)\n",
                                active_bound_texture(), (int) level);
                    s_pvrtc_note = 1;
                }
                return;
            }
            uint32_t min_w = is_2bpp ? 16u : 8u;
            uint32_t true_w = (uint32_t) width < min_w ? min_w : (uint32_t) width;
            uint32_t true_h = (uint32_t) height < 8u ? 8u : (uint32_t) height;
            int need = (int) (true_w * true_h * (is_2bpp ? 2u : 4u) / 8u);
            if (!data || imageSize < need) { gl_set_error(GL_INVALID_VALUE); return; }
            /* rt cache keyed on the COMPRESSED bytes: a hit streams the final
             * (downscaled/demoted/swizzled) payload from SD and skips the
             * decode entirely — the decode below allocates a width*height*4
             * transient (4MB for a 1024² source) plus the downscale staging,
             * and BC2 pays it for every texture of every level load. */
            int served = 0;
            uint32_t cmpr_hash = nova_rt_cmpr_try(width, height, internalformat, data, need, &served);
            if (served) return;
            uint8_t *rgba = (uint8_t *) malloc((size_t) width * (size_t) height * 4);
            if (!rgba) { gl_set_error(GL_OUT_OF_MEMORY); return; }
            if (!nova_pvrtc_decompress(data, is_2bpp, (uint32_t) width, (uint32_t) height, rgba)) {
                free(rgba);
                gl_set_error(GL_OUT_OF_MEMORY);
                return;
            }
            s_rt_suppress = 1; /* store under cmpr_hash below, not the RGBA hash */
            glTexImage2D(target, level, GL_RGBA, width, height, border, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            s_rt_suppress = 0;
            free(rgba);
            nova_rt_cmpr_note_stored(cmpr_hash);
            return;
        }
    }

    /* DXT1/3/5: decompress to RGBA8 and re-enter through the normal path. */
    int kind, force_opaque, block_bytes;
    if (s3tc_describe(internalformat, &kind, &force_opaque, &block_bytes)) {
        if (width <= 0 || height <= 0) { gl_set_error(GL_INVALID_VALUE); return; }
        int need = ((width + 3) / 4) * ((height + 3) / 4) * block_bytes;
        if (!data || imageSize < need) { gl_set_error(GL_INVALID_VALUE); return; }
        /* Same compressed-payload rt cache as the PVRTC path above. */
        int served = 0;
        uint32_t cmpr_hash = nova_rt_cmpr_try(width, height, internalformat, data, need, &served);
        if (served) return;
        uint8_t *rgba = (uint8_t *) malloc((size_t) width * (size_t) height * 4);
        if (!rgba) { gl_set_error(GL_OUT_OF_MEMORY); return; }
        decode_s3tc_image((const uint8_t *) data, width, height, kind, force_opaque, rgba);
        s_rt_suppress = 1;
        glTexImage2D(target, level, GL_RGBA, width, height, border, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        s_rt_suppress = 0;
        free(rgba);
        nova_rt_cmpr_note_stored(cmpr_hash);
        return;
    }

    // ETC1 (4 bpp, no alpha) and ETC1A4 (8 bpp, RGB + 4-bit alpha) the PICA can
    // sample by itself, just feed the tiled bytes. vs RGBA8 that's 8x / 4x less
    // vram — exactly what the repacked 3DS sprite atlases use.
    if (internalformat == GL_ETC1_RGB8_OES || internalformat == GL_ETC1_RGB8A4_NOVA) {
        int a4 = (internalformat == GL_ETC1_RGB8A4_NOVA);
        GPU_TEXCOLOR gpuFmt = a4 ? GPU_ETC1A4 : GPU_ETC1;

        /* Only level 0 is kept: this path has no mip chain (has_mipmap = 0, so
         * the sampler is LOD-clamped to 0). Falling through would *orphan and
         * rebuild* the texture at every level — an app that uploads a full
         * chain (Angry Birds' 256x256 + 9 levels, 12j) ended up with the 1x1
         * level as its base texture. */
        if (level > 0) {
            static int s_mip_note = 0;
            if (!s_mip_note) {
                NOVA_TEXLOG("TC  id=%u lvl=%d ignored (compressed path keeps level 0 only)\n",
                            active_bound_texture(), (int) level);
                s_mip_note = 1;
            }
            return;
        }

        GLuint bound = active_bound_texture();
        if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
        TexSlot *slot = &g.textures[bound];

        int pot_w = nova_next_pow2(width);
        int pot_h = nova_next_pow2(height);
        if (pot_w < 8) pot_w = 8;
        if (pot_h < 8) pot_h = 8;

        /* Always orphan on re-definition — in-place overwrite corrupts
         * queued draws (see tex_gc_push). */
        if (slot->allocated) {
            free_texture_storage(slot);
        }
        if (!slot->allocated) {
            if (!C3D_TexInit(&slot->tex, pot_w, pot_h, gpuFmt)) {
                nova_emergency_reclaim(); /* collect deferred frees, retry once */
                if (!C3D_TexInit(&slot->tex, pot_w, pot_h, gpuFmt)) {
                    gl_set_error(GL_OUT_OF_MEMORY);
                    return;
                }
            }
            slot->allocated = 1;
        }
        slot->fmt = gpuFmt;
        slot->alpha_only = 0; /* compressed redefinition is never GL_ALPHA */
        slot->pot_w = pot_w; slot->pot_h = pot_h;
        slot->width = width; slot->height = height;
        slot->orig_width = width; slot->orig_height = height;
        slot->is_solid_optimized = 0;
        slot->has_mipmap = 0;

        if (data && imageSize > 0) {
            const int blk_bytes = a4 ? 16 : 8;
            /* The source is width/4 x height/4 blocks in image order. An app
             * may hand us truncated data; copy only whole blocks that exist,
             * the retiler zero-fills the rest of the storage (black, not stale
             * VRAM). */
            int src_bw = width >> 2, src_bh = height >> 2;
            int have_blocks = (int) imageSize / blk_bytes;
            if (src_bw <= 0 || src_bh <= 0 || have_blocks <= 0) return;
            if (have_blocks < src_bw * src_bh) src_bh = have_blocks / src_bw;
            nova_etc1_retile((const uint8_t *) data, (uint8_t *) slot->tex.data,
                             src_bw << 2, src_bh << 2, pot_w, pot_h, blk_bytes);
            C3D_TexFlush(&slot->tex);
            {
                const uint8_t *p = (const uint8_t *) data;
                NOVA_TEXLOG("TE  id=%u %dx%d pot=%dx%d %s size=%d first=%02X%02X%02X%02X %02X%02X%02X%02X\n",
                            bound, (int) width, (int) height, pot_w, pot_h,
                            a4 ? "ETC1A4" : "ETC1", (int) imageSize,
                            p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
            }
        }
        apply_slot_params_to_tex(&slot->tex, slot);
        return;
    }

    // Remaining compressed formats (PVRTC, ETC2/EAC, BPTC, ...) have no PICA
    // path and no CPU decoder here. Per spec an unsupported compressed
    // internalformat is GL_INVALID_ENUM — surface that instead of silently
    // binding an empty placeholder (which read back as transparent garbage and
    // looked like a successful upload).
    (void) data; (void) imageSize; (void) width; (void) height; (void) border;
    static int warned = 0;
    if (!warned) {
        printf("[Nova]: compressed format 0x%04X not supported (no decoder)\n",
               (unsigned) internalformat);
        warned = 1;
    }
    gl_set_error(GL_INVALID_ENUM);
}

/* DXT sub-update: decompress the (4-aligned) sub-rect to RGBA8 and forward to
 * glTexSubImage2D. ETC1/other formats can't be partially updated this way. */
void glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
                               GLsizei width, GLsizei height, GLenum format, GLsizei imageSize,
                               const GLvoid *data) {
    int kind, force_opaque, block_bytes;
    if (!s3tc_describe(format, &kind, &force_opaque, &block_bytes)) {
        gl_set_error(GL_INVALID_OPERATION);
        return;
    }
    if (width <= 0 || height <= 0) { gl_set_error(GL_INVALID_VALUE); return; }
    int need = ((width + 3) / 4) * ((height + 3) / 4) * block_bytes;
    if (!data || imageSize < need) { gl_set_error(GL_INVALID_VALUE); return; }
    uint8_t *rgba = (uint8_t *) malloc((size_t) width * (size_t) height * 4);
    if (!rgba) { gl_set_error(GL_OUT_OF_MEMORY); return; }
    decode_s3tc_image((const uint8_t *) data, width, height, kind, force_opaque, rgba);
    glTexSubImage2D(target, level, xoffset, yoffset, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    free(rgba);
}

void glActiveTexture(GLenum texture) {
    int unit = (int) (texture - GL_TEXTURE0);
    if (unit >= 0 && unit < NOVA_MAX_TEXTURE_UNITS) g.active_texture_unit = unit;
    else gl_set_error(GL_INVALID_ENUM); /* spec: unit out of range, unchanged */
}

void glClientActiveTexture(GLenum texture) {
    int unit = (int) (texture - GL_TEXTURE0);
    if (unit >= 0 && unit < NOVA_MAX_TEXTURE_UNITS) g.client_active_texture_unit = unit;
    else gl_set_error(GL_INVALID_ENUM);
}

/* =========================================================================
 * Fast TexEnv Compiler
 * =========================================================================
 * Bakes the complex GL_COMBINE state into raw PICA200 register masks.
 * This eliminates all branching and citro3d overhead during the draw loop.
 * ========================================================================= */
static inline uint8_t fast_tev_src(GLint gl_src, int unit) {
    if (gl_src == GL_TEXTURE) return GPU_TEXTURE0 + unit;
    if (gl_src == GL_PREVIOUS) return 0xFF; // 0xFF - это маркер для динамической замены
    if (gl_src == GL_PRIMARY_COLOR) return GPU_PRIMARY_COLOR;
    if (gl_src == GL_CONSTANT) return GPU_CONSTANT;
    return GPU_PRIMARY_COLOR;
}

void nova_update_fast_tev(const int unit) {
    FastTevConfig* tc = &g.fast_tev[unit];
    GPU_TEVSRC tex_src = GPU_TEXTURE0 + unit;

    if (g.tex_env_mode[unit] == GL_COMBINE) {
        tc->src_rgb[0] = fast_tev_src(g.tex_env_src0_rgb[unit], unit);
        tc->src_rgb[1] = fast_tev_src(g.tex_env_src1_rgb[unit], unit);
        tc->src_rgb[2] = fast_tev_src(g.tex_env_src2_rgb[unit], unit);

        GLint a_func = g.tex_env_combine_alpha[unit] ? g.tex_env_combine_alpha[unit] : g.tex_env_combine_rgb[unit];
        tc->src_a[0] = fast_tev_src(g.tex_env_src0_alpha[unit] ? g.tex_env_src0_alpha[unit] : g.tex_env_src0_rgb[unit], unit);
        tc->src_a[1] = fast_tev_src(g.tex_env_src1_alpha[unit] ? g.tex_env_src1_alpha[unit] : g.tex_env_src1_rgb[unit], unit);
        tc->src_a[2] = fast_tev_src(g.tex_env_src2_alpha[unit] ? g.tex_env_src2_alpha[unit] : g.tex_env_src2_rgb[unit], unit);

        int op0_r = get_tev_op_rgb(g.tex_env_operand0_rgb[unit]);
        int op1_r = get_tev_op_rgb(g.tex_env_operand1_rgb[unit]);
        int op2_r = get_tev_op_rgb(g.tex_env_operand2_rgb[unit]);
        int op0_a = get_tev_op_alpha(g.tex_env_operand0_alpha[unit] ? g.tex_env_operand0_alpha[unit] : GL_SRC_ALPHA);
        int op1_a = get_tev_op_alpha(g.tex_env_operand1_alpha[unit] ? g.tex_env_operand1_alpha[unit] : GL_SRC_ALPHA);
        int op2_a = get_tev_op_alpha(g.tex_env_operand2_alpha[unit] ? g.tex_env_operand2_alpha[unit] : GL_SRC_ALPHA);

        // Пакуем PICA-маску операций (env->op)
        tc->op = op0_r | (op1_r << 4) | (op2_r << 8) | (op0_a << 12) | (op1_a << 16) | (op2_a << 20);

        GPU_COMBINEFUNC c_rgb = gl_to_gpu_combinefunc(g.tex_env_combine_rgb[unit]);
        GPU_COMBINEFUNC c_a   = gl_to_gpu_combinefunc(a_func);

        // PICA игнорирует неиспользуемые источники, но для чистоты зануляем
        if (c_rgb != GPU_INTERPOLATE && c_rgb != GPU_MULTIPLY_ADD) tc->src_rgb[2] = 0;
        if (c_a != GPU_INTERPOLATE && c_a != GPU_MULTIPLY_ADD) tc->src_a[2] = 0;
        if (c_rgb == GPU_REPLACE) tc->src_rgb[1] = 0;
        if (c_a == GPU_REPLACE) tc->src_a[1] = 0;

        // Пакуем PICA-маску функций (env->func)
        tc->func = c_rgb | (c_a << 16);

        tc->uses_const = (tc->src_rgb[0] == GPU_CONSTANT || tc->src_rgb[1] == GPU_CONSTANT || tc->src_rgb[2] == GPU_CONSTANT ||
                          tc->src_a[0] == GPU_CONSTANT || tc->src_a[1] == GPU_CONSTANT || tc->src_a[2] == GPU_CONSTANT);
    } else {
        // Обычные режимы без GL_COMBINE
        tc->uses_const = 0;
        switch (g.tex_env_mode[unit]) {
            case GL_REPLACE:
                tc->src_rgb[0] = tex_src; tc->src_rgb[1] = 0; tc->src_rgb[2] = 0;
                tc->src_a[0]   = tex_src; tc->src_a[1]   = 0; tc->src_a[2]   = 0;
                tc->op = GPU_TEVOP_RGB_SRC_COLOR | (GPU_TEVOP_A_SRC_ALPHA << 12);
                tc->func = GPU_REPLACE | (GPU_REPLACE << 16);
                break;
            case GL_ADD:
                tc->src_rgb[0] = tex_src; tc->src_rgb[1] = 0xFF; tc->src_rgb[2] = 0;
                tc->src_a[0]   = tex_src; tc->src_a[1]   = 0xFF; tc->src_a[2]   = 0;
                tc->op = GPU_TEVOP_RGB_SRC_COLOR | (GPU_TEVOP_RGB_SRC_COLOR << 4) | (GPU_TEVOP_A_SRC_ALPHA << 12) | (GPU_TEVOP_A_SRC_ALPHA << 16);
                tc->func = GPU_ADD | (GPU_ADD << 16);
                break;
            case GL_DECAL:
                tc->src_rgb[0] = 0xFF; tc->src_rgb[1] = tex_src; tc->src_rgb[2] = tex_src;
                tc->src_a[0]   = 0xFF; tc->src_a[1]   = 0; tc->src_a[2]   = 0;
                tc->op = GPU_TEVOP_RGB_SRC_COLOR | (GPU_TEVOP_RGB_SRC_COLOR << 4) | (GPU_TEVOP_RGB_SRC_ALPHA << 8) | (GPU_TEVOP_A_SRC_ALPHA << 12);
                tc->func = GPU_INTERPOLATE | (GPU_REPLACE << 16);
                break;
            case GL_MODULATE:
            default:
                tc->src_rgb[0] = tex_src; tc->src_rgb[1] = 0xFF; tc->src_rgb[2] = 0;
                tc->src_a[0]   = tex_src; tc->src_a[1]   = 0xFF; tc->src_a[2]   = 0;
                tc->op = GPU_TEVOP_RGB_SRC_COLOR | (GPU_TEVOP_RGB_SRC_COLOR << 4) | (GPU_TEVOP_A_SRC_ALPHA << 12) | (GPU_TEVOP_A_SRC_ALPHA << 16);
                tc->func = GPU_MODULATE | (GPU_MODULATE << 16);
                break;
        }
    }

    // Пакуем масштаб
    int scale_r = g.tex_env_rgb_scale[unit] == 2 ? GPU_TEVSCALE_2 : (g.tex_env_rgb_scale[unit] == 4 ? GPU_TEVSCALE_4 : GPU_TEVSCALE_1);
    int scale_a = g.tex_env_alpha_scale[unit] == 2 ? GPU_TEVSCALE_2 : (g.tex_env_alpha_scale[unit] == 4 ? GPU_TEVSCALE_4 : GPU_TEVSCALE_1);
    tc->scale = scale_r | (scale_a << 4);
}

/* GLES1 GL_EXT_texture_lod_bias: glTexEnv(GL_TEXTURE_FILTER_CONTROL,
 * GL_TEXTURE_LOD_BIAS, bias) is the ONLY way a GLES1 app can set a LOD bias
 * (the glTexParameter 0x8501 route is the desktop GL 1.4 one). Spec scope is
 * the texture UNIT env, but PICA's bias is a field of the per-texture LOD
 * register — apply it to the texture bound on the active unit, where the two
 * scopings coincide for the "bind, then set bias" pattern games actually use.
 * Silently dropping it lost every port's mip sharpening/softening. */
static void tex_env_set_lod_bias(float bias) {
    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[bound];
    if (!slot->in_use || slot->lod_bias == bias) return;
    NOVA_TEXLOG("TP  id=%u lodbias(env)=%f\n", bound, (double) bias);
    slot->lod_bias = bias;
    if (slot->allocated) {
        apply_slot_params_to_tex(&slot->tex, slot);
        nova_tex_params_changed(bound);
    }
}

/* ── glTexEnv value validation ────────────────────────────────────────────
 * These used to be stored verbatim. A bogus value then travelled all the way
 * to gl_to_gpu_combinefunc / get_tev_src / get_tev_op_rgb, each of which has a
 * silent `default:` fallback — so a typo'd or unsupported enum did not raise
 * GL_INVALID_ENUM, it quietly turned the stage into REPLACE(texture) or
 * SRC_COLOR(primary). That is exactly how the missing GL_ADD_SIGNED and
 * GL_DOT3_RGB entries stayed invisible for so long. Validate at the setter,
 * where the spec says the error belongs. */
static int tev_valid_env_mode(GLint v) {
    switch (v) {
        case GL_REPLACE: case GL_MODULATE: case GL_DECAL:
        case GL_BLEND: case GL_ADD: case GL_COMBINE:
            return 1;
        default: return 0;
    }
}

static int tev_valid_combine_rgb(GLint v) {
    switch (v) {
        case GL_REPLACE: case GL_MODULATE: case GL_ADD: case GL_ADD_SIGNED:
        case GL_INTERPOLATE: case GL_SUBTRACT:
        case GL_DOT3_RGB: case GL_DOT3_RGBA_ARB:
        case GL_MULT_ADD_NOVA:
            return 1;
        default: return 0;
    }
}

static int tev_valid_combine_alpha(GLint v) {
    /* DOT3 is RGB-only (it writes all four channels from the RGB dot). */
    switch (v) {
        case GL_REPLACE: case GL_MODULATE: case GL_ADD: case GL_ADD_SIGNED:
        case GL_INTERPOLATE: case GL_SUBTRACT: case GL_MULT_ADD_NOVA:
            return 1;
        default: return 0;
    }
}

static int tev_valid_src(GLint v) {
    switch (v) {
        case GL_TEXTURE: case GL_CONSTANT: case GL_PRIMARY_COLOR: case GL_PREVIOUS:
        case GL_TEXTURE0_ARB: case GL_TEXTURE1_ARB: case GL_TEXTURE2_ARB:
            return 1;
        default: return 0;
    }
}

static int tev_valid_operand_rgb(GLint v) {
    switch (v) {
        case GL_SRC_COLOR: case GL_ONE_MINUS_SRC_COLOR:
        case GL_SRC_ALPHA: case GL_ONE_MINUS_SRC_ALPHA:
            return 1;
        default: return 0;
    }
}

static int tev_valid_operand_alpha(GLint v) {
    /* The alpha unit has no colour operands. */
    return v == GL_SRC_ALPHA || v == GL_ONE_MINUS_SRC_ALPHA;
}

void glTexEnvi(GLenum target, GLenum pname, GLint param) {
    /* GL_POINT_SPRITE is a valid glTexEnv target we don't implement — accept
     * silently; anything else but GL_TEXTURE_ENV / GL_TEXTURE_FILTER_CONTROL
     * is GL_INVALID_ENUM. */
    if (target != GL_TEXTURE_ENV) {
        if (target == GL_TEXTURE_FILTER_CONTROL) {
            if (pname == 0x8501 /* GL_TEXTURE_LOD_BIAS */) tex_env_set_lod_bias((float) param);
            return;
        }
        if (target == 0x8861 /*GL_POINT_SPRITE*/) return;
        gl_set_error(GL_INVALID_ENUM);
        return;
    }
    int unit = g.active_texture_unit;

#define NOVA_TEV_SET(field, validator)                               if (!validator(param)) { gl_set_error(GL_INVALID_ENUM); return; }         field = param;                                                   break;

    switch (pname) {
        case GL_TEXTURE_ENV_MODE:
            NOVA_TEV_SET(g.tex_env_mode[unit], tev_valid_env_mode)
        case GL_COMBINE_RGB:
            NOVA_TEV_SET(g.tex_env_combine_rgb[unit], tev_valid_combine_rgb)
        case GL_SRC0_RGB:
            NOVA_TEV_SET(g.tex_env_src0_rgb[unit], tev_valid_src)
        case GL_SRC1_RGB:
            NOVA_TEV_SET(g.tex_env_src1_rgb[unit], tev_valid_src)
        case GL_SRC2_RGB:
            NOVA_TEV_SET(g.tex_env_src2_rgb[unit], tev_valid_src)
        case GL_OPERAND0_RGB:
            NOVA_TEV_SET(g.tex_env_operand0_rgb[unit], tev_valid_operand_rgb)
        case GL_OPERAND1_RGB:
            NOVA_TEV_SET(g.tex_env_operand1_rgb[unit], tev_valid_operand_rgb)
        case GL_OPERAND2_RGB:
            NOVA_TEV_SET(g.tex_env_operand2_rgb[unit], tev_valid_operand_rgb)
        case GL_COMBINE_ALPHA:
            NOVA_TEV_SET(g.tex_env_combine_alpha[unit], tev_valid_combine_alpha)
        case GL_SRC0_ALPHA:
            NOVA_TEV_SET(g.tex_env_src0_alpha[unit], tev_valid_src)
        case GL_SRC1_ALPHA:
            NOVA_TEV_SET(g.tex_env_src1_alpha[unit], tev_valid_src)
        case GL_SRC2_ALPHA:
            NOVA_TEV_SET(g.tex_env_src2_alpha[unit], tev_valid_src)
        case GL_OPERAND0_ALPHA:
            NOVA_TEV_SET(g.tex_env_operand0_alpha[unit], tev_valid_operand_alpha)
        case GL_OPERAND1_ALPHA:
            NOVA_TEV_SET(g.tex_env_operand1_alpha[unit], tev_valid_operand_alpha)
        case GL_OPERAND2_ALPHA:
            NOVA_TEV_SET(g.tex_env_operand2_alpha[unit], tev_valid_operand_alpha)
        case GL_RGB_SCALE:
            /* GL permits only 1, 2 or 4. glTexEnvf passes 2.0f/4.0f -> 2/4. */
            if (param == 1 || param == 2 || param == 4) g.tex_env_rgb_scale[unit] = param;
            else { gl_set_error(GL_INVALID_VALUE); return; }
            break;
        case GL_ALPHA_SCALE:
            if (param == 1 || param == 2 || param == 4) g.tex_env_alpha_scale[unit] = param;
            else { gl_set_error(GL_INVALID_VALUE); return; }
            break;
        default:
            gl_set_error(GL_INVALID_ENUM);
            return;
    }
#undef NOVA_TEV_SET
    g.tev_dirty = 1;
    nova_update_fast_tev(unit);
}

void glTexEnvf(GLenum target, GLenum pname, GLfloat param) {
    /* LOD bias is genuinely float (PICA stores s.8 fixed-point) — the
     * glTexEnvi forward would truncate -0.5 to 0. */
    if (target == GL_TEXTURE_FILTER_CONTROL) {
        if (pname == 0x8501 /* GL_TEXTURE_LOD_BIAS */) tex_env_set_lod_bias(param);
        return;
    }
    glTexEnvi(target, pname, (GLint) param);
}

void glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params) {
    if (!params) return;
    if (target != GL_TEXTURE_ENV) {
        glTexEnvf(target, pname, params[0]); /* incl. GL_TEXTURE_FILTER_CONTROL */
        return;
    }
    if (pname == GL_TEXTURE_ENV_COLOR) {
        /* TEV CONSTANT for the active unit. Stored verbatim — apply_gpu_state
         * packs to 0xAABBGGRR for C3D_TexEnvColor when a stage consumes it. */
        int unit = g.active_texture_unit;
        if (unit >= 0 && unit < 3) {
            g.tex_env_color[unit][0] = params[0];
            g.tex_env_color[unit][1] = params[1];
            g.tex_env_color[unit][2] = params[2];
            g.tex_env_color[unit][3] = params[3];
            g.tev_dirty = 1;
        }
        return;
    }
    glTexEnvi(target, pname, (GLint) params[0]);
}

GLboolean glIsTexture(GLuint texture) {
    /* Spec: TRUE only for a name that has been BOUND at least once (a reserved-
     * but-never-bound glGenTextures name is not yet a texture object). */
    if (texture > 0 && texture < NOVA_MAX_TEXTURES &&
        g.textures[texture].in_use && g.textures[texture].bound_once) return GL_TRUE;
    return GL_FALSE;
}

void glTexImage1D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLint border, GLenum format,
                  GLenum type, const GLvoid *pixels) {
    (void) target;
    (void) level;
    (void) internalformat;
    (void) border;
    glTexImage2D(GL_TEXTURE_2D, level, internalformat, width, 1, border, format, type, pixels);
}

void glTexSubImage1D(GLenum target, GLint level, GLint xoffset, GLsizei width, GLenum format, GLenum type,
                     const GLvoid *pixels) {
    (void) target;
    (void) level;
    glTexSubImage2D(GL_TEXTURE_2D, level, xoffset, 0, width, 1, format, type, pixels);
}

void glCopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width,
                         GLsizei height) {
    (void) level;
    if (target != GL_TEXTURE_2D) { gl_set_error(GL_INVALID_ENUM); return; }
    if (width < 0 || height < 0 || xoffset < 0 || yoffset < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }

    GLuint bound = active_bound_texture();
    if (bound == 0 || bound >= NOVA_MAX_TEXTURES) return;
    TexSlot *slot = &g.textures[bound];
    if (slot->evicted) nova_tex_ensure_resident(bound);
    if (!slot->allocated) { gl_set_error(GL_INVALID_OPERATION); return; }
    slot->disk_src = NOVA_TEX_DISK_NONE; /* framebuffer copy diverges from disk */
    if (!g.current_target) return;
    /* This reads the framebuffer back — commit pending draws so the copy
     * captures this frame's full geometry. */
    nova_batch_flush();
    /* A solid-optimized destination (opt-in NOVAGL_SOLID_TEX_OPT) is an 8x8 stub;
     * copying framebuffer pixels into it would clip to 8x8. Promote it to its
     * real size first so the copy lands correctly (matches glTexSubImage2D). */
    if (slot->is_solid_optimized && (width > slot->pot_w || height > slot->pot_h)) {
        /* NULL pixels => allocate real-size storage without a solid re-check or
         * any source read; the framebuffer copy below fills it. */
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, slot->orig_width, slot->orig_height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    }

    /* GPU fast path (Butterscotch's ctr_create_surf_ex pattern): full-texture
     * snapshots — the sprite_create_from_surface family, and everything coming
     * through glCopyTexImage2D — are drawn by the GPU into the destination
     * instead of the per-pixel morton loop + full GPU sync below. The GPU
     * handles the tiling, the format conversion and the sideways-screen
     * rotation; typical cost drops from ~8-10ms CPU + sync stall to one quad. */
    if (nova_copy_read_fb_to_texture(bound, xoffset, yoffset, x, y, width, height))
        return;

    /* --- CPU fallback ---------------------------------------------------- *
     * Source = the GL_READ_FRAMEBUFFER binding (same as glReadPixels and the
     * blit path). The screen is stored sideways (axis swap below); FBO content
     * is landscape and copies 1:1 — the old code applied the screen swap to
     * FBO sources too, transposing every FBO readback into garbage. */
    C3D_RenderTarget *src_tgt;
    int src_is_screen;
    if (g.bound_read_fbo != 0) {
        src_is_screen = 0;
        src_tgt = (g.bound_read_fbo < NOVA_MAX_FBOS && g.fbos[g.bound_read_fbo].in_use)
                      ? g.fbos[g.bound_read_fbo].target : NULL;
    } else {
        src_is_screen = 1;
        src_tgt = g.app_target ? g.app_target : g.current_target;
    }
    if (!src_tgt) return;

    C3D_FrameBuf *fb = &src_tgt->frameBuf;
    uint32_t *fb_data = (uint32_t *) fb->colorBuf;
    if (!fb_data) return;

    int fb_w = fb->width;
    int fb_h = fb->height;

    uint32_t *tex_data = (uint32_t *) slot->tex.data;
    if (!tex_data) return;

    /* HW fast path: full-area FBO→tex copy (same tiled layout, same RGBA8
     * format). When source is the screen, the axis-swap rule still applies
     * and we have to keep the per-pixel path. */
#ifndef NOVAGL_DISABLE_GLCOPYTEXSUB_HW
    if (!src_is_screen && slot->fmt == GPU_RGBA8 &&
        x == 0 && y == 0 && xoffset == 0 && yoffset == 0 &&
        width == fb_w && height == fb_h &&
        slot->pot_w == fb_w && slot->pot_h == fb_h) {
        C3D_FrameSplit(0);
        C3D_SyncTextureCopy(fb_data, 0, tex_data, 0,
                            (u32)(fb_w * fb_h * 4), 8);
        return;
    }
#endif

    /* CPU readback needs the queued draws retired first. See
     * nova_midframe_drain: a raw split+wait would park forever here. */
    nova_midframe_drain();

    for (int cy = 0; cy < height; cy++) {
        for (int cx = 0; cx < width; cx++) {
            int logical_x = x + cx;
            int logical_y = y + cy;

            int phys_x, phys_y;
            if (src_is_screen) {
                /* Screen storage is sideways: fb column = logical y, row = x. */
                phys_x = logical_y;
                phys_y = logical_x;
            } else {
                /* FBO storage is landscape — identity mapping (matches the
                 * raw-layout HW fast path above). */
                phys_x = logical_x;
                phys_y = logical_y;
            }

            if (phys_x < 0 || phys_x >= fb_w || phys_y < 0 || phys_y >= fb_h) continue;

            int dst_x = xoffset + cx;
            int dst_y = yoffset + cy;

            if (dst_x < 0 || dst_x >= slot->pot_w || dst_y < 0 || dst_y >= slot->pot_h) continue;

            uint32_t pixel = fb_data[morton_offset_local(phys_x, phys_y, fb_w, fb_h)];

            if (slot->fmt == GPU_RGBA8) {
                tex_data[morton_offset_local(dst_x, dst_y, slot->pot_w, slot->pot_h)] = pixel;
            } else if (slot->fmt == GPU_RGB8) {
                /* Framebuffer texel is 0xRRGGBBAA; drop alpha into a 24-bit
                 * B,G,R destination texel. */
                uint8_t *t8 = (uint8_t *) slot->tex.data;
                uint8_t *o = t8 + (size_t) morton_offset_local(dst_x, dst_y, slot->pot_w, slot->pot_h) * 3;
                o[0] = (uint8_t) ((pixel >> 8) & 0xFF);   /* B */
                o[1] = (uint8_t) ((pixel >> 16) & 0xFF);  /* G */
                o[2] = (uint8_t) ((pixel >> 24) & 0xFF);  /* R */
            } else if (gpu_texfmt_bpp(slot->fmt) == 2) {
                uint16_t *tex16 = (uint16_t *) slot->tex.data;
                uint8_t r = (pixel >> 24) & 0xFF;
                uint8_t g_c = (pixel >> 16) & 0xFF;
                uint8_t b = (pixel >> 8) & 0xFF;
                uint8_t a = pixel & 0xFF;

                uint16_t val = 0;
                if (slot->fmt == GPU_RGBA4) {
                    val = ((r >> 4) << 12) | ((g_c >> 4) << 8) | ((b >> 4) << 4) | (a >> 4);
                } else if (slot->fmt == GPU_RGB565) {
                    val = ((r >> 3) << 11) | ((g_c >> 2) << 5) | (b >> 3);
                } else if (slot->fmt == GPU_RGBA5551) {
                    val = ((r >> 3) << 11) | ((g_c >> 3) << 6) | ((b >> 3) << 1) | (a >> 7);
                } else if (slot->fmt == GPU_LA8) {
                    /* Luminance = Rec.601 weighting of RGB; PICA LA8 = (L<<8)|A. */
                    uint8_t l = (uint8_t) ((r * 77 + g_c * 150 + b * 29) >> 8);
                    val = ((uint16_t) l << 8) | a;
                } else {
                    val = ((r >> 3) << 11) | ((g_c >> 2) << 5) | (b >> 3); // Fallback
                }

                tex16[morton_offset_local(dst_x, dst_y, slot->pot_w, slot->pot_h)] = val;
            }
        }
    }

    C3D_TexFlush(&slot->tex);
}

void glCopyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width,
                      GLsizei height, GLint border) {
    NOVA_TEXLOG("CP  id=%u lvl=%d src=%d,%d %dx%d ifmt=%04X\n",
                active_bound_texture(), (int) level, (int) x, (int) y,
                (int) width, (int) height, (unsigned) internalformat);
    glTexImage2D(target, level, internalformat, width, height, border, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

    glCopyTexSubImage2D(target, level, 0, 0, x, y, width, height);
}


static NovaTexGenCoord g_texgen[NOVA_MAX_TEXTURE_UNITS][4] = {{{0}}};
static int g_texgen_init = 0;

static int texgen_coord_index(GLenum coord) {
    switch (coord) {
        case GL_S: return 0;
        case GL_T: return 1;
        case GL_R: return 2;
        case GL_Q: return 3;
        default:   return -1;
    }
}

static void texgen_ensure_defaults(void) {
    if (g_texgen_init) return;
    g_texgen_init = 1;
    for (int u = 0; u < NOVA_MAX_TEXTURE_UNITS; u++) {
        for (int c = 0; c < 4; c++) {
            g_texgen[u][c].mode = GL_EYE_LINEAR;
            /* Spec defaults: S plane = (1,0,0,0), T = (0,1,0,0), R/Q = 0. */
            g_texgen[u][c].object_plane[0] = (c == 0) ? 1.0f : 0.0f;
            g_texgen[u][c].object_plane[1] = (c == 1) ? 1.0f : 0.0f;
            g_texgen[u][c].object_plane[2] = 0.0f;
            g_texgen[u][c].object_plane[3] = 0.0f;
            memcpy(g_texgen[u][c].eye_plane, g_texgen[u][c].object_plane, sizeof(GLfloat) * 4);
        }
    }
}

void glTexGeni(GLenum coord, GLenum pname, GLint param) {
    texgen_ensure_defaults();
    int c = texgen_coord_index(coord);
    if (c < 0) { gl_set_error(GL_INVALID_ENUM); return; }
    if (pname != GL_TEXTURE_GEN_MODE) { gl_set_error(GL_INVALID_ENUM); return; }
    if (param != GL_OBJECT_LINEAR && param != GL_EYE_LINEAR && param != GL_SPHERE_MAP) {
        gl_set_error(GL_INVALID_ENUM);
        return;
    }
    int u = g.active_texture_unit;
    if (u < 0 || u >= NOVA_MAX_TEXTURE_UNITS) u = 0;
    g_texgen[u][c].mode = (GLenum) param;
}

void glTexGenf(GLenum coord, GLenum pname, GLfloat param) {
    /* The only scalar pname is GL_TEXTURE_GEN_MODE; planes need the *v form. */
    glTexGeni(coord, pname, (GLint) param);
}

void glTexGend(GLenum coord, GLenum pname, GLdouble param) {
    glTexGeni(coord, pname, (GLint) param);
}

void glTexGenfv(GLenum coord, GLenum pname, const GLfloat *params) {
    texgen_ensure_defaults();
    if (!params) return;
    int c = texgen_coord_index(coord);
    if (c < 0) { gl_set_error(GL_INVALID_ENUM); return; }
    int u = g.active_texture_unit;
    if (u < 0 || u >= NOVA_MAX_TEXTURE_UNITS) u = 0;
    NovaTexGenCoord *tg = &g_texgen[u][c];
    switch (pname) {
        case GL_TEXTURE_GEN_MODE:
            glTexGeni(coord, pname, (GLint) params[0]);
            break;
        case GL_OBJECT_PLANE:
            memcpy(tg->object_plane, params, sizeof(GLfloat) * 4);
            break;
        case GL_EYE_PLANE:
            /* Spec: the eye plane is stored transformed by the current
             * inverse-modelview at call time. NovaGL keeps the raw plane
             * (the modelview here is the GL fixed-function stack); a client
             * relying on the exact eye-linear transform would need that
             * multiply — recorded verbabumped on any glLighttim is correct for the common
             * identity-modelview setup. */
            memcpy(tg->eye_plane, params, sizeof(GLfloat) * 4);
            break;
        default:
            gl_set_error(GL_INVALID_ENUM);
            break;
    }
}

void glTexGeniv(GLenum coord, GLenum pname, const GLint *params) {
    if (!params) return;
    if (pname == GL_TEXTURE_GEN_MODE) {
        glTexGeni(coord, pname, params[0]);
        return;
    }
    GLfloat f[4] = {
        (GLfloat) params[0], (GLfloat) params[1],
        (GLfloat) params[2], (GLfloat) params[3]
    };
    glTexGenfv(coord, pname, f);
}

void glTexGendv(GLenum coord, GLenum pname, const GLdouble *params) {
    if (!params) return;
    if (pname == GL_TEXTURE_GEN_MODE) {
        glTexGeni(coord, pname, (GLint) params[0]);
        return;
    }
    GLfloat f[4] = {
        (GLfloat) params[0], (GLfloat) params[1],
        (GLfloat) params[2], (GLfloat) params[3]
    };
    glTexGenfv(coord, pname, f);
}

/* GL_ARB_multitexture immediate texcoord. NovaGL's immediate path tracks a
 * single active texcoord set (PICA TEV samples both units with TEXCOORD0/1
 * but the FFP immediate emitter only carries one). For texture unit 0 this is
 * exactly glTexCoord2f; higher units have no immediate-mode storage, so we
 * apply unit 0 and ignore the rest (matches how the draw path consumes a
 * single texcoord stream). */
void glMultiTexCoord2fARB(GLenum target, GLfloat s, GLfloat t) {
    if (target == GL_TEXTURE0 || target == GL_TEXTURE0_ARB) {
        glTexCoord2f(s, t);
    }
    /* else: unit >= 1 immediate texcoords are not represented; drop silently
     * (no error — valid multitexture call, just unsupported storage here). */
}

void glActiveTextureARB(GLenum texture) { glActiveTexture(texture); }
void glClientActiveTextureARB(GLenum texture) { glClientActiveTexture(texture); }