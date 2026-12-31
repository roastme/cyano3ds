# Building Cyano3DS

Cyano3DS is assembled from four pieces: the Linux kernel, the ARM9/ARM11
firmware, the CyanogenMod 7.2 userspace and the initramfs/boot stage. The
scripts live in `port/scripts/` (the patch-helper index is
[`port/scripts/PATCHES.md`](../port/scripts/PATCHES.md); the CM6/CM7/CM9
rootless build drivers share their common proot/fetch helpers from
`port/scripts/lib/rootless-common.sh`).

**Build order** (the steps below are numbered in this order):

1. **Step 0–1** — set up the host and fetch the sources.
2. **Step 2** — kernel → `out/zImage`, `out/nintendo3ds_ktr.dtb`.
3. **Step 3** — FIRM payload + ARM9 firmware → `out/Cyano3DS.firm`,
   `out/arm9linuxfw.bin`.
4. **Step 4** — dump the Wi-Fi firmware blobs from your console. Do this
   before step 6: the initramfs stage refuses to build without them.
5. **Step 5** — CM7.2 userspace (hours on the first run, resumable) →
   `out/android/{system,data}.img`.
6. **Step 6** — initramfs/boot stage → `out/initramfs.cpio.gz`.
7. **Step 7** — assemble the SD card staging tree under `out/sd/`, and
   build the ext4 installer (required since 0.3.0).

The build runs on Linux (Ubuntu). **Both checkouts — this repo and the
kernel tree — must live on a Linux filesystem**, not on NTFS — a checkout on
`/mnt/c` fails because the kernel contains files whose names (for example
`aux.c`) are reserved on Windows. Keep everything under `~/...`.

## 0. Layout and prerequisites

Pick these directories and use them for every step below. The build scripts
default to writing `<repo>/out`, which is where the CM7 packaging and
`mksd.sh` read; override that with `$OUT` or an explicit output argument.
The kernel scripts still need the kernel tree path (`$KDIR` / first argument),
so pass it explicitly as the commands below do.

```bash
REPO=$PWD                     # this checkout
KDIR=~/linux-5.11.22          # vanilla Linux 5.11.22 + the 3DS port (see step 1)
SRCDIR=~/linux-3ds            # small linux-3ds repos live here (see step 3)
OUT=$REPO/out                 # every build artifact lands here
CM7_DIR=~/cm7                 # CM7.2 source tree (step 5); about 90 GB with out/
LOCAL=~/.cache/cm7-rootless   # Ubuntu 12.04 chroot + tools (step 5); about 4 GB
```

**Nothing in the build needs root.** The only root step is installing the host
packages below with `apt`. The CM7 chroot runs under `proot` (fake root) and
its first debootstrap stage under `fakeroot`, so `out/` and the source tree
stay owned by your user. `port/scripts/cm7-rootless.sh` does the whole CM7
flow, including `run 'cmd'` for a command in the chroot; `setup-chroot.sh` is
a thin wrapper around it. Nothing needs re-mounting after a reboot: the bind
mounts are made per command.

Run `bash port/scripts/check-deps.sh <stage>` before a stage to see every
missing tool with its apt package name. The stage names are `kernel`,
`loader`, `initramfs`, `sd` and `cm7`.

Rough build times: kernel minutes (longer with a cold ccache), FIRM and
initramfs a few minutes each, CM7.2 packaging a few minutes. A full CM7.2
*compile* from a fresh sync takes hours (`make droidcore -j2`) — the flow
scripts are idempotent, so re-runs after a pull only rebuild what changed.

Host packages (Ubuntu):

```bash
sudo apt-get install -y --no-install-recommends \
    build-essential bc bison flex libssl-dev libncurses-dev libelf-dev \
    device-tree-compiler u-boot-tools \
    gcc-arm-linux-gnueabi binutils-arm-linux-gnueabi libgcc-13-dev-armel-cross \
    gcc-arm-none-eabi binutils-arm-none-eabi libnewlib-arm-none-eabi \
    qemu-user-static \
    pkg-config unzip zip wget curl cpio rsync kmod zstd lz4 \
    python3 python3-venv dosfstools mtools parted \
    ccache git file xxd e2fsprogs fakeroot proot fuse2fs \
    default-jre-headless
```

