# Porting Source to the New 3DS — engineering plan

Target: **New 3DS / New 2DS XL only** (ARM11 MPCore quad @ 804 MHz, 256 MB FCRAM, PICA200, 10 MB VRAM).
Base code: **Source SDK 2013 (singleplayer)** for the ship-able engine, with the ARM/GL work in
`nillerusr/source-engine` used as a *reference* only (it descends from a leak and cannot be shipped).

---

## 0. Verdict up front

- A faithful **Half-Life 2** port is not realistic. HL2's Steam minimums are *1.7 GHz CPU, 512 MB RAM,
  DX8.1-class GPU* and the engine assumes a DX9-era programmable pipeline. The 3DS has 178 MB of app RAM at
  best, a fixed-function+Tev "GPU" with a 96-constant uniform file, no MRT, no occlusion queries, and
  a 268–804 MHz ARM11 with no NEON and no SIMD.
- A **Source-format engine that runs small/medium maps at 30 fps, 400×240, reduced materials** on a
  New 3DS is realistic, and the work is roughly the same shape as the already-proven
  **Xash3DS** project (GoldSrc on 3DS via a GL1→PICA shim) plus a much harder renderer and a physics layer.
- Therefore the plan is staged: **asset pipeline → BSP world renderer → models → game/server subset →
  audio/UI/packaging**, with hard go/no-go gates, and a fallback of "Source-format engine tuned for
  custom maps" if the world renderer can't hit frame budget.

---

## 1. Hardware envelope vs. what Source wants

| | Old 3DS | **New 3DS** (target) | HL2 minimum |
|---|---|---|---|
| CPU | 2× ARM11 @ 268 MHz, VFPv2, no NEON | 4× ARM11 @ **804 MHz**, 2 MB L2, VFPv2, still **no NEON/SIMD** | 1.7 GHz x86, **SSE required** |
| RAM | 128 MB FCRAM | **256 MB** FCRAM | 512 MB |
| App RAM modes | APPMEMTYPE 0/2/3/4/5 → 32–96 MB | type 6 = **124 MB** default, type 7 = **178 MB** (extended-memory titles) | — |
| GPU | PICA200 @ 268 MHz, 6 MB VRAM | PICA200, **10 MB VRAM** | DX8.1/DX9, 128 MB VRAM |
| Shading | vertex shaders (`v0..v15` in, ~96 float constants), **Tev combiners** (6 stages, no free-form pixel ISA), hardware fragment-lighting unit | same | full DX9 ps_2_0 |
| Render targets | 1 color + depth, **no MRT**, no hw occlusion query | same | MRT, queries, depth textures |
| Textures | power-of-two, **ETC1/ETC1A4**, RGB565/4444/8888/LA8 etc. **no DXT** | same | DXT1/3/5, 2048²+ |
| Audio | CEVA TeakLite DSP, 24 channels, 32.8 kHz | same | 44.1 kHz, many voices |
| Storage | SD (real-world 3–10 MB/s) | SD | HDD |

Sources: 3dbrew *Hardware*, *Memory layout* (APPMEMTYPE table), *GPU*, *GPU/Shader Instruction Set*;
Steam store page for HL2 system requirements.

Consequences that drive the whole design:

1. **No GLSL / no arbitrary pixel shaders.** All pixel work is Tev combiner setup
   (sources: texture0-3, previous, primary/secondary color, constant; 6 stages). Per-pixel dynamic
   lighting has to go through the PICA *fragment lighting* unit or be replaced with baked lightmaps +
   additive passes.
2. **96 float uniform constants ≈ 24 bone matrices.** Source models have up to 128 bones → skeletal
   draws must be bucketed into ~20-bone chunks (or bone-merge per draw call).
3. **No DXT.** Every VTF must be transcoded to ETC1/ETC1A4/RGB565 off-device.
4. **178 MB app RAM** means the texture set and BSP must be *streamed and scaled*, not resident.
5. **No NEON, no SSE.** Source's `mathlib`, `tier1`, `vstdlib` SIMD paths (`xmmintrin.h`,
   `SSE` vector ops, CRC, memcpy fast paths) must go scalar/VFP.

