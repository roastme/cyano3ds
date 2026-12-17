# CyanogenMod 6 (Android 2.2 Froyo) for the Old 3DS / 2DS

An experimental source build of CM6 (`froyo-stable`) for the CTR (Old) 3DS
family, which has 128 MB of RAM and one core at 268 MHz. It also boots on a New
3DS, but runs as an Old 3DS there: use the CM7.2 build on New consoles.

## Building

1. Sync: `repo init` against `port/cm6-manifest/default.xml` (a trimmed CM
   `froyo-stable` manifest: device projects dropped, `external/apache-http` and
   `prebuilt` pinned to `android-2.2_r1.3`), then `repo sync -c --no-tags`.
2. `bash port/scripts/cm6-rootless.sh bootstrap chroot port build package`
   (an i386 Ubuntu 12.04 chroot under proot, no root needed; the build takes
   about an hour).
3. `ANDROID_FLAVOR=cm6 bash port/scripts/mkinitramfs.sh out/cm6-dist`, then
   stage the card:

   ```bash
   ANDROID_FLAVOR=cm6 bash port/scripts/mksd.sh out/sd-cm6 --with-android --dist=out/cm6-dist
   ```

   `mksd.sh` picks the CM6 image pair (`out/cm6/android`), the Old 3DS device
   tree (`nintendo3ds_ctr.dtb`) and `Cyano3DS-CM6.firm` by flavor; `--dist=`
   points it at the CM6 initramfs, which is built into its own directory
   because the flavor is baked into `/init`.
4. The persistent ext4 partition (required to boot 0.3.0).  Build the CM6
   installer after the initramfs and stage it on the CM6 card:

   ```bash
   ANDROID_FLAVOR=cm6 bash port/scripts/build-installer.sh "$HOME/p3ds/src" out
   # -> out/cm6-installer/, out/Cyano3DS-Install-CM6.firm
   ```

   Copy `out/cm6-installer/` to the card as `installer/`, copy
   `out/Cyano3DS-Install-CM6.firm` to the card root, and boot it once.  It
   asks for the ext4 size (192…1024 MiB, 384 default; `EXT4_MIB` changes the
   default and `EXT4_SIZES` the list) and whether to check
   `installer/SHA256SUMS` (A checks, B skips), creates
   the partition, copies the CM6 `android/system.img` into `/system`, and
   installs the CM6 initramfs.  Afterwards boot `Cyano3DS-CM6.firm`
   (`Cyano3DS.firm` on the card) as usual.  A CM6 card without the partition
   now stops with a message on the top screen instead of booting the old
   FAT-only layout; `CYANO3DS/allow-fat-boot` keeps that layout for bring-up.

   The CM6 source build ships `installd` with the dexopt-child-keeps-root
   patch and the `cyano3ds-installd-dexopt-root` marker, so on ext4 the boot
   stage skips its root pre-dexopt and Android only optimises changed apps.

   The same build also points Dalvik's cache at `/data`: Froyo's stock
   `init.rc` exports `ANDROID_CACHE=/cache` and optimises every `/system` dex
   into `/cache/dalvik-cache`, which on this port is a tmpfs.  The build sets
   `dalvik.vm.dexopt-data-only=1` in `default.prop` and rewrites the export to
   `/data`, so the boot stage's pre-dexopt (and `android/dalvik.tar` when `/data`
   is RAM) is the only cache used; without this every boot re-optimised all 55
   jars and apps into RAM, and on the 128 MiB consoles the duplicate cache
   pushed `system_server` into a SIGBUS loop.

The device tree is in `port/userland/device-cm6/ctr/`.

## Hardware HALs

CM6 originally shipped only `gralloc.default.so`.  The source build now
produces the three Froyo HALs the 3DS needs (`build-cm6-source.sh` runs
`build-cm6-hals.sh` and `install-system-hals.sh` after `droid`):

| library | source | what it does |
| --- | --- | --- |
| `/system/lib/hw/lights.ctr.so` | `device/nintendo/ctr/lights` (the same `lights.c` as CM7) | `LIGHT_ID_BACKLIGHT` writes both `/sys/class/backlight/ctr-bottom/brightness` and `ctr-top/brightness`, so Settings → Display dims both panels |
| `/system/lib/hw/sensors.ctr.so` | `port/userland/device-cm6/ctr/sensors/sensors_nintendo3ds.c` | Froyo control/data HAL: MCU LIS331DLH accelerometer + the I2C gyroscope, via the IIO attributes |
| `/system/lib/libcameraservice.so` | `port/userland/camera/CameraHardwareN3ds.cpp` + Froyo `CameraService.cpp` (RGB565 preview patch) | one camera through Froyo's `openCameraHardware()`; 320×240 RGB565 preview, 640×480 JPEG stills |

`device/nintendo/ctr/ctr.mk` also copies `media_profiles.xml` (CamcorderProfile
returns null without it, and the Camera app's video mode force-closes) and a
`handheld_core_hardware.xml` without the compass claim, plus the accelerometer
and gyroscope feature files.

The gyroscope is driven by `ctr_gyro.c` on all models: ITG-3200/ITG-3270 on
the Old 3DS (I2C 2:0x68), ITG-1010 on the New 3DS XL (2:0x69/0x68) and
L3GD20H on the small New 3DS (2:0x6B).  The driver probes all three addresses,
so the same kernel runs on every console; `/bin/gyrocal` stores the measured
zero-rate offset in `in_anglvel_*_calibbias`.

For an already-built `android/system.img`, `build-cm6-hals.sh` builds the three
libraries standalone against the CM6 headers and toolchain, and
`FLAVOR=cm6 bash port/scripts/install-system-hals.sh out/cm6/android/system.img`
writes them into the image.

## Known issues

- The home screen shows a "Problem loading widget" toast: a stock widget's
  package is not in the trimmed tree.
- logcat reports `KeyCharacterMap: Can't open keycharmap file`; the
  `qwerty.kcm` install name does not match what Froyo's `BUILD_KEY_CHAR_MAP`
  expects.
- The microphone is silent.
- **Landscape keyboard — fixed in v0.3.0-beta3.** Froyo treats an
  implicit soft-keyboard request in fullscreen landscape as denied, so the IME
  never starts in Term or Contacts; the CM7 `build-ate.sh` patch only covers
  CM7's AndroidTerm. `port/scripts/fix-cm6-ime-fullscreen.py` flips
  `InputMethodService.onEvaluateFullscreenMode()`'s landscape return from true
  to false in the prebuilt `framework.jar`, so implicit show requests are
  accepted for every app. It patches a CM6 `system.img` in place and is
  idempotent:
  `python3 port/scripts/fix-cm6-ime-fullscreen.py out/cm6/android/system.img`.
  Verified in 3Beans: stock `Term.apk` opens LatinIME after the patch.
- `dbus-daemon` restarts about every 5 s (no `/etc/dbus.conf`), which adds
  CPU load and console noise on the first minutes after boot.
- The 3Beans emulator does not model the cameras, the I2C gyroscope, the LCD
  backlight block or an accelerometer that moves: the HALs load and the paths
  are exercised there, but sensor values, camera frames and the actual
  brightness need a real console.