- The kernel uses `arm-linux-gnueabi` (armel), matching linux-3ds' own CI.
  On Ubuntu 24.04 the compiler is `gcc-13-arm-linux-gnueabi`, and its builtin
  headers come from `libgcc-13-dev-armel-cross`. Without those headers the
  kernel fails with `<linux/types.h>` errors. `check-deps.sh kernel` reports
  this.
- The bare-metal ARM9/ARM11 firmware uses `arm-none-eabi`.
- `firmtool` produces the `.firm` payload. `build-loader.sh` builds it from
  its git repo (the upstream loader's Dockerfile does the same) at the commit
  pinned in `port/pins.sh`, into a private venv under
  `$SRCDIR/.venv-firmtool`. The package is not on PyPI under that name, so
  there is nothing to install by hand. Override the source with
  `FIRMTOOL_REPO=`.
- `python3-venv` is required for that venv.
- A JDK is not needed to pack the initramfs; it is only needed to rebuild
  the Android system image from source.

Three things are set up once in the checkout (none of them is in git):

```bash
cd "$REPO"
mkdir -p src tools firmware/ath6k/AR6002/nwm

# a. The port's Android staging files live in port/android-staging, but
#    apply-kernel-port.sh and mkinitramfs.sh look for them under src/.
#    Link them into place:
ln -sfn ../port/android-staging src/android-staging

# c. Static armel busybox sources — mkinitramfs.sh builds a static busybox
#    from this tarball automatically on its first run (SHA-256 verified
#    against port/pins.sh):
wget -P src https://busybox.net/downloads/busybox-1.36.1.tar.bz2
```

(`src/`, `busybox-*.tar.bz2` and `firmware/` are all
build-local; none of them is committed.)

## 1. Sources

| Piece | Where |
| --- | --- |
| Linux kernel base | <https://cdn.kernel.org/pub/linux/kernel/v5.x/linux-5.11.22.tar.xz> — vanilla **5.11.22**, tag `v5.11.22` (= `b12253cf37981fd8e9c5bbd787683debc5070d4d`) |
| 3DS platform port | `port/kernel/patches/linux-3ds-port-5.11-rc2.delta.patch` — from <https://github.com/linux-3ds/linux> master `7071ec29f` |
| `linux-3ds/firm_linux_loader` | <https://github.com/linux-3ds/firm_linux_loader> (pinned commit in `port/pins.sh`) |
| `linux-3ds/arm9linuxfw` | <https://github.com/linux-3ds/arm9linuxfw> (pinned commit in `port/pins.sh`) |
| CyanogenMod 7.2 | `repo init -u https://github.com/CyanogenMod/android.git -b gb-release-7.2` |

All fetched build inputs (the precise `.deb` tools, repo launcher and `repo`
tool revision, linux-3ds loader repos, firmtool, Maven jars, BusyBox and
kernel tarballs) are pinned by URL/commit and SHA-256 in `port/pins.sh`. The
scripts verify each download and refuse a mismatch; update the pin there if
you deliberately bump an upstream input.

### Kernel base and the linux-3ds delta

The kernel is **vanilla Linux 5.11.22** with two patch layers on top:

1. the **linux-3ds platform port** — `arch/arm/mach-ctr/`, the drivers in
   `drivers/platform/nintendo3ds/`, the three `nintendo3ds*` DTS files,
   `nintendo3ds_defconfig`, and hooks in `arch/arm/Kconfig`,
   `arch/arm/Makefile`, `arch/arm/boot/dts/Makefile`,
   `arch/arm/kernel/smp.c` (`smp_cross_call` for the ARM11 IPIs),
   `drivers/mfd/simple-mfd-i2c.c`, `drivers/platform/{Kconfig,Makefile}` and
   `MAINTAINERS`. It is tracked in this repo as
   `port/kernel/patches/linux-3ds-port-5.11-rc2.delta.patch`
   (43 files, +5703/−1, 157 943 B, md5 `207d6cd4c23e916c45355a33ba68f5bb`,
   sha256 `0fdf436673e22566c2441307225a0fb77ea077e675b82a1995d4d3ac73fe827f`;
   `apply-linux3ds-delta.sh` verifies the SHA-256 against `port/pins.sh`
   before applying)
   and installed by `port/scripts/apply-linux3ds-delta.sh`;
2. the **Cyano3DS overlay** (ashmem, binder, `/dev/log`, the LCD/backlight
   drivers, Wi-Fi, the DTS changes, …) — installed by
   `port/scripts/apply-kernel-port.sh`.

`linux-3ds/linux` is a single squashed 5.11 snapshot, not a history: its
`Makefile` says 5.11.0-rc1, but the tree is actually `v5.11-rc2` plus the
delta, extracted with

```bash
git diff --no-renames v5.11-rc2 7071ec29f -- . \
	':(exclude)Makefile' ':(exclude).github' ':(exclude).gitignore'
```

On pristine 5.11.22 the patch applies with `patch -p1` and one offset
(MAINTAINERS, −8 lines); no hunks are rejected.

Clone/download the vanilla tree once (the loader script clones its own two
small repos itself in step 3):

```bash
mkdir -p "$(dirname "$KDIR")"
[ -d "$KDIR" ] || {
	curl -L -o "$(dirname "$KDIR")/linux-5.11.22.tar.xz" \
		https://cdn.kernel.org/pub/linux/kernel/v5.x/linux-5.11.22.tar.xz
	tar xJf "$(dirname "$KDIR")/linux-5.11.22.tar.xz" -C "$(dirname "$KDIR")"
	mv "$(dirname "$KDIR")/linux-5.11.22" "$KDIR"
	rm "$(dirname "$KDIR")/linux-5.11.22.tar.xz"
}
```

(`git clone --depth=1 -b v5.11.22 https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git "$KDIR"`
also works and gives a tree you can `git diff` against.)

A pre-existing linux-3ds checkout (the old `linux-3ds` base tree) is *not*
what you want here: it already contains the platform port, but only on top
of 5.11.0-rc1. Use a vanilla 5.11.22 tree in `$KDIR` and apply the tracked
platform-port delta to it.

## 2. Kernel

```bash
bash port/scripts/apply-linux3ds-delta.sh "$KDIR" # 3DS platform port (tracked patch)
bash port/scripts/apply-kernel-port.sh "$KDIR"    # Cyano3DS overlay
bash port/scripts/build-kernel.sh "$KDIR" "$OUT"  # -> out/zImage, out/nintendo3ds_ktr.dtb
```

The three scripts must run in that order.
`apply-linux3ds-delta.sh` installs the linux-3ds platform port into the
vanilla 5.11.22 tree (see "Kernel base and the linux-3ds delta" above);
`apply-kernel-port.sh` then installs the port's drivers and patches (ashmem,
binder, `/dev/log`, the LCD and backlight drivers, the touchscreen driver, the
Wi-Fi driver, the DTS changes, …). `build-kernel.sh` does not copy sources
into the tree itself. All three are safe to re-run — `apply-linux3ds-delta.sh`
detects the port and does nothing; `apply-kernel-port.sh` converges (its
second run removes one blank line the first insert leaves in
`nintendo3ds.dtsi`; the compiled DT does not change).