## 2. Prior art — what already exists, and what it proves

Checked via GitHub API/repos (search results were the useful part):

| Project | What it is | What it proves for us |
|---|---|---|
| **masterfeizz/Xash3DS** | GoldSrc (Half-Life) on 3DS; links `-lpicaGL -lmainui -lctru`, ships a `.cia` with `ProductCode CTR-P-HLIFE1` | Full engine + game DLL subset on 3DS is doable; asset streaming from SD of *original game files* is the accepted distribution model; map-to-map load time is the known pain point (open issues) |
| **masterfeizz/picaGL** | OpenGL 1.x implemented on PICA200: immediate mode, matrix stacks, texenv, blend/depth/stencil, texture conversion (`texture_conv.inc`), one `.pica` vertex shader | The "GL shim" tier is proven; but it is GL**1** fixed-function and uses the old `GX` API, not citro3d |
| **sm64-port/sm64_3ds** | SM64 PC port with `src/pc/gfx/gfx_citro3d.c` | The *right* modern pattern: a hand-written citro3d backend that maps N64 **RDP combiner modes → Tev stages**, one precompiled `.pica` vertex shader, `C3D_Tex` pool, texture-scale tables. Directly analogous to "Source material → Tev program" |
| **masterfeizz/ctrQuake, Quake2CTR, ioQuake3DS, DaedalusX64-3DS, EDuke3D** | Quake1/2/3, N64 emulator, Duke3D | CPU-bound geometry/engine code at 60/30 fps is achievable on N3DS at low res; Daedalus shows the ARM11 budget for a full recompiler |
| **devkitPro/citro3d**, **picasso** | De-facto GPU "driver" (command-buffer wrapper, no GL) and the PICA shader assembler | This is our renderer substrate: `C3D_*` + `.pica`/`.shbin` |
| **Drake-Rochelle/Portal-2-For-3DS** | A *demake*, not an engine port | Not a precedent — don't cite it as one |

Important: there is **no GPU driver** in the Linux/Android sense on 3DS. Homebrew gets GSP command
buffers through libctru; `citro3d` is the de-facto driver, `picasso` the shader assembler, and
`tex3ds` the ETC1 texture packer. `picaGL`/`sm64_3ds` both bypass OpenGL entirely — expect to do the same.

## 3. Gap analysis (ordered by risk, not by work)

1. **Pixel pipeline.** Source's `shaderapidx9` + `materialsystem` compile `.vmt` shaders into DX9
   shader combos. On 3DS every combo becomes `{Tev program, vertex shader DVLB, render state}`.
   Bump mapping, Phong, specular masks, `$phongexponenttexture` have no direct Tev equivalent
   (6 stages max) — need a *material capability table*: which Source shader family is supported
   faithfully, approximated, or dropped to a flat/unlit variant.
2. **Memory.** Source allocates freely (`MemAlloc_*`, `CUtlMemory`, datacache streaming). 178 MB with
   no swap means a real budget and a hard streaming layer, plus texture residency control.
3. **Physics.** `vphysics` (Havok) ships as **binary only** in SDK 2013 — unreachable for ARM and
   not redistributable. You must implement: BSP brush traces (the engine's `CModel`/`IEngineTrace`
   path), OBB static props, and either a minimal rigid-body solver or prebaked/disabled prop physics.
   This is the single biggest "unknown unknown" for a *playable* HL2-like experience, and the reason
   to start with maps that don't need much physics.
4. **Renderer features missing in hardware:** MRT (HDR, some water/refract passes), depth-texture
   reads for soft particles, hardware occlusion queries (Source uses them for occluders; do a
   conservative software occluder raster at 64×48 instead), instancing (bake into vertex streams).
5. **Textures.** DXT→ETC1 transcode, normal maps need XY-only ETC1 + Z reconstruct in the shader,
   mip generation on the host, and a residency budget (~60–90 MB).
6. **Audio.** 44.1 kHz Vorbis/MP3 → 32 kHz PCM16 or DSP ADPCM, 24 hardware channels, software
   mixing for >24 concurrent sounds.
