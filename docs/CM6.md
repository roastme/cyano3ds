# CyanogenMod 6 (Android 2.2 Froyo) for the Old 3DS / 2DS

CM6 is the experimental build for consoles that cannot run the main CM7.2
image. It boots on a New 3DS too, but there it runs as an Old 3DS (one core
at 268 MHz, Old 3DS device tree) — use CM7.2 on New consoles.

| | CM6 (this page) | CM7.2 (main build) |
| --- | --- | --- |
| Console | Old 3DS / 2DS (128 MB, 1 core at 268 MHz) | New 3DS family |
| Android | 2.2 Froyo (`froyo-stable`), API 8 | 2.3.7 Gingerbread, API 10 |
| Device tree | `port/userland/device-cm6/ctr/` | `port/userland/device/nintendo3ds/` |
| Docs | this file | [CM7.md](CM7.md) |

## Building

In short: sync the trimmed CM6 manifest, build inside a rootless Ubuntu
12.04 chroot (like CM7, but i386), build the initramfs and installer with
`ANDROID_FLAVOR=cm6`, then stage the card.

1. **Sync the sources** against the trimmed manifest (device projects
   dropped; `external/apache-http` and `prebuilt` pinned to
   `android-2.2_r1.3`):

   `repo init` against the local manifest in
   `port/cm6-manifest/default.xml`, then `repo sync -c --no-tags`.

2. **Build the image** (about an hour; no root needed — the i386 12.04
   chroot runs under `proot`):

   ```bash
   bash port/scripts/cm6-rootless.sh bootstrap chroot port build package
   ```

   This produces `out/cm6/android/system.img` and the matching `/data`
   seed. The build also applies two fixes described under *Two build-time
   fixes* below (the `installd` dexopt patch and the Dalvik cache
   location); you do not need to run them by hand.

3. **Build the initramfs and stage the card.** The flavour is baked into
   `/init`, so CM6 gets its own initramfs directory:

   ```bash
   ANDROID_FLAVOR=cm6 bash port/scripts/mkinitramfs.sh out/cm6-dist
   ANDROID_FLAVOR=cm6 bash port/scripts/mksd.sh out/sd-cm6 --with-android --dist=out/cm6-dist
   ```

   `mksd.sh` picks the CM6 image pair (`out/cm6/android`), the Old 3DS
   device tree (`nintendo3ds_ctr.dtb`) and `Cyano3DS-CM6.firm` from the
   flavour.

4. **Build the ext4 installer** (required to boot 0.3.0) and put it on the
   card:

   ```bash
   ANDROID_FLAVOR=cm6 bash port/scripts/build-installer.sh "$HOME/p3ds/src" out
   # -> out/cm6-installer/, out/Cyano3DS-Install-CM6.firm
   ```

   Copy `out/cm6-installer/` to the card as `installer/`, copy
   `out/Cyano3DS-Install-CM6.firm` to the card root, and boot it once. It
   asks for the ext4 size (192–1024 MiB, 384 MiB default; `EXT4_MIB` and
   `EXT4_SIZES` change the default and the list), asks whether to check
   `installer/SHA256SUMS` (A checks, B skips), creates the partition,
   copies the CM6 `system.img` into `/system` and installs the CM6
   initramfs. Afterwards boot `Cyano3DS-CM6.firm` (on the card:
   `Cyano3DS.firm`) as usual — see [INSTALL.md](INSTALL.md).

   A CM6 card without the partition stops with a message on the top screen
   instead of booting the old FAT-only layout. `CYANO3DS/allow-fat-boot`
   keeps that layout for bring-up only.

### Two build-time fixes (applied by the CM6 source build)

- **`installd` keeps root for its dexopt child.** The build ships the
  dexopt-child-keeps-root patch (marker `cyano3ds-installd-dexopt-root`), so
  on an ext4 card the boot stage skips its root pre-dexopt and Android only
  optimises changed apps. On a FAT-only card the boot stage's pre-dexopt
  still applies. This is also what lets APKs opened in PackageInstaller
  install normally.