The committed defconfig is `port/kernel/configs/nintendo3ds_android_defconfig`
(the source of truth; `build-kernel.sh` copies it into the tree and never
copies a generated `.config` back). On 5.11.22 it resolves with no dropped
symbols: the only two entries that do not survive `olddefconfig` are
`CONFIG_PREEMPT_VOLUNTARY=y` (mutually exclusive with the `CONFIG_PREEMPT=y`
the build forces) and `CONFIG_CUSE=y` (needs `CONFIG_FUSE_FS`, off since
linux-3ds) — both behave the same on the old base.

`build-kernel.sh` builds both device trees: `nintendo3ds_ktr.dtb` (New 3DS /
New 3DS XL / New 2DS XL) and `nintendo3ds_ctr.dtb` (Old 3DS / Old 3DS XL /
2DS, used by the CM6 card).

### Timekeeping (jiffies by design)

**In short:** no HRES-valid clocksource is registered on this port;
timekeeping is **jiffies** at `CONFIG_HZ=1000`, and timers that want
sub-tick sleeps (`ctr_snd.c`'s 1 ms MIC FIFO drain, `ctr_cam.c`'s frame
poll) expire on the 1 ms tick.  That is deliberate, not an oversight:

- The TWD at `0x17E00600` is the clockevent, and 5.11 has no TWD
  clocksource (upstream dropped it because one down-counter cannot be
  both clockevent and clocksource).
