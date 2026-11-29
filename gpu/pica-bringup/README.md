# `pica/` — standalone linux-3ds PICA200 bring-up FIRM

This is the "GPU stuff, but not in Android yet" step of
`work/2026-11-11-cyano3ds-pica-gpu-plan.md`.  Instead of dropping a GPU driver
into Cyano3DS and hoping, this builds a **plain linux-3ds FIRM** with:

* `CONFIG_CTR_PICA` — the new `/dev/pica` bring-up driver
  (`linux/drivers/platform/nintendo3ds/ctr_pica.c`), built in;
* a 16 MiB reserved GPU arena at `0x25000000` (below the PICA's
  `0x28000000` FCRAM limit, below the loader's initrd at `0x27800000`);
* `pica-smoke`, a staged self test that is also the bring-up tool;
* an initramfs that boots to a shell, runs the requested stage **once**, keeps
  a log on the SD card, and then gets out of the way.

Nothing here talks to Android, SurfaceFlinger, EGL or gralloc.  Phase 0 is
about proving the hardware path; only when that is boring should the same
driver move to the Cyano3DS tree.

## Why the paranoia

A wrong PICA access does not return `-EIO`: the ARM11 stalls on the AXI
transaction and the whole console locks, with no panic, no watchdog and no way
back except holding POWER.  Everything below follows from that:

* the driver's probe **never touches the GX register block**.  It only reads
  `PDN_GPU_CNT`/`CFG11_GPUPROT`, turns the clock on and releases resets
  (additive only — it never asserts a reset, which would also blank the PDC
  displays).
* every GPU operation happens from an ioctl, after userspace has printed,
  flushed and `fsync`ed the step it is about to run.
* the log goes to `PICA/last.log` on the SD card **when the card is writable**,
  and to `/dev/console` (top screen) always.  After a hang, the last line on
  the screen is the answer.
* every wait has a timeout; a timeout marks the device wedged and further
  operations fail instead of spinning.

## Build

```sh
bash linux-3ds/pica/build.sh          # STAGE=8 to put stage 8 in the image
```

Outputs to `pica/dist/`:

| file | purpose |
|---|---|
| `zImage`, `nintendo3ds_ctr.dtb`, `nintendo3ds_ktr.dtb` | kernel + DTBs |
| `initramfs.cpio.gz` | busybox + `pica-smoke` + `dbgcon` + `osk` |
| `arm9linuxfw.bin`, `firm_linux_loader.firm` | reused from `linux-3ds/out` |
| `sd.img` | 160 MiB FAT32 image with `linux/` and `PICA/stage` |
| `pica-smoke`, `config.pica`, `defconfig.pica` | copies for inspection |

`--no-kernel` reuses the current `zImage`.

Requirements: `arm-linux-gnueabi-gcc`, `mtools` (`mkfs.vfat`, `mcopy`), and an
already built `linux-3ds/out/{arm9linuxfw.bin,firm_linux_loader.firm}` plus
`linux-3ds/out/initramfs/bin/busybox` and `linux-3ds/{dbgcon,osk}` binaries.

## Run in the emulator (3Beans)

```sh
python3 linux-3ds/pica/emuctl.py start          # boots dist/ headless
python3 linux-3ds/pica/emuctl.py shell 'pica-smoke --max 8'
python3 linux-3ds/pica/emuctl.py shot /tmp/top.png top
python3 linux-3ds/pica/emuctl.py stop
```

`B3_EMU=.../3beans-headless-log B3_LOG=4` gives the emulator's own GPU log
(`Jumping to GPU command list ...`).  `emuctl.py gpu` greps it.

The emulator runs the stage file from the image, so `STAGE=8 ./build.sh`
exercises exactly the path the hardware will take.

### Emulator quirks that are *not* hardware facts

| quirk | consequence |
|---|---|
| `GPU_CMD_SIZE0` writes clear bit 0 (`mask &= 0x1FFFFE`) | a list must be a multiple of 16 bytes; `pica-smoke` submits two FINALIZEs |
| `GPU_CLK` (0x10400004) and `STAR_DRAW_FUNC0` (0x10401914) are not modelled | they read back 0; only hardware can prove them |
| `PSC_IRQ_STAT` (0x10400034) is not modelled | completion is detected through the PSC/PPF status bits; hardware has both |
| the SD image is opened read-only | the log falls back to `/tmp`; hardware logs to the card |
| boot-time `PDN_GPU_CNT` is 0 | the driver enables the clock and releases resets (this is the code path hardware will *not* need) |

## Stages

`pica-smoke --max N` runs 0..N in order, `--stage N` runs only N (stage 0 always
runs first because it carries the arena geometry).

| stage | what it proves |
|---|---|
| 0 | `/dev/pica` exists, ABI matches, arena/VRAM/IRQ layout |
| 1 | first GX block read (`GPU_CLK`, `PSC_IRQ_STAT`, P3D regs) |
| 2 | GX init: `GPU_CLK`, IRQ compare/mask/autostop, config mode |
| 3 | the arena mmap works (CPU pattern over write-combined memory) |
| 4 | PSC0 16-bit memory fill, verified from the CPU |
| 5 | PSC1 32-bit memory fill, verified from the CPU |
| 6 | PPF linear → linear RGB565 display transfer |
| 7 | PPF linear → 8×8-tiled RGBA8 in VRAM → linear again (roundtrip) |
| 8 | P3D command list ending in FINALIZE, waits for the P3D IRQ |

Stage 8 needs the `FINALIZE` command format: PICA lists are
`[param0][header][param1]...` — the first parameter comes *before* the header.
The kernel accepts any list that walks cleanly and appends FINALIZE if the
caller did not.

## First hardware run

1. Copy `dist/linux/`, `dist/PICA/` to the SD card root (or write `sd.img`).
2. `echo 0 > PICA/stage` on the card first, boot `firm_linux_loader.firm` from
   fastboot3DS.  Stage 0 does no GX access, so it only proves the boot path.
3. Read the top screen / `PICA/last.log`.  Advance one stage per boot:

   ```sh
   echo 1 > /mnt/sd/PICA/stage; sync; reboot     # from the guest shell
   ```

4. If a stage hangs, that stage's announcement is the last line.  Reboot; the
   previous log is kept as `PICA/prev.log`.

Before any GPU access `init` writes and syncs `PICA/boot.txt`, `dmesg.txt` and
`ctr_pica.txt`, so a silent hang still leaves proof that Linux, the SD mount
and the driver probe all worked.  `touch PICA/notest` skips the test entirely
and drops straight to the shell.

### The boot panic that is *not* the GPU (2026-11-11c)

The first hardware boot died in
`Kernel panic - not syncing: No working init found.  Try passing init= option`.
Cause: `firm_linux_loader` copies `linux/initramfs.cpio.gz` to `0x27800000` and
the DTS hardcodes the window as `0x27800000`-`0x28000000` (8 MiB), but the
archive is ~1.9 MiB.  The loader never patches the DT, so the kernel also
decompresses the ~6 MiB of boot11/FCRAM garbage behind the file.  Under 3Beans
that RAM is zero and gets skipped; on a console it reads as
`junk at the end of compressed archive`, and `/init` -- the *last* cpio entry --
is what fails to land.

`build.sh` now embeds the archive in the zImage (`CONFIG_INITRAMFS_SOURCE`) and
strips `linux,initrd-start/end` from its copies of the dtbs (the kernel-tree
dts files are shared with the Android port, which still needs them).  The
initramfs is therefore part of `zImage`: changing `init` or `pica-smoke` means
rebuilding the kernel, not just re-copying the archive.

### The second silent boot: ttynull (2026-11-11d)

Next symptom: the screen stopped at `Run /init as init process` and still
nothing on the card.  `/init` was running -- into the void.  `console_on_rootfs()`
runs before devtmpfs is mounted, found no `/dev/console` node in the archive,
registered **ttynull** and never set fds 0/1/2, so every write to `/dev/console`
(5,1) was discarded.

`build.sh` now appends `/dev/{console,null,tty,tty0}` to the archive with the
kernel's `usr/gen_init_cpio` (cpio(1) cannot make device nodes without root),
and both `init` and `pica-smoke` prefer `/dev/tty0` for on-screen output.  A
healthy boot shows `printk: console [tty0] enabled` and `/proc/consoles`
listing only tty0; if you see `Fallback to ttynull`, output is being thrown
away.

Advance only after the previous stage prints OK.  Stages 0–3 are safe;
4–5 exercise the DMA engines; 6–7 the display transfer; 8 the command list and
interrupt.  If 8 hangs but 7 passed, the next thing to check is the interrupt
configuration in the DT (`IRQ_TYPE_LEVEL_HIGH` vs edge) and the
`STAR_DRAW_FUNC0` write.

## After the ladder passes

Then, still in this firm, add the Phase 1 present path (PPF-tile the fb,
rotated 3D blit into the panel scanout, PDC flip) behind a flag, and measure it
against `ctr_blit_rot()`.  Cyano3DS only sees this driver once that works.
