# `gpu/` — PICA200 OpenGL ES 1.1 stack for Cyano3DS

> **Experimental, unmaintained, never merged.**
> This directory lives only on the `gpu` branch. `main` does not build it, does
> not patch it in, and does not depend on it — the port still runs Android on
> the software renderer (`libagl`). Everything here is published for the
> record, because the work was done and the notes are worth more than the
> binaries. Expect to debug it yourself, and expect the numbers below to be
> stale relative to `main`.

Cyano3DS boots CyanogenMod 7.2 on a 2011 handheld that has a PICA200 GPU and
no relationship to anything Android's GLES stack expects. This branch is the
attempt to actually use that GPU from `libEGL`/`libGLESv1`:

```
   Android app (GLES 1.1)
        |  libEGL / libGLESv1_CM  ->  egl.cfg selects "pica"
   gpu/android/egl_pica.c            EGL + the vendor-library entry point
   gpu/shim/                         libctru/citro3d-on-/dev/pica shim,
        |                            GLES1.1 surface, PVRTC decoder
   gpu/vendor/nova-src               NovaGL: GLES1.1 -> citro3d translator
   gpu/vendor/citro3d, gpu/include/  citro3d + libctru headers
        |
   /dev/pica  (misc device, mmap arena, submit/wait ioctls)
   gpu/kernel/ctr_pica.c             Linux driver, GPL-2.0
        |
   PICA200
```

## Tree

| path | what | license |
| --- | --- | --- |
| `kernel/` | `ctr_pica.c` (1093 lines) + uapi header, the `pica_arena`/`gpu@10400000` dtsi, Kconfig/Makefile snippets, the driver files from the same tree that the repo
  never had (ctr_gpio/i2c/pxi/spi/tsc + mcu/), `pica-irq-ack.patch` (superseded history) | GPL-2.0 (uapi: GPL-2.0 WITH Linux-syscall-note) |
| `shim/` | the `/dev/pica` libctru shim: `gpu.c`, `shim.c`, `shaderProgram.c`, `shbin.c`, `nova_stubs.c`, `pvrtc.c` | Apache-2.0 (project) |
| `android/` | `egl_pica.c` (libEGL vendor library), `android_compat.c` (bionic gaps), `build.sh`, `testapp/` (the GLTest APK) | Apache-2.0 (project) |
| `vendor/nova-src`, `vendor/nova-include` | NovaGL, GLES1.1 -> citro3d | MIT, see `vendor/nova-src/LICENSE` |
| `vendor/citro3d` | citro3d | zlib, see `vendor/citro3d/LICENSE` |
| `include/` | libctru public headers | zlib, see `include/LICENSE` |
| `test/` | `tri.c`, `gltest.c` (the 12-cell card), `gtex.c`, `gand.c`, `etctest.c`, pica shader blobs | Apache-2.0 (project) |
| `tools/pvrtc-verify/` | host harness that proved the PVRTC decoder and the ETC1 retile | MIT (Imagination), see its `LICENSE` |
| `pica-bringup/` | the "GPU before Android" standalone linux-3ds FIRM: `pica-smoke.c`, initramfs `init`, `build.sh`, `emuctl.py` | Apache-2.0 (project) |
| `docs/` | the GPU acceleration plan, the Source-engine port plan, the SD-card `PICA-GLES` README | Apache-2.0 (project) |
| `Makefile` | host-side (ARM guest) build of citro3d + shim + the `test/` programs into `out/` | Apache-2.0 (project) |

The two commits under this directory on the branch are the wiring, unchanged
from the work: `CONFIG_CTR_PICA=y` in `port/kernel/configs/nintendo3ds_android_defconfig`
plus `--enable CTR_PICA` in `build-kernel.sh`, and the `mknod /dev/pica` (0666)
in `mkinitramfs.sh`.

## Last known state (2026-11-15, card image "g32")

Worked:

* **Angry Birds on real hardware, GPU-accelerated**: menu -> episode select ->
  two golden-egg levels played -> back to menu, 6 minutes continuous, no ANR,
  no OOM, clean `kmsg` (no wedge, no timeout). 3.5-9.6 fps in gameplay.
* **Texture-arena OOM fixed** by giving NovaGL a real `nova_mem_tick()`
  (`vendor/nova-src/mem_tick.c`, new file) so the LRU eviction/spill passes in
  `texture.c` actually run: before it, 66 of 490 uploads failed OOM on the
  32 MiB arena.
* **PVRTC4/2 decoding** (`shim/pvrtc.c`, a C port of Imagination's
  `PVRTDecompress`): validated byte-exact against the reference decoder over a
  corpus of real assets; Angry Birds' skies/grounds are PVRTC4, so without it
  every texture upload failed.
* **ETC1/ETC1A4 retile** into PICA's 8x8 tiling.
* In 3Beans: the full 12-cell `test/gltest.c` card renders and is
  pixel-verified, and the emulator is where the eviction path was exercised.

Known broken / open:

