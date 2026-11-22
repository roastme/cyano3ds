# CyanogenMod 7.2 on the Nintendo 3DS

Cyano3DS runs **CyanogenMod 7.2** (Android 2.3.7, `PLATFORM_VERSION=2.3.7`,
API level 10) compiled from source for a real `device/nintendo/nintendo3ds`
tree. It boots on real hardware to **ADWLauncher** with SystemUI, Settings and
the stock CM apps.

This document is the technical record of the CM7 port. For the display and
Wi-Fi bring-up, see [DISPLAY.md](DISPLAY.md) and [WIFI.md](WIFI.md); for the
hard limits, [SCOPE.md](SCOPE.md).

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
`run 'cmd'` runs a command inside the chroot. See [BUILD.md](BUILD.md) step 4.

```bash
bash port/scripts/cm7-rootless.sh                 # tools, bootstrap, chroot, sync
bash port/scripts/cm7-rootless.sh port            # device tree, svox staging
bash port/scripts/cm7-rootless.sh build           # lunch + make droidcore -j2 (inside the chroot)
bash port/scripts/cm7-rootless.sh package         # out/android/*.img, out/cm7-init/
bash port/scripts/mkinitramfs.sh
bash port/scripts/mksd.sh --with-android
```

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

## Build problems that cost a failed build

Each of these has made a CM7 build "look like it built" while producing
nothing bootable:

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

`ctr_cam.c` is Android3DS/Octoblimp's MT9V113 capture driver (`/dev/ctr_cam`,
one YUYV frame per `read()`). CM7 was built with the stub camera, so
`port/userland/camera/build-camera-hal.sh` rebuilds CM7's own
`libcameraservice.so` with Octoblimp's HAL (`CameraHardwareN3ds`, moved to
Gingerbread) in place of the stub, against CM7's libraries from `system.img`.
Copy the result to `CYANO3DS/libcameraservice.so`: the boot stage installs card
`.so` files over `/system/lib`, and deleting the file brings the stub back.
Camera id 0 is the outer right sensor (back), id 1 the inner one (front).
Preview is RGB565 (without copybit, libagl shows NV21 as grey).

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

CM7's screen-timeout would turn the panel off and then drop all input. A small
helper (`com.cyano3ds.PortHelper`, built as `/bin/porthelper.jar` by
`mkinitramfs.sh`) holds a `SCREEN_BRIGHT_WAKE_LOCK` and
refreshes user activity, which keeps the screen on. A card file
`CYANO3DS/nohelper` disables it.

## Motion sensors

Two IMUs are available:

- **Accelerometer** — a ST LIS331DLH behind the MCU. The existing
  `drivers/platform/nintendo3ds/mcu/accel.c` exposes it as an IIO device
  (`in_accel_{x,y,z}_raw`, `in_accel_scale`, `in_accel_en`).
- **Gyroscope** — the New 3DS' InvenSense ITG-1010 on I2C bus 2
  (`0x10148000`, the IR/gyro bus). Its 7-bit address is set by the chip's
  AD0 pin: `0x69` (GBATEK "2:D2h") on the XL boards, `0x68` ("2:D0h") on
  others, so `ctr_gyro.c` checks the DT node's address first and then the
  other one, and binds through an I2C client at whichever answered. It is not
  register compatible with the ITG-3200/ITG-3270 used by the Old 3DS (same
  WHO_AM_I byte `0x68`, but at `0x75` instead of `0x00` and with the outputs at
  `0x43..0x48`), so `ctr_gyro.c` drives it directly and exposes
  `in_anglvel_{x,y,z}_raw`, `in_anglvel_scale` and `in_anglvel_en`.
  `add-ctr-gyro.py` installs it and adds the DT node under `&i2c3`.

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
`SENSOR_TYPE_ACCELEROMETER` / `SENSOR_TYPE_GYROSCOPE` events. The ITG-1010 is
run at ±2000 °/s, so its scale is 0.001065264 rad/s per LSB.

The chip axes are not the Android screen axes. The HAL maps the raw values to
the Android frame:

```
accel = ( raw_x,  raw_z,  raw_y) * in_accel_scale
 gyro = (-raw_x, -raw_z, -raw_y) * in_anglvel_scale
```

The accelerometer mapping follows the HID module's raw-entry layout; the
gyroscope is mounted rotated and its signs are the one part that still needs a
console-in-hand check. Both mappings are isolated in `map_accel()` and
`map_gyro()` in the HAL source.

Install the two feature files
(`android.hardware.sensor.accelerometer.xml`, `...gyroscope.xml`) from the
device product so PackageManager and apps see the hardware. There is no
magnetometer, calibration data or `rotation vector` sensor; games that need
those still see only the raw accelerometer/gyroscope streams.

The boot selftest (`CYANO3DS/selftest.txt`) reports both IIO devices, the HAL
and feature files, and scans bus 2 with `i2cdetect`/`i2cget` — it prints what
answers at `0x68`, `0x69` and `0x6b`, so a gyroscope that is missing, at the
wrong address or unpowered is one boot away from being obvious.

## First boot

- The boot stage pre-optimises the system apps and saves the result to
  `android/dalvik.tar`, so the first boot is slow and later boots are faster.
- **`/data` is a small tmpfs**, seeded from `data.img` and restored from the
  `android/data-cm7*.tar` saves (see [INSTALL.md](INSTALL.md)). Watch
  `No space left on device` in the logs.
- CM ships extras that need hardware the 3DS does not have (DSPManager, FM,
  camera, Bluetooth, CMStats/updates, `rild`). They should fail gracefully;
  anything that crash-loops can be removed from `/system/app`.

## Status

- Boots to ADWLauncher + SystemUI; Settings, Contacts and Calculator run.
- Touch, buttons, audio, the microphone, the battery indicator, Wi-Fi, lid
  sleep, the cameras and the accelerometer/gyroscope work.
  `CYANO3DS/selftest.txt`, written after each boot, checks most of them.
- No GPU, no second Android screen — see [SCOPE.md](SCOPE.md).