- **Dalvik's cache lives in `/data`, not `/cache`.** Stock Froyo exports
  `ANDROID_CACHE=/cache` and optimises every `/system` dex into
  `/cache/dalvik-cache` — a tmpfs here, so every boot would re-optimise all
  55 jars and apps into RAM (on the 128 MiB consoles the duplicate cache
  pushed `system_server` into a SIGBUS loop). The build sets
  `dalvik.vm.dexopt-data-only=1` in `default.prop` and rewrites the export
  to `/data`, matching the CM7 setup.

## Hardware HALs

The source build produces the three Froyo HALs this hardware needs.
`build-cm6-source.sh` runs `build-cm6-hals.sh` and
`install-system-hals.sh` after `droid`:

| Library | Source | What it does |
| --- | --- | --- |
| `/system/lib/hw/lights.ctr.so` | `device/nintendo/ctr/lights` (same `lights.c` as CM7) | `LIGHT_ID_BACKLIGHT` writes both `ctr-bottom/brightness` and `ctr-top/brightness`, so Settings → Display dims both panels |
| `/system/lib/hw/sensors.ctr.so` | `port/userland/device-cm6/ctr/sensors/sensors_nintendo3ds.c` | Froyo control/data HAL: MCU LIS331DLH accelerometer + I2C gyroscope, via the IIO attributes |
| `/system/lib/libcameraservice.so` | `port/userland/camera/CameraHardwareN3ds.cpp` + Froyo `CameraService.cpp` (RGB565 preview patch) | one camera through Froyo's `openCameraHardware()`; 320×240 RGB565 preview, 640×480 JPEG stills |

`device/nintendo/ctr/ctr.mk` also copies `media_profiles.xml` (without it
`CamcorderProfile` returns null and the Camera app's video mode
force-closes), a `handheld_core_hardware.xml` with no compass claim, and
the accelerometer/gyroscope feature files.

**Gyroscope:** `ctr_gyro.c` drives all models — ITG-3200/ITG-3270 on the
Old 3DS (I2C 2:0x68), ITG-1010 on the New 3DS XL (2:0x69/0x68) and L3GD20H
on the small New 3DS (2:0x6B). The driver probes all three addresses, so
the same kernel runs on every console; `/bin/gyrocal` stores the measured
zero-rate offset in `in_anglvel_*_calibbias`.

**For an already-built `system.img`** (no full source build),
`build-cm6-hals.sh` builds the same three libraries standalone against the
CM6 headers and toolchain, and this writes them into the image:

```bash
FLAVOR=cm6 bash port/scripts/install-system-hals.sh out/cm6/android/system.img
```

## Fixed in-tree: the landscape keyboard

This was a known issue and is fixed since v0.3.0-beta3; it is listed here
because the fix is easy to lose in a rebuild. Froyo treats an implicit
soft-keyboard request in fullscreen landscape as denied, so the IME never
started in Term or Contacts (the CM7 `build-ate.sh` patch only covers
CM7's AndroidTerm). `port/scripts/fix-cm6-ime-fullscreen.py` flips
`InputMethodService.onEvaluateFullscreenMode()`'s landscape return from
true to false in the prebuilt `framework.jar`, so implicit show requests
are accepted for every app. It patches a CM6 `system.img` in place and is
idempotent:

```bash
python3 port/scripts/fix-cm6-ime-fullscreen.py out/cm6/android/system.img
```

Verified in 3Beans: stock `Term.apk` opens LatinIME after the patch.

## Known issues

- The home screen shows a "Problem loading widget" toast: a stock widget's
  package is not in the trimmed tree.
- logcat reports `KeyCharacterMap: Can't open keycharmap file`; the
  `qwerty.kcm` install name does not match what Froyo's
  `BUILD_KEY_CHAR_MAP` expects.
- The microphone is silent.
- `dbus-daemon` restarts about every 5 s (no `/etc/dbus.conf`), which adds
  CPU load and console noise in the first minutes after boot.
- The 3Beans emulator does not model the cameras, the I2C gyroscope, the
  LCD backlight block or a moving accelerometer: the HALs load and the
  paths are exercised there, but sensor values, camera frames and actual
  brightness need a real console.
