# Cyano3DS → PICA200 GPU acceleration plan

Target: **CyanogenMod 7.2 / Android 2.3.7 (API 10) on New 3DS / New 3DS XL / New 2DS XL**,
the `cyano3ds` tree at `../cyano3ds`, kernel `linux-3ds` 5.11.

Current state: the bottom panel is driven by `ctr_lcd_fb` on the framebuffer; Android renders
with the software GLES1 stack (`libGLES_android` / PixelFlinger) over `gralloc.default`. Every
frame is composed on the ARM11 and the finished RGB565 landscape image is **CPU-transposed** into
the portrait panel buffer on every page flip (`ctr_blit_rot()` in
`port/kernel/drivers/platform/nintendo3ds/ctr_lcd_fb.c`).

Goal: make the PICA200 do the rasterisation and the final rotate/present, and give Android a real
GLES1.1 driver, **without** writing a Mesa/DRM/KMS stack.

---

## 0. Bottom line

The shortest correct path is not a new GL implementation. It is:

1. a small **Linux kernel character driver** for the PICA200 (`/dev/pica`) that owns GPU power,
   command submission, interrupts and a physically-contiguous GPU arena;
2. a **Linux port of citro3d's PICA state machine** (replace libctru/GSP with that driver);
3. a **Linux port of NovaGL's GLES1.1 front end** on top of citro3d;
4. an **Android EGL/GLES1 vendor library** (`libGLES_pica.so`) plus `egl.cfg`, and later a
   `gralloc.pica` so buffers are GPU-visible;
5. GPU **present/tile/rotate** in the existing fb path, so even non-GL UI gains immediately.

What this buys:

| Layer | Today | After |
|---|---|---|
| App GLES1 games | software PixelFlinger | PICA200 rasterisation, 30–60 fps at 320×240 |
| SurfaceFlinger composition | software GLES | GPU composition through the same EGL driver |
| fb page flip | 230 KB CPU transpose per frame | GPU tile + rotate blit, < ~1.5 ms |
| GLES2 apps | unsupported | still unsupported in v1 (honest `EGL_BAD_CONFIG`/no context) |
| ICS+ | impossible | still impossible (API 10 is the ceiling; this does not change that) |

Realistic effort for one experienced developer: **12–20 weeks** to a stable GLES1.1 path, with a
usable "GPU present + clear/triangle" milestone in the first 3–5 weeks and a first Android app
drawing through it by week 8–12.

The single biggest risk is not the GL translation. It is the **Linux side that does not exist**:
GPU power-up, command submission, IRQ, cache coherency, and physically-contiguous memory. Prove
that with a register-level smoke test before porting a single line of NovaGL.

---

## 1. What "GPU acceleration" means in Cyano3DS

Three separable layers. Ship them in this order; each one is useful alone.

1. **Present acceleration (no Android changes).**
   `ctr_lcd_fb` currently does a tiled CPU transpose from the FCRAM framebuffer into the VRAM
   scanout buffer. Replace that with a GPU pass: tile the linear RGB565 fb with the PPF/display
   transfer engine, then draw a rotated full-screen quad into the panel buffer. The fbdev ABI
   stays identical, so CM7, SurfaceFlinger and every app keep working; the CPU stops burning
   5–15 ms per flip.
2. **Android GLES1.1 (games and GPU composition).**
   A vendor EGL + GLES1 library in `/system/lib/egl/`, selected by `egl.cfg`. Apps that use
   `GLSurfaceView`/`libGLESv1_CM` and SurfaceFlinger's GL composition path get PICA200.
   2D Canvas/Skia UI is still software (Gingerbread has no HWUI); only the composition and the
   GL apps accelerate.
3. **Zero-copy buffer sharing (later).**
   Replace `gralloc.default` with `gralloc.pica`, allocating physically-contiguous buffers from
   the GPU arena as fds. EGL renders directly into app/SurfaceFlinger buffers; no per-frame copy.
   This is an optimisation, not a prerequisite.

Do **not** try to make Android 4.x or GLES2 work in v1. The 3DS GPU has no pixel shader, no MRT,
no depth-texture sampling, and no integer ALU; GLES2 is a separate, much larger project.

---

## 2. Do we want the drivers from `SOURCE_3DS_PORT_PLAN.md`? Direct answer

Yes for two, no for the rest. The plan's "PICA200 drivers" are **Horizon userspace libraries**,
not Linux drivers. They cannot be linked or `dlopen`ed into an Android process as-is, because
every one of them sits on libctru/GSP/Horizon services that do not exist under Linux.

