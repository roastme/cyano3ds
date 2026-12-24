# CyanogenMod 7.2 on the Nintendo 3DS

Cyano3DS runs **CyanogenMod 7.2** (Android 2.3.7, `PLATFORM_VERSION=2.3.7`,
API level 10) compiled from source for a real `device/nintendo/nintendo3ds`
tree. It boots on real hardware to **ADWLauncher** with SystemUI, Settings and
the stock CM apps.

This document is the technical record of the CM7 port. For the display and
Wi-Fi bring-up, see [DISPLAY.md](DISPLAY.md) and [WIFI.md](WIFI.md); for the
hard limits, [SCOPE.md](SCOPE.md).

**How to read it:** *Building*, *Build pitfalls* and each subsystem's first
paragraph are the short version. The long register-level detail — the SMP
analysis, the sensor axis derivation and calibration, and the camera
`media_profiles.xml` history — is reference material; skip it on a first
read and come back when something breaks.

**Status in one line:** boots to ADWLauncher + SystemUI with touch, buttons,
audio, battery, lid sleep (emulator-verified), Wi-Fi (association + DHCP;
long-term stability unverified) and cameras. The microphone is unreliable
and only one CPU core is brought up. Details: *Status* at the end.

## What CM7.2 needs from the platform

CM7 is API 10, 32-bit binder protocol 7, and uses the old `/dev/log` logging
ABI. It still ships the generic renderer path — `libGLES_android` plus the
generic `gralloc.default` — so it needs nothing from the kernel that the base
port does not already provide:

- `/dev/ashmem` and `/dev/binder` (32-bit protocol),
- a double-buffered RGB565 framebuffer that can be flipped,
- evdev input,
- the old `/dev/log` driver (optional but used).

Because of that, **the kernel and FIRM are shared** with the rest of the port;
the CM7 work is almost entirely userspace.

## Device tree and product

- `device/nintendo/nintendo3ds/` (installed by
  `port/scripts/apply-cm7-device.sh`).
- Product: `cyanogen_nintendo3ds`, inheriting `device_nintendo3ds.mk` and
  `vendor/cyanogen/products/common_full.mk` (ADWLauncher, CMParts, DSPManager,
  FileManager, …), and deliberately **not** `gsm.mk` (the 3DS has no modem).
- CPU variant: `armv6-vfp` / `armeabi-v6l`, matching msm7k-class devices such
  as Samsung *cooper*.
- Graphics: no `egl.cfg`, so `libEGL` uses the default `"android"` tag, i.e.
  `libGLES_android.so`.

## Building

CM7.2 will not build on a modern host — make 4.x, Python 3 and JDK 17 all
break it. The working recipe is an **Ubuntu 12.04 chroot** with OpenJDK 6, GNU
make 3.81, Python 2.7 and gcc 4.6:

The chroot and the CM7.2 tree are one-time, cached state. `cm7-rootless.sh`
creates them once and resumes them. It needs no root: the chroot runs under
`proot`, and debootstrap's first stage runs under `fakeroot`. The stages are
`tools`, `bootstrap`, `chroot`, `sync`, `port`, `build` and `package`, and
`run 'cmd'` runs a command inside the chroot. See [BUILD.md](BUILD.md) step 5.

```bash
bash port/scripts/cm7-rootless.sh                 # tools, bootstrap, chroot, sync
bash port/scripts/cm7-rootless.sh port            # device tree + source fixes (apply-cm7-device.sh), svox staging
bash port/scripts/cm7-rootless.sh build           # lunch + make droidcore -j2 (inside the chroot)
bash port/scripts/cm7-rootless.sh package         # out/android/*.img, out/cm7-init/
bash port/scripts/mkinitramfs.sh
bash port/scripts/mksd.sh --with-android
```