7. **Filesystem/IO.** VPK + BSP `pak` lump (LZMA) + SD at 3–10 MB/s. Load time is the #1 user-visible
   complaint on Xash3DS; design a *converted asset cache* on SD (raw ETC1, LZ4 instead of LZMA) and
   an async loader thread on another core.
8. **Build/packaging.** Static linking only; source is ~2.5 M LOC of C++ with x86 assumptions
   (unaligned loads, `#pragma pack`, `sizeof(void*)` assumptions in BSP/MDL structs are fine at 32-bit,
   but VFP faults on unaligned `float` — compile with `-mno-unaligned-access`, audit `memcpy`-style casts).
9. **UI.** VGUI2 is heavy; replace with an immediate-mode UI (as `mainui_3ds` does) and keep VGUI only
   for dev/debug on PC.

## 4. Renderer design (the core of the port)

### 4.1 Two tiers

**Tier A — native citro3d renderer (recommended).**
`shaderapictr` implements `IVideoDriver`/`IShaderAPI` directly on citro3d:
- Bucketed draw submission: state sort → texture sort → `C3D_DrawElements`.
- Persistent vertex/index buffers for BSP static geometry (uploaded per map, in linear heap).
- Dynamic buffers for models/particles, grown once and reused (no per-frame alloc).
- One generic vertex program family + per-material `Tev` program, compiled **offline** as `.shbin`.

**Tier B — GL1 shim (fallback / fast path to first pixels).**
Fork `picaGL` onto citro3d (it still uses `GX`) and target a *reduced* `shaderapigl`-style path:
fixed-function lighting, no bump maps, no per-pixel specular. Good for bootstrapping and for
"r_simple" mode; never a shipping renderer for Source material fidelity.

### 4.2 Shader/material combiner

`CMaterialCombiner` maps `(IMaterialVar flags, shader name)` → `CMaterialProgram`:

```
struct CMaterialProgram {
  u16 tevProgram;        // 6 Tev stages, static
  u16 vshader;           // DVLB index
  u8  texUnits[4];       // which sampler maps to tex0..3
  u32 stateMask;         // blend, alpha test, cull, zwrite, fog
  u8  passCount;         // extra additive passes (flashlight, muzzle)
};
```

Supported families and their mapping:

| Source shader | Tev plan | Notes |
|---|---|---|
| `UnlitGeneric` | TEX0 × const, alpha test | UI, sprites |
| `LightmappedGeneric` | TEX0 × TEX1(lightmap, overbright ×2/×4) | the workhorse; 2 stages |
| `LightmappedGeneric` + bumpmap | TEX0(N) × TEX1(LM) with fragment-lighting unit, tangent frame from vshader | Phong-ish via PICA fragment lighting; falls back to flat if over budget |
| `WorldVertexTransition` (blend 2) | TEX0,TEX2 blended by vertex alpha/TEX1.a | 4 stages |
| `VertexLitGeneric` (models) | TEX0 × vertex color + additive specular pass | Skinned vshader with bone chunking |
| `Water`/`Refract` | single 240×400 RT, screen-space UV distortion | 1 extra pass, budgeted |
| `Sky` | 6-face cubemap or 2D skybox with `$nofog` | cheap |
| `DecalModulate`, `Modulate`, `Sprite`, `Shadow` | 1–2 stages | |
| `EyeRefract`, `VolumeClouds`, `Multiblend` | unsupported → fallback material | must be explicit in the converter |

Vertex shader families (assembled once, offline):
`vs_world` (pos, uv0, uvLM, normal), `vs_world_bumped` (adds tangent + fragment-light quaternion),
`vs_skinned` (2 weights, 20-bone chunks), `vs_skinned_bumped`, `vs_sprite`, `vs_screenspace`.

Uniform budget check: proj (4) + model (4) + 20 bones (80) + light params ≈ 92/96 vec4s — this is why
bone chunking at 20 is the number, not 24.

### 4.3 Visibility and passes

- BSP PVS + areaportal flood (Source semantics, keep them — they are cheap and correct