- The ARM9 timers at `0x10003000` are ARM9-only IO; an ARM11 read of
  them does not return data.
- A driver based on the MPCore watchdog timer (`ctr_time.c`,
  `ctr-mpcore-wdt` clocksource) was measured to saturate the single ARM11
  core with precise 1 ms hrtimers under Android and has been removed;
  `apply-kernel-port.sh` §11 removes any leftovers from older applies.
- At HZ=1000 a tick-mode hrtimer still expires every 1 ms, inside the
  MIC FIFO's ~3.9 ms window; that is what makes tick expiry usable.

Re-enabling a real clocksource needs a global counter readable
identically on every core (the per-CPU watchdog counter is not one on
SMP), a rate notifier for SoC clock switches, and a load test showing
the core copes with 1 ms hrtimers under Android.  Until then:

```bash
cat /sys/devices/system/clocksource/clocksource0/current_clocksource
# jiffies
```

`port/userland/tests/selftest.sh` checks for exactly that (PASS/FAIL in
`CYANO3DS/selftest.txt`); `ctr-mpcore-wdt` also passes so cards running
an older kernel are not failed for it.

## 3. ARM9 firmware and FIRM payload

```bash
bash port/scripts/build-loader.sh "$SRCDIR" "$OUT"
# -> out/Cyano3DS.firm, out/arm9linuxfw.bin
```

This clones `firm_linux_loader` and `arm9linuxfw` into `$SRCDIR` if they are
not there yet, checks them out at the commits pinned in `port/pins.sh`,
patches them (writable SD for Linux, the 804 MHz clock), and builds the FIRM
payload. `Cyano3DS.firm` loads
`linux/{zImage,nintendo3ds_ktr.dtb,initramfs.cpio.gz,arm9linuxfw.bin}` from
the SD card.

## 4. Firmware blobs for Wi-Fi (required by step 6)

Cyano3DS ships no Nintendo firmware. A Wi-Fi-capable build needs four blobs
from the console's own **NWM** system module. This step comes early because
the initramfs stage (step 6) refuses to build without them; only an
`ALLOW_NO_WIFI_FW=1` bring-up build omits Wi-Fi.

1. Dump the NWM title with GodMode9 using
   `port/gm9/DumpNWMWifi.lua` (it writes the decrypted `.code` to
   `0:/gm9/out/wifi/`). See [port/gm9/README.md](../port/gm9/README.md).
2. Carve the blocks on the PC (this writes `stub_data.bin`, `stub_code.bin`,
   `database.bin`, `main_type1/4/5.bin` plus `blocks.json` into a
   `<name>.code.blocks/` directory next to the input):

   ```bash
   python3 port/scripts/nwm-extract.py nwm_*.code
   ```

3. Install the four files `mkinitramfs.sh` looks for — either into the
   checkout default or anywhere pointed at by `NWM_DIR`:

   ```bash
   mkdir -p firmware/ath6k/AR6002/nwm
   cp <name>.code.blocks/{stub_data.bin,stub_code.bin,main_type4.bin,database.bin} \
      firmware/ath6k/AR6002/nwm/
   # optional: also copy main_type1.bin alongside for A/B runs
   ```

   They are installed at `/lib/firmware/ath6k/AR6002/nwm/` in the initramfs.

