# Recovered kernel + bring-up half of the PICA200 GPU work

The PICA driver and its device-tree glue were never committed to the cyano3ds
repo (`git grep pica` is empty on every branch). They lived only in a scratch
linux-3ds checkout whose working tree has since been wiped. This directory is
the recovery, taken **verbatim from that checkout's git objects**, which
survived (`.git` intact, `git status` shows 29115 deletions, no commits lost).

```
kernel/
  ctr_pica.c              1093 lines  /dev/pica bring-up driver   (GPL-2.0)
  ctr_pica.h                91 lines  uapi ioctl/struct header    (GPL-2.0 WITH Linux-syscall-note)
  nintendo3ds.dtsi              the tree's full dtsi: pica_arena + gpu@10400000
  nintendo3ds_ktr.dts            (context only — no pica changes)
  nintendo3ds_ctr.dts            (context only — no pica changes)
  Kconfig-CTR_PICA.txt      the CONFIG_CTR_PICA entry to re-add
  Makefile-CTR_PICA.txt     the Makefile line + defconfig line to re-add
  pica-irq-ack.patch        historical: the *first* ack attempt (superseded, see below)
  extra/                    6 driver files that exist in that tree but not in the repo
pica-bringup/               the standalone "GPU stuff before Android" FIRM sources
```

## Provenance

Tree: `$CYANO3DS_ROOT/linux-3ds/linux` (the `linux/pica/` bring-up tree; the
session note that describes it stayed in the internal `work/` notes and is not
shipped).

| file | source | md5 |
| --- | --- | --- |
| `ctr_pica.c` | `git show a0e4f28f6:drivers/platform/nintendo3ds/ctr_pica.c` | `3fb8fb81331cdcfcba5ec8127cb427b2` |
| `ctr_pica.h` | same commit | `0ea548aae7cda527291e752ffa9744ed` |
| `nintendo3ds.dtsi` | same commit | `4da77207d09d4e3e0c5c2547414a1ab6` |

Driver history in that tree:

```
57b96c4c4  2026-11-12 18:15  aaa                                          (whole port imported; driver added here)
70d82fcfe  2026-11-15 01:25  pica: ack and complete p3d IRQ unconditionally in pica_irq
a0e4f28f6  2026-11-15 12:58  pica: enlarge command bounce buffer to 512 KiB  <- HEAD
```

Validation — three independent agreements:

1. `ctr_pica.h` at HEAD is **byte-identical** to `../shim/ctr_pica.h`, the copy
   the Android GLES library was compiled against, so HEAD is the revision the
   shim and the last card image actually used.
2. `../tmp/ctr_pica.c.before-ack` + `pica-irq-ack.patch` (attempt 1) + commit
   `70d82fcfe` (26 lines, the unconditional ack) + commit `a0e4f28f6` (4 lines)
   reproduces the recovered file exactly.
3. The 512 KiB hunk is character-identical to the session edit logged at
   `2026-11-15T04:57:32Z`.

Restore the whole ported tree from the same git if it is ever needed:

```bash
cd "$CYANO3DS_ROOT/linux-3ds/linux"
git checkout -- drivers/platform/nintendo3ds    # 28 files, incl. ctr_pxi/gpio/i2c/spi/tsc + mcu/
```

## The arena: 16 MiB in git, 32 MiB on the cards (lost edit, documented)

The recovered dtsi says 16 MiB:

```
pica_arena: pica-arena@25000000 { reg = <0x25000000 0x01000000>; no-map; };
```

`AGENTS.md` remembers the "16 MiB vs 32 MiB PICA arena" that caused white
textures in Angry Birds. The driver's own probe line in the card logs pins it
down — both values were run, and the switch happened on 2026-11-15:

```
tmp/g22-ab-cardlogs/kmsg.log (Nov 15 00:52)  arena 0x25000000+0x1000000   <- 16 MiB
tmp/g30-cardlogs/kmsg.log    (Nov 15 13:53)  arena 0x25000000+0x2000000   <- 32 MiB
tmp/g31-cardlogs/kmsg.log    (Nov 15 17:12)  arena 0x25000000+0x2000000
tmp/card-g32/kmsg.log        (Nov 15 22:23)  arena 0x25000000+0x2000000
```

So the later dtsi had `reg = <0x25000000 0x02000000>;` (32 MiB, still below the
PICA's `0x28000000` FCRAM limit and below the initrd at `0x27800000`). That edit
is in **no** surviving tree or artifact I could find — nothing on disk, nothing
in git, and the tracked `emu-test2/sd.img` in the gpu-overnight repo is the
Nov 12 copy (`nintendo3ds_ktr.dtb`, 9722 bytes, 16 MiB). Re-apply it by hand if
you want the configuration the working games ran with.

## extra/ — driver files that are missing from the cyano3ds repo

Recovered from the same tree HEAD; the repo's `port/kernel/drivers/platform/
nintendo3ds/` has only 10 of the 25 files:

| file | in repo? | note |
| --- | --- | --- |
| `ctr_gpio.c` (225 l), `ctr_i2c.c` (266 l), `ctr_spi.c` (288 l), `ctr_tsc.c` (222 l) | no | also present in the Nov 25 `home.tar` backup, so not at risk |
| `ctr_pxi.c` (755 l) + `ctr_pxi.h` (136 l) | no | ARM9 SD/PXI host, `pica/` bring-up depends on it |
| `mcu/{accel,charger,intc,led,regulator,rtc}.c` | no | same, also in the backup |
| `ctr_lcd_fb.c`, `ctr_snd.c` | **yes, keep the repo versions** | the tree's copies are *older*: no `ctr_debug` gating on the boot testcard / android-log ring, and a boot test tone the repo has since removed |

Repo copies of those two are newer (repo commits through 2026-11-23 added the
sensors HAL and the gyro offset work). Do not let this recovery overwrite them.

## pica-bringup/ — the standalone FIRM sources

Copied from `linux-3ds/pica/` (still on disk, so this is a convenience copy, not
a recovery): `pica-smoke.c` (572 lines, the staged hardware self-test and the
tool the shim was developed against), `init` (153 l: boots to a shell, runs one
stage, logs to the SD card), `build.sh` (183 l), `emuctl.py` (200 l),
`README.md` (168 l — the "why the paranoia" doc), plus `defconfig.pica`,
`devnodes.list`, `stage.txt`. The 30 MB of built binaries in `dist/` (zImage,
dtbs, initramfs, pica-smoke, firm) are left where they are.

## Still missing (not recoverable from here)

* `emu-test2/sd.img` — the "live GPU card" per `AGENTS.md`, deleted from
  gpu-overnight's worktree; git only has the Nov 12 snapshot.
* `~/p3ds/src/linux-3ds` — gone; but everything it held came from the repo or
  from the tree recovered above.
* The 32 MiB arena dtsi edit (see above).
* The CM7 side of the GPU work (egl.cfg staging, `debug.sf.hw=0`) lives in the
  CM7 source image / `cyano3ds/port/`, not here.

## Licensing

`ctr_pica.c` is `SPDX-License-Identifier: GPL-2.0` (kernel code, per
`cyano3ds/NOTICE`); `ctr_pica.h` is `GPL-2.0 WITH Linux-syscall-note`, which is
what lets the userspace shim keep including it. `pica-smoke` in-tree userspace
is part of the same GPL-2.0 bring-up tooling.