| Project | What it actually is | Use it? | Why |
|---|---|---|---|
| **NovaGL** (`efimandreev0/NovaGL`, MIT) | GLES1.1 → citro3d translator: matrices, VBO, immediate mode, display lists, `GL_COMBINE`→TEV compiler, texture tiling/PoT, FBO, stencil, fog, ETC1/PVRTC | **Yes — port the front end** | It is exactly Android 2.3's API level, and the hard parts (TEV compiler, Morton swizzle, format conversion, fixed-function state) are already written and tested. The Horizon-specific bottom (citro3d/libctru) is replaceable. |
| **citro3d** (`devkitPro/citro3d`, zlib) | Mature PICA200 state machine: attribute layout, TEV, shaders, render targets, command buffer | **Yes — port the core** | Writing this from scratch is the expensive part. It calls only a small libctru surface: `linearAlloc`/`vramAlloc`, `osConvertVirtToPhys`, `GPUCMD_*`, `GX_*`, `gsp*`, `gfx*`, `aptHook`. Replace those; keep the command/state code. |
| **picaGL** (`masterfeizz`) | Old GX-API-era GL1.x layer | **No** | Written against the pre-citro3d GX API; superseded by citro3d/NovaGL. Its "one generic vertex shader + TEV per state" idea is already what NovaGL/citro3d do. |
| **c3dgl** (`SomeRandoLameo`) | Rust `no_std` direct PICA command buffers, GL1.1 subset | **No** (reference only) | Wrong language/runtime for Android 2.3; useful as a second opinion on submission order and vblank discipline, not as code. |
| **Selena / Selena-Rewritten** | GLSL → PICA200 compiler | **Not in v1** | Only relevant if you claim GLES2. Runtime GLSL compilation on an 804 MHz ARM11, on a GPU with no pixel shader, is a project of its own. Revisit after GLES1 is stable, for a whitelist of simple shaders. |
| **sh23ds** (Silent Hill 2) | Custom C engine, own renderer, citro3d | **No** (methodology only) | Not a GL implementation. Steal its frame-budget/instrumentation/texture-cache discipline, nothing else. |
| **Xash3DS, ctrQuake, Quake2CTR, DaedalusX64, sm64-3ds** | Horizon apps/engines | **No** | Same GPU, completely different OS/ABI and no GLES. Their libctru glue is not usable under Linux. |
| **dead-space-3ds-port** | GLES2 → citro3d shim, ~5 s/frame | **No** | The cautionary data point for GLES2 translation; not a code source. |
| **Source `shaderapictr` / `stdshaders`** (the plan's main renderer) | Source-engine device behind `IShaderAPI` | **No** | Source-specific shader model, not GLES. Only the hardware analysis and methodology transfer. |

### 2.1 The one thing the Source plan does *not* have

There is **no Linux PICA200 driver**, not in `linux-3ds`, not in Mesa, not anywhere. The Source plan
also does not have one: its `shaderapictr` is a Horizon userspace device, and its whole stack runs
on libctru/GSP. So the missing piece for Cyano3DS is the kernel driver below, and it is new code.

### 2.2 Why the Horizon libraries cannot just be reused

Concretely, NovaGL/citro3d call:

```
gfxInitDefault()  gfxGetFramebuffer()  gfxScreenSwapBuffers()  gfxSet3D()
aptMainLoop()     aptHook()            svcGetSystemTick()      svcBreak()
linearAlloc()     linearFree()         vramAlloc()/vramFree()  osConvertVirtToPhys()
GPUCMD_*          GX_ProcessCommandList/GX_DisplayTransfer/GX_MemoryFill/GX_TextureCopy
gspSubmitGxCommand()  gspWaitForP3D/PPF/PSC0  gspSetEventCallback()  gxCmdQueue*
hidKeys*()        ndsp* (audio, not GL)
```

Under Linux none of those exist. The GPU registers do, and the panel does, but the OS contract is
different: no GSP sysmodule, no linear heap, no Horizon framebuffers, no apt service. The port is
therefore a **platform layer**, not a recompile. That is why the plan below spends its first
third on the kernel driver.

---

## 3. Hardware facts this design is built around

These are the facts that decide the architecture. Verify each one in Phase 0; do not assume.

### 3.1 Registers and IRQs

| Block | Address | Notes |
|---|---|---|
| GPU external regs (PSC/PDC/PPF/P3D) | `0x10400000–0x10401FFF` | already mapped by `ctr_lcd_fb` for PDC1 at `0x10400500` |
| GPU command list | `0x104018E0/E4` size, `0x104018E8/EC` address, `0x104018F0/F4` kick | size/address in 8-byte units; address in 16-byte units; must end in FINALIZE |
| GPU internal regs | `0x10401000–0x10401FFF` | command-list register writes; IRQ ACK/REQ/CMP/MASK at `0x10401000/40/80/C0..D0` |
| VRAM | `0x18000000–0x18600000` (6 MB; N3DS has 10 MB) | top console at `0x18000000`, bottom scanout at `0x18500000` |
| FCRAM | `0x20000000–0x30000000` (256 MB) | GPU window is only the first 256 MB from `0x18000000`, i.e. **up to `0x28000000`** |
| GPU power | `PDN_GPU_CNT` `0x10141200` (CLK_EN bit 16, NORST_ALL 0x7F); `GX_GPU_CLK` `0x10400004` | sequence already preserved in `arch/arm/mach-ctr/pm.c` |
| GPU protection | `0x10140140` | clear before touching GPU regs |

IRQs (GBATEK numbering; GIC SPI = IRQ − 0x20):

| IRQ | GIC SPI | Source |
|---|---|---|
| 0x28 / 0x29 | 8 / 9 | PSC0 / PSC1 (memory fill) |
| 0x2A / 0x2B | 10 / 11 | PDC0 / PDC1 (top/bottom VBlank, HBlank) |
| 0x2C | 12 | PPF (display transfer / texture copy) |
| **0x2D** | **13** | **P3D (command list done)** |

The kernel already has `GIC_SPI` nodes in `nintendo3ds.dtsi`; the bottom LCD is `lcd@10400500`,
`reg-names = "pdc", "vram"` with the scanout window at `0x18500000`.

### 3.2 The memory-window trap

`dmesg` reports `262144K` (256 MB) available, and `firm_linux_loader` puts the initrd at
`0x27800000–0x28000000`. The PICA200 cannot address FCRAM above **`0x28000000`** when using the
`0x18000000` GPU base. Therefore:

* reserve a **GPU arena below `0x28000000`** in the device tree (not from the page allocator);
* never hand a buffer above `0x28000000` to the GPU;
* keep the initrd where it is; put the arena below it, e.g. `0x25000000–0x27000000` (32 MB), and
  verify no overlap at boot.

Do not use `dma_alloc_coherent()` from the general allocator: the kernel has `CONFIG_CMA=n`, and
large contiguous allocations after Android has fragmented FCRAM will fail. A `no-map`
reserved-memory node owned by the driver is deterministic and testable.

### 3.3 VRAM budget (6 MB, bottom panel uses 0.5 MB)

| Region | Size | Owner |
|---|---|---|
| top console fb | 0x18000000 + ~1.1 MB | `simple-framebuffer` |
| bottom scanout (2× 240×320) | 0x18500000 + 0x80000 | `ctr_lcd_fb` |
| free gap for PICA render targets | ~3.4 MB at 0x18192000 | `/dev/pica` |
| N3DS extra VRAM | 4 MB at 0x18600000 | not mapped today; optional later |

Textures go in the **FCRAM arena**, not VRAM. Render targets, the NovaGL app surface and depth
buffers go in VRAM. That leaves the 3.4 MB gap for one 512×512 RGBA8 app surface (1 MB), one
512×512 D24S8 depth (1 MB), and a couple of FBO targets; it is enough for 320×240 Android.

Switch the bottom panel to **RGB565 scanout** (`nintendo,lcd-bpp = <2>`) if Phase 0 confirms the
panel accepts format 2. That halves the scanout buffers to 150 KB each, removes the BGR byte
conversion, and matches Android's native framebuffer format. `ctr_lcd_fb` already supports it
(`we_set_format`), so this is a one-line DT change plus a test.

### 3.4 No linear textures

PICA200 textures are **8×8 Morton-tiled**, not row-major. There is no linear texture mode. A
render target can be linear (framebuffer) or tiled (sampled as a texture). Consequences:

* Android/gralloc buffers are linear; to sample one as a texture you must tile it (CPU swizzle or
  a PPF display transfer with `OUT_TILED(1)`);
* GPU render targets used as textures (the NovaGL app surface, FBOs) must be tiled, which is why
  citro3d's `C3D_RenderTargetCreateFromTex` requires VRAM;
* the final present from a linear fb must tile it before sampling, or render the quad from a
  temporary tiled copy.

### 3.5 Display transfer has flip, not rotation

`GX_TRANSFER_FLIP_VERT` exists; there is no 90° rotate flag in the transfer engine. The panel is
portrait 240×320, so the final 90° turn must be a **3D blit with a rotated quad**, exactly what
NovaGL does with its "app surface + tilt matrix. Do not expect the DMA engine to do it.

---

## 4. Architecture

```
 Android app / SurfaceFlinger
   │  libGLESv1_CM.so (loader trampoline)
   ▼
 /system/lib/egl/libGLES_pica.so          ← our vendor EGL + GLES1
   ├─ EGL: ANativeWindow, gralloc.default (v1) or gralloc.pica (v2)
   ├─ NovaGL (ported): GL state, matrices, VBO, immediate, display lists,
   │                   GL_COMBINE→TEV, texture tiling/PoT, FBO, fog, ETC1
   ├─ citro3d (ported): PICA state machine, shaders, render targets, command buf
   └─ libpica: ioctl wrappers, linear heap, virt→phys, submit/wait
        │
        ▼
 /dev/pica  (kernel char driver)
   ├─ GPU power/reset (§3.1)
   ├─ per-process linear heap + per-buffer fds (phys, mmap)
   ├─ command-list bounce + FINALIZE + IRQ (P3D/PPF/PSC/PDC1)
   ├─ present: tile + 90° blit + PDC flip
   └─ timeout → reset → -EIO
        │
        ▼
 PICA200 (0x10400000)  ·  VRAM 0x18000000  ·  FCRAM arena < 0x28000000
```

Everything above `/dev/pica` is portable C. Everything below it is 2–3 k lines of kernel C.

### 4.1 What replaces what

| Horizon thing | Linux replacement |
|---|---|
| GSP `gspSubmitGxCommand` + GX queue | `PICA_IOC_SUBMIT` + P3D IRQ |
| `gspWaitForP3D/PPF/PSC0/PDC1` | `PICA_IOC_WAIT` / `PICA_IOC_VBLANK` |
| `linearAlloc` / `vramAlloc` | per-process arena mmap + libctru-derived allocator; VRAM sub-allocator in the driver |
| `osConvertVirtToPhys` | `arena_phys + (ptr - arena_virt)` |
| `gfxGetFramebuffer` / `gfxScreenSwapBuffers` | EGL surface / fb present |
| `aptHook` suspend/resume | kernel suspend notifier; full state re-emit on resume |
| `svcGetSystemTick` / tick counters | `clock_gettime(CLOCK_MONOTONIC)` |
| `hid*` | Android input already handled by evdev; not needed for GL |

---

## 5. Kernel driver: `/dev/pica`

This is the critical path. Build it before porting any GL code.

### 5.1 Files and build

```
port/kernel/drivers/platform/nintendo3ds/
    pica.c              core: probe, regs, power, IRQ, /dev, /proc
    pica_cmd.c/.h       PICA command-list builder (headers, masks, FINALIZE)
    pica_mem.c/.h       arena + VRAM buddy allocator, per-buffer anon fds
    pica_present.c      PPF tile + rotated 3D blit + PDC select
    pica_shbin.h        precompiled present vertex/fragment shader (generated)
port/kernel/configs/nintendo3ds_android_defconfig   CONFIG_CTR_PICA=y
port/scripts/apply-kernel-port.sh                   DTS node + reserved-memory
```

The driver must be built-in, not a module: it is needed before Android and it owns the panel
present path.

### 5.2 Device-tree nodes

```dts
reserved-memory {
    #address-cells = <1>;
    #size-cells = <1>;
    ranges;

    pica_arena: pica-arena@25000000 {
        reg = <0x25000000 0x02000000>;   /* 32 MB, below the 0x28000000 GPU limit */
        no-map;
    };
};

pica: gpu@10400000 {
    compatible = "nintendo,3ds-pica";
    reg = <0x10400000 0x2000>,       /* GPU external + internal regs */
          <0x18000000 0x600000>,     /* VRAM */
          <0x10400500 0x100>;        /* PDC1 (shared with ctr_lcd_fb) */
    reg-names = "gpu", "vram", "pdc";
    memory-region = <&pica_arena>;
    interrupts = <GIC_SPI 13 IRQ_TYPE_EDGE_RISING>,  /* P3D */
                 <GIC_SPI 12 IRQ_TYPE_EDGE_RISING>,  /* PPF */
                 <GIC_SPI 8  IRQ_TYPE_EDGE_RISING>,  /* PSC0 */
                 <GIC_SPI 9  IRQ_TYPE_EDGE_RISING>,  /* PSC1 */
                 <GIC_SPI 11 IRQ_TYPE_EDGE_RISING>;  /* PDC1 VBlank */
    interrupt-names = "p3d", "ppf", "psc0", "psc1", "pdc1";
    nintendo,vram-size = <0x600000>;
};
```

Exact trigger types are a Phase 0 test; if edge does not fire, try level-high. The PDC1 IRQ may be
shared with `ctr_lcd_fb`; use `IRQF_SHARED` or skip VBlank IRQ and poll `PDC_SELECT`.

### 5.3 GPU power-up

Use the sequence already preserved in `pm.c` (and documented by 3dbrew/fastboot3DS) as a reference,
implement it clean-room in `pica.c`:

```
clear 0x10140140 (GPUPROT)
PDN_GPU_CNT = CLK_EN                     ; clock on, resets asserted
udelay(12)
PDN_GPU_CNT = CLK_EN | NORST_ALL         ; release resets
GX_GPU_CLK  = 0x100
PSC_VRAM    = 0                          ; all VRAM banks enabled
PSC_FILL0_CNT = PSC_FILL1_CNT = PPF_CNT = 0
P3D_UNK (0x10401000) = 0
IRQ_MASK_LOW = 0xFFFFFFF0 / HIGH = 0xFFFFFFFF
IRQ_CMP0 = 0x12345678  ; IRQ_REQ0 = 0x12345678 ; IRQ_AUTOSTOP = 1
```

Do **not** clear all of VRAM: the top console and the bottom scanout live there. Zero only the
PICA-owned gap and the arena. Do not touch PDC timing/format (owned by the bootloader/fb driver)
except the `lcd-bpp` experiment and the final `PDC_SELECT`.

### 5.4 Memory model

Two allocation classes:

* **Per-process linear heap** — one contiguous mmap per open file, default 8 MB (SurfaceFlinger
  12 MB). Userspace allocates sub-blocks with a libctru-derived `linearAlloc`. This makes
  `osConvertVirtToPhys()` a subtraction and matches citro3d's expectations.
* **Per-buffer fds** — `PICA_IOC_ALLOC_BUFFER` returns an anonymous fd backed by the arena (or
  VRAM). `mmap()` maps it; `PICA_IOC_PHYS` returns its physical address. This is the shape
  Android gralloc needs, and it lets a buffer be shared across processes by fd.

Map both with `pgprot_writecombine` initially: CPU writes are sequential (textures, VBOs, command
lists) and the GPU never has to wait for a cache clean. CPU reads are slow, but the driver only
reads for smoke tests/readback; use a cached bounce buffer there. If later profiling shows a
problem with cached client buffers, add explicit clean/invalidate ioctls and a cached class.

VRAM is a separate buddy allocator over the free gap `0x18192000–0x18500000`; the fb driver's
scanout window at `0x18500000` is excluded. Refuse allocations that overlap it.

### 5.5 ioctl API (sketch)

```c
struct pica_arena { __u32 size; __u32 flags; __u64 phys; __u64 mmap_off; };
struct pica_buf   { __u32 size; __u32 align; __u32 flags; __s32 fd; __u64 phys; };
struct pica_submit {
    __u64 cmd_phys; __u32 cmd_size; __u32 flags;  /* FINALIZED, FLUSH, ... */
    __u32 seq; __u32 generation;
};
struct pica_present {
    __u64 src_phys; __u64 dst_phys;
    __u16 src_w, src_h, dst_w, dst_h;
    __u16 src_stride; __u8 src_fmt, dst_fmt; __u8 rotate;
};
struct pica_info { __u32 gpu_id, vram_size, arena_size, clock_hz; };

#define PICA_IOC_MAP_ARENA   _IOWR('P', 0x01, struct pica_arena)
#define PICA_IOC_ALLOC_BUF   _IOWR('P', 0x02, struct pica_buf)
#define PICA_IOC_PHYS        _IOR ('P', 0x03, __u64)
#define PICA_IOC_SUBMIT      _IOWR('P', 0x04, struct pica_submit)
#define PICA_IOC_WAIT        _IOWR('P', 0x05, struct pica_submit)
#define PICA_IOC_PRESENT     _IOW ('P', 0x06, struct pica_present)
#define PICA_IOC_VBLANK      _IOW ('P', 0x07, __u32)
#define PICA_IOC_RESET       _IO  ('P', 0x08)
#define PICA_IOC_INFO        _IOR ('P', 0x09, struct pica_info)
```

`PICA_IOC_SUBMIT` copies the command list into a kernel bounce buffer, appends the FINALIZE
command (`0x12345678` + header for register 0x0010) if the user did not, sets
`IRQ_CMP0/REQ0`, kicks `CMDBUF_SIZE/ADDR/JUMP`, and returns a sequence number. `PICA_IOC_WAIT`
sleeps on a waitqueue until the P3D IRQ or a 100 ms timeout. Serialise submissions with a mutex;
the GPU is one device. On timeout, reset the GPU, bump a generation counter, wake all waiters with
`-EIO`, and let userspace recreate state.

`PICA_IOC_PRESENT` is the fb path: PPF-tile the linear source into VRAM, wait PPF; draw a rotated
full-screen quad sampling that tile, wait P3D; return. The fb driver keeps writing
`PDC_SELECT` after the call (so the existing flip/latch logic is unchanged).

### 5.6 Present details

* Source: the fb driver's FCRAM buffer, 320×240 RGB565, stride 640.
* Step 1: PPF display transfer, `IN_FORMAT(RGB565)`, `OUT_FORMAT(RGB565)`, `OUT_TILED(1)`, into a
  tiled 512×256 (POT) texture in VRAM. If PPF tiling does not produce a PICA-compatible layout,
  fall back to a CPU swizzle into the tiled texture; that still removes the 90° transpose cost.
* Step 2: one full-screen quad with a precompiled `.pica` vertex shader that applies the 90°
  rotation and the landscape→portrait scale; TEV = texture × vertex colour, alpha off; depth
  off; scissor off. Output to the panel scanout buffer (RGB565 if `lcd-bpp=2`, else RGB8/BGR).
* Step 3: wait P3D, return. The caller flips PDC after the blit is complete.
* If the GPU path fails or times out, fall back to `ctr_blit_rot()`; the user must never get a
  black screen because a shader blob is wrong.

The present shader is generated at build time (picasso) and embedded as a C array. It is the only
shader the kernel owns; all other shaders live in userspace.

### 5.7 Suspend/resume, reset, security

* Suspend: wait for GPU idle; for **screen-off** sleep nothing is powered down, so keep VRAM.
  For **deep sleep** (`ctr_deep_sleep=1`) VRAM is lost; either declare GPU+deep-sleep unsupported
  in v1 or save the PICA-owned VRAM (≤3.4 MB) into the arena and restore it. Textures in FCRAM
  survive; render targets can be redrawn.
* Reset: on a P3D timeout, pulse `PDN_GPU_CNT` (clock/reset), re-run init, invalidate all fences.
  Userspace gets `-EIO` and must recreate PICA objects; the EGL driver marks all state dirty.
* Security: PICA has no MMU, so a submitted command list can address any GPU-visible memory.
  Validate that command buffers and buffers are inside the caller's arena/allocations, cap
  submission sizes, and do not pretend this is a secure multi-tenant GPU. This is a single-user
  console; document the limitation.

---

## 6. Userspace platform layer (`libpica` + `libctru-linux`)

This is the "shim" that makes citro3d/NovaGL compile on bionic without Horizon. Keep it small and
separate; do not fork libctru wholesale.

```
port/gpu/
  libpica/       ioctl wrappers, arena mmap, linearAlloc/linearFree, virt→phys,
                 cache helpers, fence wait, tick counters
  ctru/          compat 3ds.h/c3d types, GPUCMD_* command buffer, GX_* builders,
                 gfx* stubs, aptHook stub, svcBreak, gsp event shims
  citro3d/       vendored citro3d, patched only at the platform boundary
  novagl/        vendored NovaGL, patched only at 3ds.h/EGL/GLFW/screen boundary
  egl/           libGLES_pica.so: EGL 1.4 + GLES1 entry points
  gralloc/       gralloc.pica (phase C)
  tests/         pica-smoke, pica-present, glsmoke, glbench, screenshot
```

### 6.1 What to port from libctru (and what not to)

Port (small, pure C):

* `GPUCMD_*` — command buffer append (headers, masks, incremental writes, FINALIZE). ~200 lines.
* `GX_ProcessCommandList` → `PICA_IOC_SUBMIT`.
* `GX_DisplayTransfer`, `GX_MemoryFill`, `GX_TextureCopy` → PPF/PSC register writes + `PICA_IOC_WAIT`.
* `gspSetEventCallback`/`gspWaitFor*` → our waitqueue/fence API.
* `osTickCounter*` → `clock_gettime`.

Do **not** port: GSP IPC, `gxCmdQueue` internals, `apt`, HID, NDSP, filesystem, threading. Citro3d
only needs a handful of these; replacing `gxCmdQueue` with `submit+wait` is simpler than emulating
GSP's queue.

### 6.2 `osConvertVirtToPhys`

Because each process has one contiguous arena mmap, this is:

```c
u32 osConvertVirtToPhys(const void *p) {
    return (u32)(pica_arena_phys + ((uintptr_t)p - pica_arena_virt));
}
```

For external buffers (gralloc fds), add a small sorted mapping table or a `pica_phys_of(ptr)`
lookup. Do not guess; a wrong physical address is a GPU hang, not an error code.

### 6.3 Shader binaries

Compile the `.pica` sources on the host with **picasso** at build time; embed the `.shbin` arrays.
Do not put a shader assembler in the 804 MHz ARM11 at runtime. NovaGL ships six vertex-shader
variants (full, basic, texmtx, clipspace, lighting, cube); keep them. The kernel present blob is a
seventh, tiny one.

### 6.4 Build toolchain

The userspace GL library must be built with the **CM7/Android toolchain** (`arm-linux-androideabi`,
bionic, `armeabi-v6l`, `-march=armv6 -mfpu=vfp -mfloat-abi=softfp`), not devkitARM/newlib. The
kernel driver uses `arm-linux-gnueabi-` as the rest of the kernel does. The shader compiler runs on
the host. Put the library in an `Android.mk` under
`device/nintendo/nintendo3ds/gpu/` with `LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/egl`
so `make droidcore` installs it, or build it in `port/gpu` and copy it in
`build-cm7-source.sh`; the former is less fragile.

---

## 7. GLES1.1: porting NovaGL

NovaGL is MIT, ~20 C files, and already implements the API Android 2.3 actually uses. Port it in
this order, testing after each step:

1. **Matrix/state/raster** — `matrix.c`, `state.c`, `raster.c`, `current.c`: pure C, should
   compile with a compat header and no changes beyond `#include`.
2. **Draw + VBO + immediate + display lists** — `draw.c`, `vbo.c`, `vertex_array.c`,
   `immediate.c`, `display_list.c`. Replace `linearAlloc`/`linearFree`; keep the ring buffers.
3. **Textures** — `texture.c` (the 204 KB file): keep the Morton LUT, PoT padding, format
   conversion, residency ladder. Add:
   * native **ETC1** passthrough (`GL_OES_compressed_ETC1_RGB8_texture`) — Android games use it;
   * a **GPU tile upload** fast path using the PPF display transfer for large linear uploads;
   * an `EGLImage`/gralloc later, not now.
4. **TEV / fixed-function lighting / fog / stencil** — `lookup.c`, `fog.c`, `gas.c`; use
   citro3d's `C3D_TexEnv` and `C3D_LightEnv`. NovaGL's own notes say fixed-function lighting is
   rarely used by Android games; keep it but do not optimise it first.
5. **FBO / app surface / final blit** — `framebuffer.c`: keep NovaGL's "app surface is a POT
   render target, final pass applies the 90° tilt" model. This is the proven way to hide the
   portrait panel from GL.
6. **EGL** — replace `src/egl.c`/`nova_glfw.c` with the Android `libGLES_pica.so` below. Do not
   ship `splashscreen.c`; no "Powered by NovaGL" frame in a phone UI.

### 7.1 What GLES1.1 coverage to claim

Advertise core GLES1.1 plus the extensions that 2010–2012 games actually use:

```
GL_OES_vertex_buffer_object   GL_OES_framebuffer_object
GL_OES_compressed_ETC1_RGB8_texture
GL_OES_draw_texture           GL_OES_blend_subtract
GL_OES_blend_func_separate    GL_OES_blend_equation_separate
GL_OES_texture_cube_map       GL_OES_texture_env_crossbar
GL_OES_stencil_wrap           GL_OES_stencil1/4/8
GL_OES_texture_npot (emulated by PoT resize)
GL_EXT_texture_format_BGRA8888 (if cheap)
```

Do **not** advertise `GL_OES_fixed_point` until the fixed-point entry points are actually
implemented; a wrong extension string makes games take a path they cannot run.

### 7.2 Multiple contexts and multi-process state

Citro3d is a singleton per process; Android gives you SurfaceFlinger's context and the app's
context in different processes, plus possibly more than one context in one process. The GPU has
one global state and no context save/restore. Two rules:

* **One EGL context per process** in v1. Return `EGL_BAD_CONTEXT` for a second. SurfaceFlinger and
  each app are separate processes, which is the normal case.
* **Re-emit all PICA state at the start of every frame** (or at least after any submit from
  another process). The command list becomes self-contained, so interleaving between processes is
  harmless. The cost is a few KB per frame. Add `C3D_ForceFullState()` (set every `C3DiF_*` dirty
  flag plus texenv/uniforms) and call it from `eglMakeCurrent`/frame begin. Optimise with a
  kernel-returned generation counter later, not before the first working app.

---

## 8. Android integration

### 8.1 EGL loader

CM7's `libEGL` loader (AOSP GB `opengl/libs/EGL/Loader.cpp`) reads
`/system/lib/egl/egl.cfg`, whose format is `%u %u %s` = `display impl tag`, and tries
`libGLES_<tag>.so` first, then `libEGL_<tag>.so` + `libGLESv1_CM_<tag>.so` +
`libGLESv2_<tag>.so`. `IMPL_SOFTWARE=0`, `IMPL_HARDWARE=1`.

Ship:

```
/system/lib/egl/egl.cfg
    0 1 pica
    0 0 android          # keep the software renderer as a fallback

/system/lib/egl/libGLES_pica.so          # combined EGL 1.4 + GLES1.1
# optional split:
# /system/lib/egl/libEGL_pica.so
# /system/lib/egl/libGLESv1_CM_pica.so
# no libGLESv2_pica.so: ES2 contexts fail cleanly
```

`libGLES_pica.so` must export `eglGetProcAddress` and the standard EGL/GL entry points; the loader
uses `dlsym` plus `eglGetProcAddress`. Do not link it against `libEGL` (it *is* the implementation).

### 8.2 EGL surface/swap flow

```
eglCreateWindowSurface(dpy, cfg, ANativeWindow *win, attrs)
    store win; libEGL has already set the buffer geometry from EGL_NATIVE_VISUAL_ID

eglMakeCurrent(...) / first draw
    window->dequeueBuffer(&buf)
    map buf via gralloc; get phys (v2) or use a private VRAM render target (v1)
    create a PICA render target/framebuffer for this buffer
    apply NovaGL's 90° tilt if rendering directly to the panel; otherwise landscape

draw calls -> citro3d command list

eglSwapBuffers(...)
    finish command list, submit, wait
    if v1 (gralloc.default): blit the private target into buf->base (CPU or GPU copy)
    window->queueBuffer(buf, ...)
    if swap interval != 0: wait for PDC1 VBlank
```

v1 (stock `gralloc.default`, ashmem) is a CPU copy of 150 KB/frame. That is acceptable for the first
working Android milestone and avoids forking gralloc. v2 (`gralloc.pica`) removes the copy and is
the performance target.

### 8.3 gralloc phases

* **v1 — keep `gralloc.default`.** Buffers are ashmem, linear, not GPU-addressable. EGL renders to
  a private VRAM target and copies at swap. SurfaceFlinger uploads layer pixels with
  `glTexImage2D`; the GL driver swizzles/tiles them (NovaGL's existing path), or uses a PPF tile
  upload. No HAL changes, fastest route to "Android boots with GPU GL".
* **v2 — `gralloc.pica`.** Fork `hardware/libhardware/modules/gralloc` (small): replace
  `ashmem_create_region` with `PICA_IOC_ALLOC_BUF`, use the returned fd as the handle, return the
  phys on demand. `gralloc_register_buffer` maps the fd. This makes buffers zero-copy and lets EGL
  render directly into app buffers. Add a `GRALLOC_USAGE_HW_FB` path that still uses the kernel
  framebuffer.
* **v3 — tiled buffers / direct scanout.** Optional: allocate app buffers tiled (or detile on CPU
  access), and let SurfaceFlinger's EGL render directly into the current panel back buffer with a
  rotated projection, eliminating the fb present pass entirely.

### 8.4 Device tree / build changes in this repo

| File | Change |
|---|---|
| `port/kernel/configs/nintendo3ds_android_defconfig` | `CONFIG_CTR_PICA=y`, debug option |
| `port/scripts/build-kernel.sh` | enforce `CTR_PICA` like `CTR_LCD_FB` |
| `port/scripts/apply-kernel-port.sh` | add the `pica` DTS node + reserved-memory + Makefile/Kconfig |
| `port/kernel/drivers/platform/nintendo3ds/{Makefile,Kconfig}` | driver entry |
| `port/userland/device/nintendo3ds/BoardConfig.mk` | stop saying "no GPU"; add `BOARD_EGL_CFG`/prebuilt staging if needed |
| `port/userland/device/nintendo3ds/device_nintendo3ds.mk` | `libGLES_pica`, `egl.cfg`, `gralloc.pica` (v2) |
| `port/userland/device/nintendo3ds/egl/egl.cfg` | new |
| `port/userland/device/nintendo3ds/gpu/Android.mk` | build the GL library with the CM7 toolchain |
| `port/scripts/build-cm7-source.sh` | replace the "force software GLES" step with "install pica EGL if present, keep software fallback"; `ro.opengles.version=65536` stays |
| `port/scripts/mkinitramfs.sh` | `/dev/pica` permissions/ueventd rule |
| `README.md`, `docs/SCOPE.md`, `docs/CM7.md` | update after the first working milestone, not before |

`ro.opengles.version=65536` is correct for GLES1.1 and should **not** be bumped to `131072` until a
real GLES2 implementation exists.

---

## 9. Phases, gates and effort

Each phase ends in something runnable on hardware. If a gate fails, stop or fall back; do not
carry a broken assumption into the next phase.

### Phase 0 — Facts and smoke test (1–2 weeks)

* Read the CM7 `Loader.cpp`/`egl.cfg`/`gralloc.default` sources and write a one-page ABI note.
* Add a throwaway `pica_smoke` kernel module + userspace tool: map GPU regs, clear GPUPROT, power
  up, submit a memory-fill command list to a VRAM buffer, wait for P3D, read back via PPF.
* Verify: P3D/PPF IRQ numbers and trigger type; GPU can read/write the reserved FCRAM arena and
  VRAM; `lcd-bpp=2` works; command-list FINALIZE semantics.
* **Gate G0:** a known pattern appears in a readback buffer and the P3D IRQ fires within 10 ms.
  If not, stop and keep the software renderer.

### Phase 1 — `/dev/pica` + GPU present (2–3 weeks)

* Implement `pica.c`, `pica_mem.c`, `pica_cmd.c`, `pica_present.c`, ioctls, `/proc/pica`.
* Allocate the 32 MB arena from reserved-memory; per-process heaps; per-buffer fds; VRAM
  sub-allocator; WC mappings.
* PPF tile + rotated blit present; hook `ctr_fb_pan_display` behind `pica_present=1` (module
  param or DT property).
* Add `pica-present` and `pica-bench` userspace tools.
* **Gate G1:** the Android UI still boots with `pica_present=1`, the flip is visually correct for
  1 hour, and the flip time drops versus `ctr_blit_rot()`. Fallback works if the blob is missing.

### Phase 2 — citro3d on Linux (2–3 weeks)

* Vendor citro3d; add `ctru/` compat: `GPUCMD`, `GX_*`, `gfx*`, `aptHook`, `svc*`, `osTick*`.
* Implement `libpica` arena/linearAlloc/virt→phys/submit/wait.
* Render `C3D_Clear` + a triangle + a textured quad into a VRAM target; present via `/dev/pica`.
* **Gate G2:** 10-minute run at 60 fps cap with no P3D timeouts; `C3D_GetProcessingTime`-style
  timings available via `clock_gettime`.

### Phase 3 — NovaGL / GLES1 standalone (2–3 weeks)

* Port matrix/state/draw/VBO/immediate/display lists/textures/TEV/FBO; compile with the Android
  toolchain.
* Build `glsmoke` as a native Linux/Android binary: EGL pbuffer, clear, triangle, textured quad,
  blend, stencil, FBO, `glReadPixels`; compare screenshots to the software renderer.
* Add ETC1, `GL_OES_draw_texture`, separate blend, NPOT emulation.
* **Gate G3:** all `glsmoke` cases pass on hardware; no GPU hang; texture upload ≤ 4 ms for
  256×256 RGBA8 (or ≤ 1 ms via PPF).

### Phase 4 — Android EGL (2–3 weeks)

* Implement `libGLES_pica.so`: EGL configs, window/pbuffer surfaces, `ANativeWindow`
  dequeue/queue, swap interval, `eglGetProcAddress`, GL entry points.
* Install `egl.cfg`, `libGLES_pica.so`; keep `libGLES_android` as display 0/impl 0 fallback.
* Boot CM7; confirm SurfaceFlinger uses the hardware implementation (`logcat`), the launcher
  still draws, and `glsmoke` runs as an app.
* **Gate G4:** CM7 boots to ADWLauncher with GPU composition; a GLES1 test app renders; switching
  between app and launcher does not hang. If the EGL ABI fight is too large, fall back to
  Phase 1-only (GPU present) and keep software GL.

### Phase 5 — App compatibility and performance (4–6 weeks)

* Test the installed game set (2D GLES1 titles such as Bejeweled/Chuzzle, plus any 3D GLES1).
* Fix TEV/state/texture/draw-texture gaps found by real apps; add per-app workarounds only when
  they are real PICA limits.
* Profile: CPU command build, texture upload, present, composition; tune the app surface size,
  texture residency (VRAM vs FCRAM), swap interval.
* **Gate G5:** at least three GLES1 apps run at ≥ 30 fps at 320×240 for 30 minutes; no
  regressions in non-GL apps.

### Phase 6 — gralloc.pica / zero-copy (optional, 3–4 weeks)

* Fork `gralloc.default`; allocate buffers from `/dev/pica`; EGL renders directly into them.
* SurfaceFlinger layer uploads become GPU tile transfers or direct tiled sampling.
* Optional direct scanout (composition directly into the panel buffer).
* Optional N3DS 10 MB VRAM mapping.
* **Gate G6:** measurable improvement over v1 (target: composition + present under 6 ms/frame)
  and no buffer-lifetime bugs.

### Effort summary

| Phase | Weeks | Risk |
|---|---|---|
| 0 facts/smoke | 1–2 | **High** (GPU/IRQ/clock unknown) |
| 1 driver + present | 2–3 | Medium |
| 2 citro3d port | 2–3 | Medium |
| 3 NovaGL port | 2–3 | Medium |
| 4 Android EGL | 2–3 | **High** (GB EGL/gralloc ABI) |
| 5 app/perf | 4–6 | High (unknown game quirks) |
| 6 zero-copy | 3–4 | Low/medium |

A solo developer should budget **4–5 months** for a solid result, not 6 weeks. The good news is
that Phase 1 alone is a visible win and Phase 4 can be abandoned without losing it.

---

## 10. Memory budget

| Pool | Size | Notes |
|---|---|---|
| FCRAM GPU arena (reserved) | 32 MB at `0x25000000` | per-process heaps + shared buffers |
| VRAM PICA gap | ~3.4 MB at `0x18192000` | render targets, app surface, depth |
| VRAM bottom scanout | 0x80000 at `0x18500000` | owned by `ctr_lcd_fb` |
| Top console | ~1.1 MB at `0x18000000` | untouched |
| Command buffers | 256–512 KB/process | in the arena |
| Textures | 8–16 MB | FCRAM, LRU; VRAM only for hot/RT |
| App surface (POT) | 512×512 RGBA8 = 1 MB + 1 MB depth | VRAM |
| FBOs | 1–2 MB | VRAM, evictable |

Android loses 32 MB of its 256 MB to the arena. If that is unacceptable, start with 16 MB and
grow after measuring; 16 MB is enough for 320×240 textures plus command/VBO buffers. Do not shrink
below ~8 MB or texture thrash will dominate.

---

## 11. Performance model and instrumentation

Frame budget at 60 fps is 16.7 ms; target **30 fps (33 ms)** for the first Android milestone.

Instrument from day one:

* `/proc/pica`: submits, waits, timeouts, resets, arena/VRAM used, last/first P3D time, flip count.
* Userspace: `clock_gettime(CLOCK_MONOTONIC)` around command build, submit/wait, texture upload,
  `eglSwapBuffers`.
* `pica-bench`: memory fill bandwidth, PPF tile bandwidth, rotated blit time, triangle throughput,
  texture upload for 64/128/256/512.
* Android: `dumpsys SurfaceFlinger`, `logcat` EGL init, `adb shell` frame timing; `top` to see
  whether the CPU or GPU is the bottleneck.

Expected costs (to be validated, not assumed):

| Operation | Target |
|---|---|
| fb tile + rotate present | < 1.5 ms |
| `glClear` 320×240 | < 0.5 ms |
| full-screen textured quad | < 1 ms |
| 1,000 textured quads | < 5 ms |
| 256×256 RGBA8 upload (CPU swizzle) | < 4 ms |
| 256×256 RGBA8 upload (PPF tile) | < 1 ms |
| SurfaceFlinger composition (2 layers) | < 4 ms |

If the texture upload is the bottleneck, the first fix is the PPF tile path, not a faster CPU
swizzle. If the command build is the bottleneck, reduce per-frame state (but keep the full-state
re-emit until multi-process correctness is solved another way).

---

## 12. Compatibility scope (write this down before coding)

In scope for v1:

* GLES1.1 core: matrices, client arrays, VBO, immediate mode, display lists, textures 2D/cube,
  TEV-based `GL_COMBINE`, alpha test/blend, depth, stencil, scissor, fog, FBO, `glReadPixels`.
* ETC1, `GL_OES_draw_texture`, separate blend, NPOT emulation, PoT resize.
* Android 2.3's EGL 1.4 subset used by SurfaceFlinger and `GLSurfaceView`.
* One GL context per process; full state re-emit per frame.

Out of scope / explicitly cut:

* GLES2, GLSL, shaders as an API, MRT, depth textures, occlusion queries, MSAA, ETC2, DXT/BCn.
* Multiple EGL contexts per process (v1), shared contexts, `EGLImage`/camera/video textures.
* Float textures, 3D textures, anisotropic filtering, cubemap filtering beyond PICA.
* ICS+ / HWUI / RenderScript / OpenCL.
* Deep sleep with GPU state preserved (v1; screen-off sleep is fine).

When a feature is cut, make it fail cleanly: no black surfaces. NovaGL's rule ("fallback entry
renders the base texture unlit plus a log, never a silent black surface") is the right one.

---

## 13. Risks and mitigations

| Risk | Likelihood | Mitigation |
|---|---|---|
| GPU power/clock/IRQ sequence wrong | Medium | Phase 0 smoke test; poll `PSC_STAT`/`IRQ_STAT` if IRQ fails; fallback to software present |
| PICA cannot address a buffer above 0x28000000 | Certain if ignored | reserved arena below the limit; validate every phys |
| Cache coherency corruption | Medium | WC mappings for GPU memory; cached bounce for readback; explicit clean/invalidate if cached class is added |
| PPF tiling layout not PICA-compatible | Medium | CPU swizzle fallback; test with a known texture |
| PICA render-to-linear-framebuffer slow or unsupported | Medium | render to VRAM tiled target, then PPF/blit to linear; measure |
| Android EGL/gralloc ABI mismatch | **High** | Phase 0 ABI note; v1 keeps `gralloc.default`; keep software EGL as fallback |
| Multi-process GPU state corruption | High if ignored | full state re-emit per frame; one context per process |
| GPU hang takes down the UI | Medium | 100 ms timeout, reset, `-EIO`, recreate; present falls back to CPU |
| Texture upload too slow | Medium | PPF tile upload; VRAM residency for hot textures; cap texture sizes |
| VRAM exhaustion | Medium | VRAM only for RT/depth/hot; textures in FCRAM; LRU |
| Deep sleep loses VRAM | Low (off by default) | declare unsupported in v1; screen-off sleep keeps VRAM |
| Licensing | Low | NovaGL MIT, citro3d zlib, libctru zlib; keep notices; do not copy GPLv3 fastboot3DS code |
| Scope creep to GLES2 | High | explicit v1 scope; GLES2 is a separate project |

---

## 14. Repository layout and build

```
cyano3ds/
  port/kernel/drivers/platform/nintendo3ds/pica*.c/.h
  port/kernel/configs/nintendo3ds_android_defconfig
  port/scripts/apply-kernel-port.sh          # DTS + Makefile/Kconfig
  port/scripts/build-kernel.sh               # enforce CONFIG_CTR_PICA
  port/gpu/
    libpica/       ioctl + allocator + virt→phys + fences
    ctru/          compat headers, GPUCMD, GX_*, gfx*, apt/svc shims
    citro3d/       vendored, patched at platform boundary
    novagl/        vendored, patched at 3ds.h/EGL/GLFW/screen boundary
    egl/           libGLES_pica.so sources + Android.mk
    gralloc/       gralloc.pica sources (phase 6)
    tests/         pica-smoke, pica-present, glsmoke, glbench, screenshot
  port/userland/device/nintendo3ds/
    egl/egl.cfg
    gpu/Android.mk
    BoardConfig.mk
    device_nintendo3ds.mk
  port/scripts/build-cm7-source.sh           # install pica EGL, keep software fallback
  port/scripts/mkinitramfs.sh                # /dev/pica permissions
```

Build order:

1. kernel: `bash port/scripts/build-kernel.sh` (driver + DTB + zImage);
2. userspace: `make -C port/gpu` with the CM7 Android toolchain, producing
   `libGLES_pica.so`, `gralloc.pica.so` (later), and test binaries;
3. CM7: `bash port/scripts/cm7-rootless.sh build`, then `package`, with the GPU staging step;
4. SD: `bash port/scripts/mksd.sh --with-android`;
5. hardware: boot, `dmesg | grep pica`, `cat /proc/pica`, run `pica-smoke`, then Android.

Do not put the GL library in the initramfs: it is an Android `/system` library and must be built
with bionic. The kernel driver is built-in.

---

## 15. Test plan

| Test | What it proves | Where |
|---|---|---|
| `pica-smoke` | GPU power, command list, FINALIZE, P3D IRQ, readback | initramfs/Android shell |
| `pica-present` | PPF tile + rotated blit correctness; timing | initramfs |
| `pica-bench` | fill/transfer/triangle/upload numbers | initramfs |
| `glsmoke` | EGL config/context, clear, triangle, texture, blend, stencil, FBO, readpixels | Android binary |
| `glbench` | 1k quads, texture upload, fill rate | Android binary |
| screenshot diff | GL output vs software reference | host |
| 30-min loop | no GPU hang, no fd/memory leak, no thermal throttle | hardware |
| app matrix | 2D/3D GLES1 games, launcher, browser, settings | hardware |
| suspend/resume | screen-off sleep, deep sleep (expected fail) | hardware |
| low memory | app kill/restart, arena free | hardware |

Log everything through `/dev/log`/`logcat` and `/proc/pica`; hardware bring-up without counters is
guesswork.

---

## 16. First concrete steps (do these before writing the plan's later phases)

1. Read CM7's `opengl/libs/EGL/Loader.cpp`, `egl.cpp`, `hardware/libhardware/modules/gralloc/`
   and write `port/gpu/NOTES-ABI.md`: exact `egl.cfg`, `ANativeWindow` contract, gralloc handle
   layout, `private_handle_t` size. This decides whether v1 can avoid forking gralloc.
2. Add `pica_smoke` (module or built-in) that maps `0x10400000`, clears GPUPROT, powers up,
   submits a memory-fill list to `0x181A0000`, waits for P3D, and reads back with PPF.
3. Verify the P3D IRQ (`GIC_SPI 13`) and PPF IRQ (`GIC_SPI 12`); if edge fails, try level.
4. Verify the GPU can access the reserved FCRAM arena (`0x25000000`) and that Linux memory above
   `0x28000000` is never handed to it.
5. Implement `PICA_IOC_ALLOC_BUF`/`MAP_ARENA`/`SUBMIT`/`WAIT` and a userspace `pica-smoke` that
   does it all through `/dev/pica`.
6. Implement the PPF tile + rotated present and wire it into `ctr_fb_pan_display` behind a flag;
   measure CPU vs GPU flip.
7. Port `GPUCMD`/`GX_*` shims and render a citro3d clear + triangle to a VRAM target; present it.
8. Port NovaGL's matrix/state/draw/texture subset; run `glsmoke` as a standalone EGL pbuffer.
9. Implement `libGLES_pica.so` + `egl.cfg`; boot CM7 and confirm `libEGL` loads `pica`.
10. Only then start the app compatibility grind.

If steps 2–4 fail, the rest of the plan is not worth starting; keep the software renderer and
revisit only if a Linux PICA driver appears elsewhere.

---

## Appendix A — register/IRQ cheat sheet

```
0x10140140  CFG11_GPUPROT           write 0
0x10141200  PDN_GPU_CNT             CLK_EN bit16, NORST_ALL 0x7F
0x10400004  GX_GPU_CLK              fastboot uses 0x100
0x10400030  PSC_VRAM                bits 8-11 bank disable
0x10400034  PSC_STAT                bit31 P3D busy (fastboot polls)
0x10400010  PSC_FILL0 start/end/val/cnt
0x10400020  PSC_FILL1 start/end/val/cnt
0x10400C00  PPF in/out addr, dims, cfg, cnt, len, texture-copy dims
0x10401000  P3D_UNK                 write 0 before a list
0x10401040  IRQ_REQ                 FINALIZE writes 0x12345678
0x10401080  IRQ_CMP                 0x12345678
0x104010C0  IRQ_MASK_LOW/HIGH
0x104010D0  IRQ_AUTOSTOP            bit0 = stop on FINALIZE
0x104018E0  CMDBUF_SIZE0/1          size >> 3
0x104018E8  CMDBUF_ADDR0/1          phys >> 3
0x104018F0  CMDBUF_JUMP0/1          write 1 to kick
0x10400400  PDC0 (top)
0x10400500  PDC1 (bottom)           +0x68/0x6C fb A, +0x70 format, +0x74 ctrl,
                                    +0x78 select, +0x90 stride
```

Command header: `(incremental << 31) | (mask << 16) | reg`, followed by parameters. Every
command is a multiple of 8 bytes; a command list must end with a FINALIZE write to register
`0x0010` (value `0x12345678`), or the GPU hangs.

## Appendix B — why not a Mesa/DRM/KMS driver?

* There is no PICA200 gallium driver in Mesa. Writing one is a multi-year project.
* Android 2.3 needs GLES1.1, which is fixed-function and exactly what the PICA200 does natively.
  Mesa would add GLES2/3 semantics the hardware cannot express.
* DRM/KMS would replace the working fbdev/`ctr_lcd_fb` path and force a rework of
  SurfaceFlinger/gralloc. The char driver is the narrowest seam that fits the actual consumer.
* If a DRM driver is ever wanted (e.g. for a Linux desktop), the same `pica_core` (power, memory,
  command submission, IRQ) can be wrapped by a DRM driver later. Keep that separation in the
  driver design.

## Appendix C — references worth reading in full

* `SOURCE_3DS_PORT_PLAN.md` §3.3 (PICA limits), §4 (prior art), §6 (renderer design) — the
  hardware analysis is excellent; the renderer is Source-specific.
* NovaGL `README.md`, `src/texture.c`, `src/framebuffer.c`, `src/NovaGL.c` — the GLES1.1 front end
  and the app-surface/tilt model.
* citro3d `source/renderqueue.c`, `source/framebuffer.c`, `source/texture.c`, `source/base.c` —
  the PICA state machine and the exact platform calls to replace.
* libctru `libctru/include/3ds/gpu/gx.h`, `gpu.h` — command headers, display transfer flags,
  FINALIZE.
* 3dbrew: GPU/External Registers, GPU/Internal Registers, ARM11 Interrupts.
* GBATEK: 3DS GPU Internal Registers — Command Lists, Finalize Interrupt registers.
* `cyano3ds/docs/DISPLAY.md` — why the panel is portrait, PDC registers, the existing CPU
  transpose.
* `cyano3ds/port/kernel/drivers/platform/nintendo3ds/ctr_lcd_fb.c` — the fb ABI and flip path to
  preserve.
* `linux-3ds/linux/arch/arm/mach-ctr/pm.c` — the GPU power/reset sequence already preserved for
  suspend.