Why Type4 (not Type1), why the generic AR6002 firmware will not work, and
how the chip boots from these blobs are explained in [WIFI.md](WIFI.md).

## 5. CyanogenMod 7.2 userspace

> **CyanogenMod 9.1 (Android 4.0.4)** is the current porting target (merged
> into this tree): same host toolchain (the 12.04 chroot), a separate cache
> (`~/.cache/cm9-rootless`) and a source tree inside an ext4 image. Use
> `port/scripts/cm9-rootless.sh` with the same stage names, and see
> [docs/CM9.md](CM9.md) for the device tree, packaging and the 4.0-specific
> differences. The CM7 recipe below still applies to the shipping CM7 image.

CM7.2 does not build on a modern host (make 4.x, Python 3 and JDK 17 all break
it). The working setup is a **Ubuntu 12.04 chroot** with the `repo` tool,
OpenJDK 6, GNU make 3.81, Python 2.7 and gcc 4.6, plus the CM7.2 tree synced
from `gb-release-7.2`. See [docs/CM7.md](CM7.md) for the full recipe and the
build bugs that had to be fixed.

`cm7-rootless.sh` runs every CM7 step without root. Each stage is re-runnable,
and its output goes to `<repo>/out/cm7-logs/<stage>.log`:

```bash
bash port/scripts/cm7-rootless.sh                  # tools, bootstrap, chroot, sync (once; resumes)
bash port/scripts/cm7-rootless.sh port             # device tree, svox staging (re-run after a port update)
bash port/scripts/cm7-rootless.sh build            # lunch + make droidcore -j2 (hours)
bash port/scripts/cm7-rootless.sh package          # out/android/{system,data}.img, out/cm7-init/
bash port/scripts/cm7-rootless.sh run 'cmd'        # any command inside the 12.04 chroot
```

- `port` and `build` are idempotent: re-run `port` after pulling any port
  update, or the build may pick up a stale device tree. `port` runs
  `apply-cm7-device.sh` (device/product trees plus every source fix, with
  `[3ds]` marker assertions) *before* `make` — all Android fixes are source
  patches or tracked device files now, never post-build image edits.
- `package` is verify-only: `build-cm7-source.sh` re-scans the source
  markers (`scan-cm-source.py`), packs the built tree unchanged, stages the
  built `init`/`init.rc`/`default.prop` as-is, and runs the read-only
  `verify-system-img.py` on the packed image. `mksd.sh` verifies again
  before staging and refuses old/unmarked images with a
  rebuild-from-source message.
- Run `build` in the foreground of a long-running shell. On some systems a
  background build is killed when its terminal closes.
- The target is `droidcore` with `lunch cyanogen_nintendo3ds-userdebug`
  (see [CM7.md](CM7.md)). Without the `lunch` the build produces the generic
  product and `package` cannot find `out/target/product/nintendo3ds/`.
- **Disk.** The chroot and tools need about 4 GB on local disk (debootstrap
  refuses a FUSE target). The source tree plus `out/` need about 90 GB, put in
  `CM7_DIR`. If that drive cannot hold a tree (FUSE mounts and NTFS have no
  exec bits), set `CM7_IMAGE=/path/cm7.img` and `CM7_MNT=/path/mnt`: the script
  creates a sparse ext4 image and mounts it with `fuse2fs -o fakeroot`.
- `JOBS` (repo sync parallelism, default 3) and `BUILD_J` (make, default 2)
  are the knobs. GitHub rate-limits high `JOBS` values.
- The repo sync runs on the host with the current `repo` launcher (Python 3).
  The gb-release-7.2 manifest is a plain manifest and does not need the
  Python 2 `repo` v2.7, and the chroot has no `repo` tool.

`build-cm7-source.sh` always writes into `<repo>/out` (that is also where
`mkinitramfs.sh` looks for `cm7-init/` in the next step, so no path argument
is needed here). Extra card APKs are no longer baked into `/system` by
default: set `APPS_DIR=/path/to/apks` explicitly and the packager overlays
those APKs/libs into the tree being packed (refusing to overwrite a file
the build produced); unset (the default, and what CI uses) it overlays
nothing. Nothing in the build/package path requires a local staging
directory, a prebuilt image, or a local smali jar.