The `port` stage is where every fix lands, *before* `make`:
`apply-cm7-device.sh` installs the device/product trees (build.prop and
default.prop additions, `qwerty.kl`, the source-build stamp, the in-tree
camera/lights/sensors HALs) and applies the source patches (`fix-su-sdk.py`,
`fix-cm7-ime.py`, the init `/dev`-mount and `init.rc` patches, installd,
ThrottleService, theme gid, Wi-Fi, ARMv6K SMP), asserting the `[3ds]`
markers. CI then re-checks them with `scan-cm-source.py`, which fails fast
before the compile. Packaging (`build-cm7-source.sh`) only scans, packs the
built tree unchanged, stages the built `init`/`init.rc`/`default.prop` and
runs the read-only `verify-system-img.py`; `mksd.sh` verifies again before
staging and refuses any image without the source-build stamp/markers with a
rebuild-from-source message. There is no post-build image patching any
more — a prebuilt image from before this change must be rebuilt from
source, and the GitHub Actions workflows (nightly/push/manual, split
build/package jobs) are the standard way to produce one; see
[BUILD.md](BUILD.md#ci-builds-github-actions).

The CM fork of `external/svox` was removed from GitHub, so the manifest drops
that project and the AOSP `android-2.3.7_r1` source is staged in its place.
(`cm7-rootless.sh sync` installs `port/cm7-local-manifests/remove-broken.xml`,
which also drops `android_hardware_ti_wpan` — it has no `gb-release-7.2`
branch — and `stage-svox.sh` does the AOSP svox staging.)

The sync runs on the host with the current `repo` launcher (Python 3). The
gb-release-7.2 manifest is a plain manifest, so the Python 2 `repo` v2.7 is not
needed. The chroot is Python 2.7 and only builds.

**Use `make droidcore`, not `brunch nintendo3ds`.**  `brunch` / `make bacon`
are guarded by `ifneq ($(TARGET_NO_KERNEL),true)` in `build/core/Makefile`,
and the 3DS `BoardConfig.mk` sets `TARGET_NO_KERNEL := true` (the kernel is
the linux-3ds zImage, not an Android boot.img).  `droidcore` builds
systemimage + ramdisk + userdata without the OTA packaging that a no-kernel
device cannot use.  Run the build in the foreground of a long-running shell;
on some systems a background build is killed when its terminal closes.

See [BUILD.md](BUILD.md) for the host setup.

## Build pitfalls

Each of these makes a CM7 build look successful while producing nothing
bootable:

1. **`set -u` breaks CM7's `build/envsetup.sh`.** It reads `LUNCH_MENU_CHOICES`
   before it is set. Do not run the build under `set -u`.
2. **`device/<vendor>/<device>/` is mandatory.** `build/core/config.mk`
   resolves `TARGET_DEVICE` with the glob
   `device/*/$(TARGET_DEVICE)/BoardConfig.mk`, so a flat `device/nintendo3ds/`
   is invisible.
3. **`AndroidBoard.mk` must not re-include the device's `Android.mk`s.**
   `build/core/main.mk` already walks the tree; including them again defines
   every module twice.
4. **No `copybit`/`fbtest` HAL.** The 3DS composites in software with the
   generic gralloc, so the device tree builds no `copybit` HAL.
5. **`lunch cyanogen_nintendo3ds-userdebug` is required.** `make droidcore` with
   no lunch builds the default `generic` product, and `build-cm7-source.sh`
   then can't find `out/target/product/nintendo3ds/`.
6. **`external/svox` must be staged after `cleanup-cm7-tree.sh`.** The CM fork
   is no longer on GitHub; `stage-svox.sh` puts AOSP's `android-2.3.7_r1` there.
   (The cleanup script leaves `external/svox` alone.)
7. **The 32-bit host tools need hand-made `.so` symlinks.** precise has no
   32-bit libstdc++/zlib *dev* packages, so `aidl`/`aapt` fail to link until
   the `chroot` stage points `libstdc++.so`/`libz.so` at the 32-bit runtimes.
8. **`gperf` is required** (libwebcore's `CSSValueKeywords.h` generation) and is
   in the chroot's package list.
9. **The build runs under `proot -0`, so `out/` stays owned by your user.**
   Nothing needs a `chown`.

## Kernel support used by CM7

The kernel is the base port plus the CM7-relevant fixes:

- **ashmem, binder (32-bit), `/dev/log`** — the Android legacy interfaces.
- **`ctr_lcd_fb`** — the bottom-screen RGB565 framebuffer with the portrait
  transpose done in the kernel, so CM7's stock gralloc and `libGLES_android`
  work unmodified. See [DISPLAY.md](DISPLAY.md).
- **`cacheflush`/PAN fix** — without it nothing reaches the panel.
- **evdev input** — touchscreen and buttons.
- **cgroup/SchedPolicy fix** — CM7's `SchedPolicy` setgid storm (`EACCES`) had
  to be fixed in the kernel.
- **MCU battery/RTC** — `BAT0`/`ADP0`, with a poll so the framework notices the
  charger.
- **CSND/I2S2 + TSC2117 audio** — an ALSA PCM card, no DSP firmware needed.
- **AR6014 Wi-Fi** — the pre-mainline AR6K driver booting Nintendo's NWM
  firmware; see [WIFI.md](WIFI.md).
- **Accelerometer + New 3DS gyroscope** — the MCU's LIS331DLH and the
  ITG-1010 on I2C bus 2, both exposed as IIO devices and polled by the
  `sensors.nintendo3ds` HAL.

## CPU cores and SMP

**In short:** the hardware has 4 cores (New 3DS) / 2 (Old 3DS), but the
release kernel passes `maxcpus=1`, so only one core comes up. Enabling the
rest needs two independent fixes — a loader fix so CPU1 acknowledges its
boot interrupt, and a userspace rebuild so bionic uses the hardware TLS
register — plus, ideally, the SMP memory-barrier rebuild described at the
end of this section. The L2 cache is a separate experiment, not part of
enabling SMP. The rest of this section is the analysis behind that summary.

**Status (merged into this tree from the former `all-cores` branch):
compiled by CI (kernel-loader workflow) and installed on the New 3DS card;
the first all-core hardware boot reached Android handover and froze.
The card was updated with the rebuilt 5.11.22 kernel that
adds the missing Octoblimp real-hardware fixes below; hardware retest
pending.** (3Beans CM7 and CM6 SMP boots reach the launcher; the emulator
does not exercise these hardware paths.)
`port/scripts/patch-firm-loader-smp-eoi.py` adds the CPU1 SGI EOI to the
loader (applied by `build-loader.sh` and to the installer FIRM copy);
`fix-tls-slot.py`/`fix-vectors-rw.py` now *remove* the shared
`0xffff0ff0` mirror (stock TPIDRURO path; `CYANO3DS_LEGACY_KUSER_TLS=1` +
`CYANO3DS_LEGACY_SINGLE_CORE=1` restore the single-core pair, and
`build-kernel.sh` emits `*-maxcpus1.dtb` rollback DTBs); `CONFIG_NR_CPUS=4`
and `CONFIG_HOTPLUG_CPU=y` moved into the tracked defconfig;
`fix-smp-ipi-barriers.py` adds the GIC DSBs on the IPI-send
(`gic_ipi_send_mask`) and CPU-interface-init paths; `fix-smp-hardware.py`
ports the remaining real-hardware fixes (VFP11 `FPEXC.EX` save before
context switch, drop the mismatched Device-memory bottom VRAM alias,
re-kick `IPI_CPU_STOP`, and CSD/IPI progress recovery with stuck-CPU
diagnostics); `ctr_cpufreq` no longer
registers scaling with >1 CPU present (loader clock + performance governor)
and no HRES-valid clocksource is registered (timekeeping is jiffies at
HZ=1000 on every core by design; see docs/BUILD.md "Timekeeping");
`pm.c` refuses suspend with a secondary still online. Both BoardConfig.mk
files set `ARCH_ARM_HAVE_TLS_REGISTER := true` and
`TARGET_CPU_SMP := true`; `port/scripts/scan-kuser-tls.py` checks a built
tree for leftover `0xffff0ff0` references. The installer already runs
all-core today: its FIRM loads `installer/nintendo3ds_{ktr,ctr}.dtb`
(maxcpus stripped by `build-installer.sh`) and inflates its blocked-gzip
ext4 images in parallel (`blocked-gzip.py` + index, `installer/init.sh`).
**Hardware check:** boot `Cyano3DS.firm`, verify `Brought up 2/4 CPUs`,
launcher, `CYANO3DS/selftest.txt`, lid cycles; the `maxcpus=1` DTB and the
`zImage.bak-20261218-smp-broken` kernel on the card are the rollback pair
if anything still wedges.

The hardware really is multi-core: 3dbrew lists the Old 3DS as **2x ARM11
MPCore + 2x VFPv2 at 268 MHz** and the New 3DS as **4x MPCore/VFPv2, up to
804 MHz**.  `nintendo3ds_ctr.dts` therefore has `cpu@0`/`cpu@1`,
`nintendo3ds_ktr.dts` has `cpu@0..3`, both with
`enable-method = "nintendo,3ds-smp"`; the built config has `CONFIG_SMP=y`,
`CONFIG_NR_CPUS=4` and `CONFIG_HOTPLUG_CPU=y`.  `platsmp.c` releases a
secondary core by writing `ctr_secondary_startup` to `0x1FFFFFF0 + n*4`,
which is `SYNC_ADDR` in `firm_linux_loader`, so the loader's `smp_boot` loop
and the kernel agree; `firm_linux_loader`'s `enable_cores23()` powers cores
2/3 on a New 3DS, and `upclock()` leaves the SoC at 804 MHz with the TWD
clock scaled by the `nintendo,3ds-cpuclk` provider.

The release still passes `maxcpus=1` in `chosen/bootargs` of **both** DTS
files.  Removing that word is all the kernel needs to bring the other cores
up, but two independent bugs made it unsafe, and Octoblimp's Android3DS port
fixes both:

1. **CPU1 never EOIs its boot-ROM SGI.**  CPU1 is released through the boot
   ROM stub (`start.S` writes `smp_start` to `0x1FFFFFDC` and sends SGI 1);
   cores 2/3 go through the loader's own `core23_entry()`, which acks and
   EOIs its SGI first.  CPU1 enters Linux with SGI 1 still active, so its
   GIC running priority masks every later IPI.  The ARM11 MPCore has no TLB
   broadcast (`tlb_ops_need_broadcast()` is true — MMFR3[15:12] == 0), so
   every user TLB flush is a synchronous cross-CPU IPI round trip: one deaf
   core wedges the others in `flush_tlb_page()`, and the console repeats
   `wp_page_reuse`, `flush_tlb_page` and `rcu_gp_kthread` backtraces forever.
   Kernel/IPI failure, not bionic. Fix (Octoblimp,
   `patches/firm_linux_loader.diff`): in `smp_start`, after
   `ands r0, r0, #3`, when `r0 == 1` write 1 to `0x17E00110` (GICC_EOIR) and
   `mcr p15, 0, r3, c7, c10, 4` (DSB) before falling into `smp_boot`.
2. **API-10 bionic reads the kuser software TLS slot.**  `libc.so` was built
   for the single-core ARMv5 goldfish target: `pthread_getspecific`,
   `__errno` and `__libc_preinit` load the thread pointer from the one global
   word at `0xffff0ff0`, so a context switch on another core overwrites it
   and the next TLS access faults.  The kernel
   side is already right: `switch_tls_v6k` programs TPIDRURO and mirrors it,
   and `trap_init()` rewrites the `__kuser_get_tls` helper at `0xffff0fe0`
   to `mrc p15, 0, r0, c13, c0, 3` because ARMv6 advertises `HWCAP_TLS`.
   Only the library's inline copy is stale.  Build `libc.so`, `linker` and
   `libdl.so` with `HAVE_ARM_TLS_REGISTER`: add
   `ARCH_ARM_HAVE_TLS_REGISTER := true` to
   `device/nintendo/nintendo3ds/BoardConfig.mk` (the variable is read by
   `bionic/libc/Android.mk` and `bionic/linker/Android.mk`; the armv6-vfp
   combo file does not set it, and `BoardConfig.mk` is read before
   `combo/select.mk`, so a device-local line is enough).  Octoblimp passes
   `-DHAVE_ARM_TLS_REGISTER` to the same three libraries by hand
   (`scripts/build_{bionic_libc,linker,libdl}.sh`) and proves the register
   survives a syscall in `scripts/test_tls.sh`.  The alternative, patching
   the three slot reads in the shipped `libc.so`, avoids a rebuild but has to
   synthesize an ARM-mode `mrc` for the two Thumb functions.
   Nothing else in `/system/lib` contains the slot's address: `linker` only
   calls the (kernel-patched) helper, and `libm`, `libdvm` and `libstdc++`
   have no TLS access of their own.

One more CM7-specific gap: `TARGET_CPU_SMP` is not set in
`BoardConfig.mk`, so the build defines `ANDROID_SMP=0` for `libcutils` and
`libdvm` and passes `--uniprocessor` to dexpreopt.  The atomics themselves
are still LDREX/STREX, but `android_memory_barrier()` is then only a compiler
barrier, and the odex quickening skips the `_VOLATILE` opcodes for field
access (Dalvik's `gDvm.dexOptForSmp`).  On one core that is what every
upstream build does; on SMP it is a memory-ordering risk (Octoblimp's Eclair
tree had to replace its UP-only atomics for the same reason).  Closing it is
a userspace rebuild: `TARGET_CPU_SMP := true` in `BoardConfig.mk`, rebuild
`libcutils`/`libdvm` and re-odex (or a full `droidcore`, which regenerates
everything consistently).  Not required for the cores to come up, but it
belongs in the same change if the goal is a stable SMP card.

Octoblimp also hardens the hardware paths (`patches/linux.diff`): a `dsb()`
after the GIC distributor's SGI write and after each secondary's CPU-interface
init, a re-kick every millisecond in `smp_send_stop()`, a progress-recovery
path in `kernel/smp.c` for `smp_call_function_many()` (the integrated ARM11
GIC can leave one queued), the VFP11 `FPEXC.EX` save fix (an undef in
`__schedule` with IRQs off is fatal and wedges the other cores on their
TLB-flush IPI), and dropping `nintendo3ds_bottom_lcd_map_fb()`'s Device alias
of VRAM (mismatched attributes against simplefb's write-combining mapping
cause imprecise aborts at the next `dsb`, typically a TLB-flush barrier).
All of these are applied by `apply-kernel-port.sh`.

Deliberately different from Octoblimp's build: `CONFIG_CACHE_L2X0` is **off**
here.  Their New 3DS tree enables the PL310 (DT node `arm,pl310-cache` at
`0x17E10000`, `.l2c_aux_val = 0`, `.l2c_aux_mask = ~0UL` in `main_ctr.c`)
because `enable_fcram_l2()` only powers the block, it does not run the
cache's own invalidate+enable sequence.  Our kernel leaves it unmanaged, so
SMP coherency stays SCU-only.  Treat L2 as a separate performance experiment
with its own A/B boot, not as part of enabling the cores.

3Beans cannot validate any of this (one core, no gyro model, no ARM9 timer).
The check is on the console: `smp: Brought up 4 CPUs` on a New 3DS (2 on an
Old 3DS), a normal boot to the launcher, then `CYANO3DS/selftest.txt`.

## Graphics

CM7 composites in software. `ctr_lcd_fb` presents a normal double-buffered
RGB565 fbdev with `FBIOPAN_DISPLAY`; the panel's portrait wiring is hidden in
the driver. `libEGL` loads `libGLES_android`, which renders through
PixelFlinger. Expect a usable but not fast UI.

## Audio

The XpertTeak DSP needs Nintendo's signed firmware, so the port does not use
it. The TSC2117/AIC3010 codec has a second I2S input fed by the **CSND** DMA
sound engine; `ctr_snd.c` drives codec and CSND and exposes an **ALSA PCM
card**. CM7's ALSA HAL (`BOARD_USES_ALSA_AUDIO`) then plays through `/dev/snd`.

The CSND channel is mono, so the driver downmixes the interleaved ALSA ring.
Playback is correct-pitch mono.

The hardware programming follows Android3DS/Octoblimp's `ctr_csnd.c`, which is
verified to make sound on a real console: their codec bring-up (both I2S lines
at 32.73 kHz, no EQ upload), their output-stage monitor that re-arms the
speaker path if it drops during a stream, and the microphone (the DSi MIC
block at 0x10162000, drained by a 1 ms timer) as the card's ALSA capture
stream, which `AndroidCapture` in `asound.conf` already points at.

## Camera

**Bottom line:** a source-built image has a working camera — the real HAL
is built into `system.img` in-tree (first paragraph below). The
`CYANO3DS/libcameraservice.so` card file mentioned later is a test
override for trying a new HAL without rebuilding the image; the release
zip does not contain it and does not need to.

`ctr_cam.c` is Android3DS/Octoblimp's MT9V113 capture driver (`/dev/ctr_cam`,
one YUYV frame per `read()`). The real HAL is built **in-tree**:
`port/scripts/fix-cm7-camera.py` (run by `apply-cm7-device.sh` before
`make`) installs Octoblimp's `CameraHardwareN3ds.{cpp,h}` (tracked under
`port/userland/camera/`, moved to Gingerbread) into
`frameworks/base/services/camera/libcameraservice`, makes that module
build `CameraService.cpp` + `CameraHardwareN3ds.cpp` instead of the stub
(`CameraHardwareStub.cpp`/`FakeCamera.cpp`, with `USE_CAMERA_STUB` kept
consistent so only one `libcameraservice.so` module exists) and applies the
RGB565 preview patch to `CameraService.cpp`. So `make droidcore` produces
the real `libcameraservice.so` as a product module, `build-cm7-source.sh`
packs it unchanged (verifying the `/dev/ctr_cam`, `N3DS_CAMERA_HAL` and
`rgb565` markers read-only), and `android/system.img` — therefore a freshly
installed card — carries the real HAL and `media_profiles.xml` (without it
`CamcorderProfile` is null and video mode force-closes) with no card file
and no post-build insertion.

`media_profiles.xml` is installed twice on purpose: the device product
copies it to `/etc/media_profiles.xml` in the image
(`device/nintendo/nintendo3ds/media_profiles.xml`, the CM7 two-camera file,
via `PRODUCT_COPY_FILES`), and `mkinitramfs.sh` puts
the same file at `/etc/media_profiles.xml` in the **initramfs** for CM7
(`ANDROID_FLAVOR=cm6` selects the separate single-camera Froyo file from
`port/userland/device-cm6/ctr/media_profiles.xml`).  CM7's
`MediaProfiles::getInstance()` opens the absolute path `/etc/media_profiles.xml`,
and on this port `/` is the initramfs root (the image is only bind-mounted at
`/system`), so the image copy is never the one that is read.  Without the
initramfs copy the guest logs `MediaProfiles: could not find media config xml
file` at boot, every quality (including `hd`, which `isHDCapable()` probes)
throws, and video mode dies with
`FATAL EXCEPTION: Error retrieving camcorder profile params`.  Both copies
carry one `CamcorderProfiles` element per camera id (0 back, 1 front) for the
same reason: a missing id makes `CamcorderProfile.get()` throw for that
camera.

`CYANO3DS/libcameraservice.so` still overrides `/system/lib` at boot (the boot
stage copies card `.so` files over it), which is useful for testing a new HAL
without rebuilding the image.  The release zips do not contain it.

Camera id 0 is the outer right sensor (back), id 1 the inner one (front).
Preview is RGB565 (without copybit, libagl shows NV21 as grey) and the
`CameraService.cpp` patch makes SurfaceFlinger allocate RGB565 preview
buffers for it.

The Old 3DS mounts its cameras differently from the New 3DS (AuroraOS measured
this on hardware): the picture is vertically flipped, the back pair is also
mirrored, and Cb/Cr are swapped.  `CameraHardwareN3ds` reads the model from the
device-tree `compatible` string (`nintendo,ctr` vs `nintendo,ktr`) and applies
that correction (plus the JPEG encoder) on Old models only; the
`n3ds.cam.flipv`, `n3ds.cam.fliph` and `n3ds.cam.swapuv` properties override
it for A/B tests.

## External storage

The boot stage owns the card, so Android's `vold` cannot mount it. Instead the
card is mounted with vold's owner (`system:sdcard_rw`, mask `0002`; vold's
`0702` would lock system_server out of the card APKs in `/system/app`),
bound at `/mnt/sdcard`, and `/bin/fakevold` takes vold's place in `init.rc`
and answers MountService with "sdcard /mnt/sdcard mounted". The kernel gets
Android's `VFAT_IOCTL_GET_VOLUME_ID`, which MediaProvider needs.