* **Arena size mismatch.** The committed dtsi in `kernel/` reserves 16 MiB; the
  last card ran 32 MiB (`reg = <0x25000000 0x02000000>`, visible in that boot's
  `kmsg`). The 32 MiB edit existed only on a card and is lost — see
  `kernel/README.md`. If you build this as-is you get 16 MiB and the
  white-texture corruption that came with it.
* **No hardware compositing.** SurfaceFlinger deliberately stays on `libagl`:
  `egl_pica` reports zero configs to `surfaceflinger`/`system_server`/`zygote`
  so libEGL never binary-searches an uninitialised implementation (that used
  to `EGL_BAD_CONFIG` and kill SurfaceFlinger). Apps get the PICA; the system
  UI does not.
* **Performance** is CPU-bound well before the GPU is the limit; the 3.5-9.6 fps
  above is the last measurement.
* **LRU eviction was never exercised on hardware** (the arena never crossed the
  4 MiB low-water mark in the last session) — only in 3Beans.
* `test/gltest.c`'s readback cell is a known FAIL on both hardware and
  emulator; missing-in-NovaGL paths (lines/points, mip levels > 0,
  `glBlitFramebuffer` rects, texgen) are listed in NovaGL's own README.
* Quadrant and Gallery report `GL_INVALID_ENUM` on texture creation; those apps
  use GLES paths this stack never finished.

## Wiring it up (if you want to try)

Nothing below is automated on this branch; the pieces were driven by hand and
by the internal scripts.

1. Copy `kernel/ctr_pica.c` and `kernel/ctr_pica.h` into
   `$CYANO3DS_ROOT/linux-3ds/drivers/platform/nintendo3ds/`, add the
   `CONFIG_CTR_PICA` stanza from `kernel/Kconfig-CTR_PICA.txt` to that
   directory's `Kconfig` and the `obj-$(CONFIG_CTR_PICA) += ctr_pica.o` line to
   its `Makefile`.
2. Take the `pica_arena` node and `gpu@10400000` from
   `kernel/nintendo3ds.dtsi`. Use **32 MiB** (`0x25000000`, length
   `0x02000000`) unless you know why you want 16.
3. `bash port/scripts/apply-kernel-port.sh` then `build-kernel.sh` — the
   `--enable CTR_PICA` line is already in the branch's `build-kernel.sh`.
4. Userspace: `make -C gpu` builds `out/{tri,gltest,gtex,gand,etctest}`, and
   `gpu/android/build.sh` builds `out/libGLES_pica.so`. The latter links against
   bionic stubs from a Cyano3DS `system.img` via `ANDLIBS=` (default
   `/tmp/andlibs`).
5. On the card: put `libGLES_pica.so` in `/system/lib/egl/` and an `egl.cfg`
   that lists it (`android/build.sh` does not do this), and keep the
   `/dev/pica` `mknod` from `mkinitramfs.sh` (already in this branch).

## Licensing

Per-file, exactly like the rest of the repository (see the top-level `NOTICE`
and the per-directory `LICENSE` files here):

* Kernel driver, dtsi, Kconfig/Makefile snippets: **GPL-2.0** (the uapi header
  is GPL-2.0 WITH Linux-syscall-note). This is Linux kernel code and keeps its
  license; it is aggregated with, not relicensed into, the Apache-2.0 project.
* `shim/`, `android/`, `test/`, `pica-bringup/`, `docs/`, `Makefile`:
  **Apache-2.0**, the project's own license.
* NovaGL (`vendor/nova-src`, `vendor/nova-include`): **MIT**, declared in
  upstream's README (`github.com/efimandreev0/NovaGL`). Upstream ships no
  LICENSE file, so the MIT text plus attribution is reproduced in
  `vendor/nova-src/LICENSE`. The Cyano3DS changes to it (`NovaGL.c`,
  `framebuffer.c`, `texture.c`, `utils.c`, `NovaGL.h`, and the new
  `mem_tick.c`) are under the same terms.
* citro3d (`vendor/citro3d`): **zlib**, `Copyright (C) 2014-2018 fincs`
  (`tex3ds.c`/`tex3ds.h` are `Copyright (c) 2017 Michael Theall (mtheall)`).
* libctru headers (`include/`): **zlib**, as stated in libctru's README.
* `tools/pvrtc-verify/` and `shim/pvrtc.c`: **MIT**,
  `Copyright (c) Imagination Technologies Limited`, with the PVRTC patent
  caveat spelled out in `tools/pvrtc-verify/LICENSE`.

## Deliberately not in this branch

The work also produced a lot of data that is not source and is not published:
the three `sd.img` FAT dumps (943 MB each) and everything inside them — a
commercial Angry Birds APK, the guest `/data` snapshot, camera and microphone
captures, shell scratch — plus per-instance emulator logs, build artefacts
(`libGLES_pica.so`, `zImage`, `initramfs.cpio.gz`, `*.dtb`, screenshots), and
the internal session notes under `../work/` (the repo's `.gitignore` says those
never go public). `docs/` here holds only the three documents whose content is
not a session log.

Some documents still reference those internal notes by filename, and
`android/testapp/tools/gltest_run.py` needs a `push.py` helper that only
existed in the scratch tree; both are left as-is rather than rewritten, since
nothing here is maintained.