## CI builds (GitHub Actions)

GitHub Actions is the standard, frequent build path for the Android side —
a full CM6/CM7 compile takes ~45–50 minutes there, so builds run regularly
instead of as rare one-off local events:

- **Host checks** (`.github/workflows/ci.yml`) run on every push and pull
  request: shell/python/YAML syntax plus `port/tests/run-tests.sh`
  (patch registry, source-patcher idempotence/refusal, no-binary-mutation
  and workflow-structure checks), and a stub-initramfs job.
- **CM7.2** (`.github/workflows/cm7.yml`), **CM6**
  (`.github/workflows/cm6.yml`) and **Kernel+loader**
  (`.github/workflows/kernel.yml`) are reusable workflows
  (`workflow_call`) with manual dispatch only
  (`gh workflow run cm7.yml --ref main`, or Actions → *Run workflow*);
  they have no `push` or `schedule` triggers, so a push never starts
  duplicate standalone builds. **Canary zips** (`canary.yml`) owns the
  push/nightly triggers and calls all three.
- Each is split into a **`build`** job (fresh `repo sync` → `port` →
  fail-fast `scan-cm-source.py` marker check → `make`) and a **`package`**
  job (`needs: build`, fresh runner: downloads the product tree,
  reconstructs `out/target/product/<device>/{system,root}`, runs the
  verify-only `build-cm{6,7}-source.sh` and the read-only
  `verify-system-img.py`). Only the 12.04 chroot is cached (keyed on the
  `cm{6,7}-rootless.sh` driver); the source tree and `out/` are never
  cached, so every run is a clean full build from a fresh checkout.
- Artifacts are named `cm6-build-<github.sha>-<run_number>` /
  `cm7-build-<github.sha>-<run_number>` (build job, 7 days: raw AOSP product
  images, `product-trees.tar` with `system/` + `root/`,
  `source-markers.tar` from the scan, stage logs) and
  `cm6-package-<github.sha>-<run_number>` /
  `cm7-package-<github.sha>-<run_number>` (package job, 14 days: the
  ready-to-consume Android side — `android/{system.img,data.img}`,
  `cm{6,7}-init/{init,init.rc,default.prop}`, `verification.log` and
  `SHA256SUMS`).

CI therefore supplies the packaged Android images and boot stage that
`mkinitramfs.sh` and `mksd.sh` consume, but **not** a complete card tree on
their own: the kernel, DTB, ARM9 firmware, FIRM payload and initramfs are
built by `kernel.yml` and assembled by `canary.yml`. No CM9 workflow exists —
CM9 remains parked and is only kept compiling at the host-test level.

### Canary zips (full pipeline)

**Canary zips** (`.github/workflows/canary.yml`) is the sole push/nightly entry
point and the full pipeline: it calls `kernel.yml`, `cm7.yml` and `cm6.yml` as
reusable workflows in parallel, then a `release` job downloads their artifacts
and runs `port/scripts/build-release-zips.sh` to build both initramfs images,
both installers, stage both card trees, stamp the READMEs, run all checks,
create the zips and write `SHA256SUMS`. It runs on path-filtered pushes to
`main`/`patch`, nightly at 04:00 UTC, and manual dispatch
(`gh workflow run canary.yml --ref main`).

- **Wi-Fi firmware:** `firmware/ath6k/AR6002/nwm` is ignored/untracked, so a
  hosted runner has no Nintendo NWM blobs by default. To get a Wi-Fi-capable
  canary, store a gzip-compressed tar of the four carved blobs as base64 in
  `NWM_FW_B64` (and, when it exceeds GitHub's 48 KB secret limit, split the
  base64 text across `NWM_FW_B64_1` … `NWM_FW_B64_8`). The release job decodes
  them via `port/scripts/decode-nwm-secrets.sh` and stamps the zips `-wifi`.
  With no secrets set it builds with `ALLOW_NO_WIFI_FW=1`, stamps the zips
  `-nowifi`, and states in both card READMEs and `RELEASE-INFO.txt` that Wi-Fi
  will not work.