## Input and the screen

The touchscreen uses the direct-touch evdev driver from Android3DS/Octoblimp
(median of the FIFO samples, `INPUT_PROP_DIRECT`, fixed calibration), with the
circle pad on a separate trackball device. Buttons are mapped through
`qwerty.kl`; A is OK, B is Back, L is Menu, R is Search, ZL/ZR are Volume down/up and HOME is Home.

Automatic screen-off/lock is opt-in: fresh and upgraded boots default
`screen_off_timeout` to `-1` (never auto-sleep/lock) and lid sleep is off by
default. Choose a timeout or lid sleep in the stock **Settings → Cyano3DS**
screen (or stock Display timeout); `Settings.System cyano3ds_*` values are
applied on the next restart, with a one-time migration marker
(`/data/.cyano3ds_screen_awake`) preserving an explicit user timeout. `CYANO3DS/screen-timeout`
`CYANO3DS/power-mode` (`legacy` default or `android`), `CYANO3DS/screen-timeout`
(milliseconds, or `-1` for never) and `CYANO3DS/lid-sleep` are card-level
overrides that win over the settings screen, written into `settings.db` before
Android starts, or after `bootCompleted` on a fresh first boot. A timeout,
short POWER press or enabled lid close blanks both panels and shows the stock
CM7 slide lock screen; POWER, HOME, L and a lid open wake it. Touch does not
wake (stock Android behaviour). There is no helper that disables the keyguard,
so the lock screen is always there after sleep or a power-button sleep.