- **Publishing:** Actions artifacts only (14-day retention). No tag, rolling
  pre-release or dated release is created without explicit authorization.
- **Local use:** after downloading CI artifacts, run
  `bash port/scripts/build-release-zips.sh --version VER --artifacts DIR --src <src-dir>`
  (see `--help` for `--kernel-dir`/`--cm7-dir`/`--cm6-dir`, `--note-file`,
  `--out` and `--force`). It stages into `<repo>/out` and verifies package
  checksums, `verify-system-img.py`, FIRM/initramfs equality, installer
  `SHA256SUMS`, initramfs flavor markers, `unzip -tq` and the final
  `SHA256SUMS` before writing the two zips.

## 6. Initramfs

```bash
bash port/scripts/mkinitramfs.sh "$OUT"   # -> out/initramfs.cpio.gz
```

This builds the boot stage: it compiles the static busybox (step 0), starts
Android's `init` as a child (not PID 1), mounts `/system` from the image,
seeds `/data`, installs APKs dropped in `CYANO3DS/` on the card, installs the
generic `/bin/presuspend` and `/bin/pre-shutdown` helpers, and keeps a log on
the SD card. Android owns the screen timeout and the lock screen; there is no
keep-awake helper or Java build step. The build asserts the 8 MiB initramfs
size limit that `firm_linux_loader` enforces.

The `/init` script and the other files packed into the initramfs are tracked
templates under `port/initramfs/` (`init.sh.in`, `bin/`, `etc/`, `init.rc/`);
`mkinitramfs.sh` only fills placeholders, patches init.rc and packs them.
Edit those files directly instead of looking for embedded heredocs in the
script.

Wi-Fi firmware is required: without the four NWM blobs from step 4,
`mkinitramfs.sh` stops with an error instead of packing a card that cannot
bring up Wi-Fi. For an initramfs-only bring-up build set
`ALLOW_NO_WIFI_FW=1`.

## 7. Assemble the SD card

```bash
bash port/scripts/mksd.sh --with-android     # -> out/sd/
```

`mksd.sh` reads the artifacts from `<repo>/out` by default; the build scripts
default there too, so pass `"$OUT"` / `--dist=` only when using another
directory. It is verify-only: it runs the read-only `verify-system-img.py`
before staging and fails closed (`mksd.sh: refusing to stage an unverified
system image` — rebuild from source after `apply-cm*-device.sh`) on any
image without the source-build stamp/markers; it never modifies an image.
`ALLOW_EMPTY_ANDROID=1` writes an intentionally empty placeholder image —
test-only, for checking the card layout, never for a real card.
`out/sd/` is a directory tree; copy its contents to the root of the
SD card. See [docs/INSTALL.md](INSTALL.md).

### One-shot ext4 installer (required for 0.3.0)

```bash
bash port/scripts/build-installer.sh "$SRCDIR" "$OUT"
# -> out/installer/, out/Cyano3DS-Install.firm
```

This builds a separate FIRM payload plus a small initramfs that partitions the
card on the 3DS itself: FAT32 stays first, an ext4 partition is appended and
sized by the user from the console (192, 256, 320, 384, 512, 768 or 1024 MiB;
512 default on CM7, 384 on CM6, `EXT4_MIB` sets the default and `EXT4_SIZES`
the offered list), `android/system.img` is copied into its `/system`, and
`/data` becomes persistent.  The directory ships one `ext4-<size>.img.gz` per
offered size and a `SHA256SUMS` the installer asks to check before it writes
anything (A checks, B skips, no key checks).  Nothing is written before an
explicit A on the `Install Android on this card?` question; B or a timeout
cancels with the card unchanged (`CYANO3DS/install-yes` skips it for
automation).  A CM7 to CM6 downgrade asks a separate
`WARNING: Android downgrade` question before erasing the incompatible
`/data`; it defaults to cancel (`CYANO3DS/install-yes` also accepts that wipe).  The normal `Cyano3DS.firm` and
`linux/initramfs.cpio.gz` are not
needed to boot the installer; it loads `installer/initramfs.cpio.gz`.  See
[INSTALL.md](INSTALL.md#required-the-ext4-partition).

For the Old 3DS CM6 build use `ANDROID_FLAVOR=cm6`; it reads
`out/cm6/android/system.img` and `out/cm6-dist/initramfs.cpio.gz`, builds the
old-3DS loader copy (always `nintendo3ds_ctr.dtb`), and writes
`out/cm6-installer/` + `out/Cyano3DS-Install-CM6.firm`:

```bash
ANDROID_FLAVOR=cm6 bash port/scripts/build-installer.sh "$SRCDIR" "$OUT"
```

## Troubleshooting

| Symptom | Cause / fix |
| --- | --- |
| `apply-kernel-port.sh` fails on `cd .../src` or misses `ashmem-*.c` | Step 0 symlink missing — create `src/android-staging` pointing at `port/android-staging`. |
| `mkinitramfs.sh` cannot find `busybox-1.36.1.tar.bz2` | Step 0 download missing — fetch it into `src/`. |
| `CYANO3DS/screen-timeout` override not applied | On a fresh `/data` it is written after `bootCompleted`; check `CYANO3DS/firstboot-settings.log`. An invalid value is rejected in `CYANO3DS/init.log` (want `-1` or `1`..`2147483647`). With no card flag the CM7/CM6 default/user value is intentionally left alone. |
| `mkinitramfs.sh` stops: no NWM Wi-Fi blobs | Step 4 not done. Dump and carve the blobs, then put `stub_data.bin`, `stub_code.bin`, `main_type4.bin` and `database.bin` in `firmware/ath6k/AR6002/nwm/` (or set `NWM_DIR`). `ALLOW_NO_WIFI_FW=1` builds an initramfs without Wi-Fi, for bring-up only. |
| `mksd.sh: missing ... (run the build scripts first)` | The artifacts are not in the directory `mksd.sh` reads. The build scripts default to `<repo>/out`; check that steps 2, 3 and 6 wrote there (`"$OUT"` in the commands above), or pass the same directory with `--dist=`. |
| `mksd.sh: refusing to stage an unverified system image` | The `system.img` lacks the source-build stamp/markers (a prebuilt or pre-source-patch image). Image patching no longer exists: re-run `apply-cm{6,7}-device.sh` on a freshly synced tree, rebuild with `make`, and repackage (`cm{6,7}-rootless.sh package`) — or take the packaged images from the CI workflows above. |
| Kernel checkout on `/mnt/c` fails with odd filename errors | NTFS limitation — move the checkout and `$KDIR` onto a Linux filesystem (step 0). |
| `debootstrap`: `Release signed by unknown key (key id 40976EAF437D05B5)` | The host's `ubuntu-archive-keyring` no longer trusts the 2012-era precise signing key. Re-add the old key to `/usr/share/keyrings/ubuntu-archive-keyring.gpg` (or use `debootstrap --no-check-gpg`). |
| `repo: error: Python 2 is no longer supported` | The sync must run on the host with Python 3 (`cm7-rootless.sh sync`). Do not run `repo` inside the Python 2 chroot. |
| `No rule to make target external/svox/…` | The CM svox fork is not on GitHub any more. Run `port/scripts/stage-svox.sh` after the sync (and after `cleanup-cm7-tree.sh`). |
| `ld: cannot find -lstdc++` / `-lz` (32-bit host tools) | precise has no 32-bit libstdc++/zlib dev packages. The `chroot` stage of `cm7-rootless.sh` creates the `.so` symlinks; re-run it. |
| `PermissionError: …/out/.../build.prop` | The tree's `out/` was created by a root build. `sudo chown -R $USER $CM7_DIR/out` once; the `proot -0` build keeps it owned by your user from then on. |
| `Don't have a product spec for: 'cyanogen_nintendo3ds'` / builds `generic` | No `lunch` was run. Use `lunch cyanogen_nintendo3ds-userdebug` before `make droidcore`. |