The power button is Android's: the `mcu_buttons` input device reports
`KEY_POWER` with `WAKE` in `qwerty.kl`, so a short press sleeps/wakes and a
long press opens the power menu. The MCU hardware long-hold still force-powers
off. Charging no longer blocks sleep: `stay_on_while_plugged_in` is migrated to
`0` once (marker `/data/.cyano3ds_stayon_reset`); after that, stay-awake is a
normal user setting. Before every real suspend the kernel calls
`/bin/presuspend` (via the lid driver's `presuspend_hook`), which flushes logs
and `/data` to the card without holding a wake lock. Android's power menu
finishes in `/bin/pre-shutdown`, which flushes logs/data, syncs and powers off
without re-broadcasting `ACTION_SHUTDOWN` or killing processes again. Light
screen-off sleep is the only safe/enabled suspend mode; deep PDN sleep is
disabled (unsafe until FCRAM self-refresh exists) and
`cyano3ds_suspend_mode` values other than `light` are ignored (see
[docs/INSTALL.md](INSTALL.md#8-sleep-screen-timeout-and-diagnostics)).

**The keyboard is always inline.** Gingerbread's
`InputMethodService.onEvaluateFullscreenMode()` answers `true` whenever the
screen is landscape and the field did not set `IME_FLAG_NO_FULLSCREEN`. The
bottom screen is always landscape, so every such field got the fullscreen
"extract" editor, whose `startExtractingText()` fails on this port
(`mExtractedText = null`) and which then swallowed every keystroke: the
keyboard appeared, typing into the Wi-Fi password field did nothing, and
pasting worked. `onEvaluateFullscreenMode()` now always returns `false`.
`port/scripts/fix-cm7-ime.py` patches the framework source and is run by
`apply-cm7-device.sh`, so a full `droidcore` keeps it. (The former script
that flipped the same return inside a prebuilt image's `framework.jar` is
deleted; rebuild from source instead.)

## Motion sensors

Two IMUs are available:

- **Accelerometer** — a ST LIS331DLH behind the MCU. The existing
  `drivers/platform/nintendo3ds/mcu/accel.c` exposes it as an IIO device
  (`in_accel_{x,y,z}_raw`, `in_accel_scale`, `in_accel_en`).
- **Gyroscope** — the New 3DS gyroscope on I2C bus 2 (`0x10148000`, the
  IR/gyro bus). Two different parts are fitted: the InvenSense ITG-1010 on
  the XL boards, whose 7-bit address is set by its AD0 pin (`0x69`, GBATEK
  "2:D2h", or `0x68`, "2:D0h"), and the ST L3GD20H on the small New 3DS
  (KTR), whose ID register `0x0F` reads `0xD7` and which answers at `0x6B`
  ("2:D6h", the address 3dbrew lists for `i2c::HID` device 9). `ctr_gyro.c`
  reads the ID registers, probes all three addresses, and binds through an
  I2C client at whichever answered, so the DT node only has to name one of
  them. Neither part is register compatible with the ITG-3200/ITG-3270 of
  the Old 3DS (same `0x68` ID byte, but at `0x75` instead of `0x00` and with
  the outputs at `0x43..0x48`); the L3GD20H keeps its outputs at `0x28..0x2D`
  little-endian and only auto-increments the register address when bit 7 of
  the sub-address is set (without it a burst read repeats one register).
  `ctr_gyro.c` drives both directly and exposes `in_anglvel_{x,y,z}_raw`,
  `in_anglvel_scale`, `in_anglvel_{x,y,z}_calibbias` and `in_anglvel_en`.
  `add-ctr-gyro.py` installs it and adds the DT node under `&i2c3`.

A gyroscope does not read zero while sitting still. The L3GD20H in the KTR
this was brought up on reports about `(-29, +10, -31)` LSB, and at 70 mdps/LSB
that is 2 deg/s that Android integrates forever — a game's aim walks across the
screen with the console on the table. `/bin/gyrocal` (built from
`port/userland/tests/gyrocal.c`, run by the init once the IIO nodes exist)
restores the offset saved on the card, then powers the part, discards five
samples while the filter settles, averages 64 more and writes the mean to
`in_anglvel_*_calibbias` — but only if the spread over those samples proves the
console was not being handled (40 LSB on any axis means it was, and then the
previous calibration is kept rather than replaced with garbage). The driver
subtracts `calibbias` from every raw read, so the offset lives in the kernel and
both the Android HAL and the boot self-test see corrected values. The values
are saved to `CYANO3DS/gyro-calib`; delete that file to make the next boot
relearn them.  Because the offset also moves as the part warms up (the
datasheet allows 0.03-0.05 dps per degree, a few LSB over the first minutes),
the self-test runs `/bin/gyrocal` a second time once the console has been on
for a few minutes.  That run measures the leftover on top of the calibration
already in force and adds to it, so it refines rather than replaces, and the
same stillness gate means a console being played is left alone.

Finding a sensor that is not there needs an error, not `FF`: `ctr_i2c.c`
(linux-3ds) only looked at the ACK bit after data bytes, so a read from an
unpopulated address returned `FF FF` and looked successful, and a NAK aborted
without a STOP, leaving the bus paused for the next transfer.
`fix-i2c-ack.py` (`apply-kernel-port.sh` runs it) checks the address ACK,
returns `-ENXIO`, ends a failed transfer with `STOP|PAUSE` like the ARM9
firmware does, and advertises the core's emulated SMBus transfers so `i2cdetect
-y 2`, `i2cget` and `i2cset` work from the console.

The `sensors.nintendo3ds` HAL (`device/nintendo/nintendo3ds/sensors`) finds the IIO
channels by name, so the `iio:deviceN` numbering does not matter. It enables
the sensors when an app asks for them, polls at `setDelay()`'s rate (`minDelay`
is 20 ms for the accelerometer, 10 ms for the gyroscope), and reports standard
`SENSOR_TYPE_ACCELEROMETER` / `SENSOR_TYPE_GYROSCOPE` events. Both parts run at ±2000 °/s: the scale is 0.001065264 rad/s per LSB on the
ITG-1010 and 0.001221730 on the L3GD20H, and `in_anglvel_scale` reports
whichever part was found.

### Reference: axis mapping and calibration

The rest of this sensor detail is reference material — how the raw chip
axes become Android axes, and how the zero-rate offset is calibrated. The
one formula to know is `accel = gyro = (-raw_x, +raw_y, -raw_z) × scale`
(below).

The chip axes are not the Android screen axes. Azahar documents the console's
motion frame in `core/frontend/input.h` (x+ = D-pad left, y+ = out of the
touch screen, z+ = D-pad up) and `hid.cpp` converts it to the registers as
`accel raw = (-2x, -2z, 2y)` and `gyro raw = (x, z, -y)`, so raw x is the
D-pad-left axis, raw y the D-pad-up axis and raw z the out-of-screen axis. The
HAL maps both sensors to the Android frame (x+ right, y+ up, z+ out of the
screen) with

```
accel = (-raw_x, +raw_y, -raw_z) * in_accel_scale
gyro  = (-raw_x, +raw_y, -raw_z) * in_anglvel_scale
```

The signs are measured, not guessed: a console lying flat with the screen up
reports raw `(650, 580, -16276)` and `|raw| * in_accel_scale = 9.75 m/s^2`, so
one g sits on raw z alone and the registers hold the LIS331's 12-bit values
left-justified (1024/g << 4 = 16384/g, which is what the driver's
`9.80665/16384` scale assumes). Android's accelerometer reports the *up*
vector, so flat and screen-up has to read `+g` on z - raw z reads `-g` in that
pose, which fixes that sign; the console's x+ is the D-pad's left while
Android's is the screen's right, which fixes the other. Both sensors end up
with the same map because the gyro's raw signs are the opposite of the
accelerometer's in `hid.cpp` and the accelerometer's vector is negated on the
way in.

This matters more than it looks: `WindowOrientationListener` in CM7 computes
`-atan2(-x, y)`. With raw z on Android's y (an earlier version of the HAL) a
console lying still on a table read `(0.39, -9.75, 0.35)` and the framework
landed on 177.7 degrees, its `ROTATION_180` band - "reverse portrait" while the
console sat on a table. With raw z on Android's z the tilt is 90 degrees, past
its `MAX_TILT` of 75, so orientation is ignored and the launcher stays in
landscape. The map is `map_axis()` in the HAL source and the boot selftest
prints both the raw and the mapped values plus the pose it infers. The HAL also
logs `accel <x> <y> <z> -> <pose>` whenever the pose changes, so every
`WindowManager: Setting rotation to N` line in `android-log.txt` can be matched
against the current reading - if the log and the pose disagree, the map
is wrong.

The sensors also need their two feature files
(`android.hardware.sensor.accelerometer.xml`, `...gyroscope.xml`) in
`/system/etc/permissions`, or PackageManager reports the hardware as absent
even though the HAL streams are there: a source build copies them from
`device/nintendo/nintendo3ds/` through `device_nintendo3ds.mk` into every
built image, and packaging verifies them read-only (a tree missing them
fails the package step). There is no route that writes them into a
prebuilt `system.img`.
`CYANO3DS/selftest.txt` checks both files. There is no magnetometer,
calibration data or `rotation vector` sensor; games that need those still see
only the raw accelerometer/gyroscope streams.

`make droidcore` puts the HAL in the build tree as
`system/lib/hw/sensors.nintendo3ds.so`: it is a device-product module
(`device/nintendo/nintendo3ds/sensors`, listed in `PRODUCT_PACKAGES`), so a
full build always produces it together with the bionic libraries it links
against. There is no standalone HAL build or image-insertion step any
more; if the packed image lacks `sensors.nintendo3ds.so` the package step
fails closed (`verify-system-img.py`) instead of booting to a silent
`SensorService: couldn't load sensors module` in logcat.

The boot selftest (`CYANO3DS/selftest.txt`) reports both IIO devices, the HAL
and feature files, and scans bus 2 with `i2cdetect`/`i2cget` — it prints what
answers at `0x68`, `0x69` and `0x6b`, so a gyroscope that is missing, at the
wrong address or unpowered is one boot away from being obvious. It also checks
that the gyroscope reads within 10 LSB of zero at rest, which fails if the
zero-rate calibration was not applied.

## First boot

- The first boot is slow: the boot stage pre-optimises the system apps
  (Dalvik dexopt) and `PackageManager` scans every package. Don't power off
  while the top screen is counting packages.
- **Where `/data` lives depends on the card** (see
  [INSTALL.md](INSTALL.md#7-where-your-settings-live-data)):
  - since 0.3.0 the normal case is an **ext4 partition** — `/data` is
    persistent, `/system` is read from it, and the dexopt cache stays in
    `/data/dalvik-cache`;
  - on a FAT-only bring-up card (`CYANO3DS/allow-fat-boot`) `/data` is a
    tmpfs seeded from `data.img` and restored from the
    `android/data-cm7*.tar` saves, with the dexopt cache in
    `android/dalvik.tar`. Watch for `No space left on device` in the logs.
- CM ships extras that need hardware the 3DS does not have (DSPManager, FM,
  Bluetooth, CMStats/updates, `rild`). They should fail gracefully; anything
  that crash-loops can be removed from `/system/app`.

## Status

- Boots to ADWLauncher + SystemUI; Settings, Contacts and Calculator run.
- Touch, buttons, audio playback, the battery indicator, cameras and the
  accelerometer/gyroscope work. `CYANO3DS/selftest.txt`, written after each
  boot, checks most of them.
- Wi-Fi associates and gets a DHCP lease; long-term link stability on
  hardware is unverified. See [WIFI.md](WIFI.md).
- Lid sleep is verified in the 3Beans emulator, not yet on physical
  hardware.
- The microphone is unreliable (see [README.md](../README.md)).
- Only one CPU core is brought up in the shipped release (`maxcpus=1`); the
  current tree removes it pending a rebuild + hardware test.  See
  *CPU cores and SMP* above.
- No GPU, no second Android screen — see [SCOPE.md](SCOPE.md).
