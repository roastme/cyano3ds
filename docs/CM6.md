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
   seed. The `port` stage runs `port/scripts/apply-cm6-device.sh` *before*
   `make`: it installs the device/product trees (`build.prop` and
   `default.prop` additions, `qwerty.kl`, the source-build stamp, the
   in-tree camera/lights/sensors HALs) and applies every source fix (su
   sdk, framework IME, init `/dev` mount, `init.rc`, installd, Wi-Fi,
   low-memory) to the freshly synced tree, asserting the `[3ds]` markers.
   Packaging (`build-cm6-source.sh`) is verify-only: it re-scans the source
   markers, packs the built tree unchanged, stages the built
   `init`/`init.rc`/`default.prop`, and runs the read-only
   `verify-system-img.py`. There is no post-build image patching — an image
   built before these source patches must be rebuilt from source. See
   *Build-time fixes* below. The same stages run in GitHub Actions
   (`.github/workflows/cm6.yml`, nightly + pushes + manual dispatch; see
   [BUILD.md](BUILD.md#ci-builds-github-actions)).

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
   ANDROID_FLAVOR=cm6 bash port/scripts/build-installer.sh /path/to/src out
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

### Build-time fixes (applied by `apply-cm6-device.sh`, before `make`)

Every fix is either a tracked device/product file or an idempotent source
patch from `port/scripts/PATCHES.md`; packaging never edits a built binary.

- **`su` asks Superuser.** `fix-su-sdk.py` patches `system/extras/su/activity.cpp`
  in the source tree (forcing the sdk parcel to 10 outside zygote), so the
  Superuser prompt works in a from-source build — no image patch needed.
- **The landscape keyboard opens.** `fix-cm6-ime.py` flips
  `InputMethodService.onEvaluateFullscreenMode()`'s landscape return to
  `false` in the framework source (see *Fixed in-tree: the landscape
  keyboard* below).
- **Android `init` leaves `/dev` alone.** `fix-cm-init-dev-mount.py` disables
  init's `mount("tmpfs", "/dev", ...)` in `system/core/init/init.c`: the
  port's initramfs already built `/dev`, and the old same-length binary
  patch of the packed `init` is gone.
- **`installd` keeps root for its dexopt child.** The build ships the
  dexopt-child-keeps-root patch (marker `cyano3ds-installd-dexopt-root`), so
  on an ext4 card the boot stage skips its root pre-dexopt and Android only
  optimises changed apps. On a FAT-only card the boot stage's pre-dexopt
  still applies. This is also what lets APKs opened in PackageInstaller
  install normally.
- **Dalvik's JIT is disabled.** `BoardConfig.mk` sets `WITH_JIT := false`
  before `make` (Froyo's `build/core/combo/TARGET_linux-arm.mk` otherwise
  enables the JIT by default and `Init.c` defaults to `kExecutionModeJit`),
  and the device product also sets `dalvik.vm.execution-mode=int:fast` in
  `build.prop` and `default.prop` so the interpreter is used even with a
  libdvm that was built with the compiler. `build-cm6-source.sh` and
  `verify-system-img.py` require the property, so an image built before this
  change is refused and must be rebuilt from source.
- **Dalvik's cache lives in `/data`, not `/cache`.** Stock Froyo exports
  `ANDROID_CACHE=/cache` and optimises every `/system` dex into
  `/cache/dalvik-cache` — a tmpfs here, so every boot would re-optimise all
  55 jars and apps into RAM. The device product sets
  `dalvik.vm.dexopt-data-only=1` in `default.prop`
  (`ADDITIONAL_DEFAULT_PROPERTIES`) and `fix-cm-init-rc.py` rewrites the
  export to `/data` in the source `init.rc`, matching the CM7 setup.

## Hardware HALs

The source build produces the three Froyo HALs this hardware needs, all as
product/device modules installed by `apply-cm6-device.sh` before `make`
(the camera via the `fix-cm6-camera.py` source patch to Froyo's
`libcameraservice`); packaging only verifies they are in the packed image:

| Library | Source | What it does |
| --- | --- | --- |
| `/system/lib/hw/lights.ctr.so` | `device/nintendo/ctr/lights` (same `lights.c` as CM7) | `LIGHT_ID_BACKLIGHT` writes both `ctr-bottom/brightness` and `ctr-top/brightness`, so Settings → Display dims both panels |
| `/system/lib/hw/sensors.ctr.so` | `port/userland/device-cm6/ctr/sensors/sensors_nintendo3ds.c` | Froyo control/data HAL: MCU LIS331DLH accelerometer + I2C gyroscope, via the IIO attributes |
| `/system/lib/libcameraservice.so` | `port/userland/camera/CameraHardwareN3ds.cpp` + Froyo `CameraService.cpp` (RGB565 preview patch) | one camera through Froyo's `openCameraHardware()`; 320×240 RGB565 preview, 640×480 JPEG stills |

`device/nintendo/ctr/ctr.mk` also copies `media_profiles.xml` (without it
`CamcorderProfile` returns null and the Camera app's video mode force-closes),
a `handheld_core_hardware.xml` with no compass claim, and the
accelerometer/gyroscope feature files. CM6 ships its own
`port/userland/device-cm6/ctr/media_profiles.xml` with one camera block and
three `ImageEncoding` tags: Froyo's `MediaProfiles.cpp` collects every
`<ImageEncoding>` tag in the file into one global vector and throws
`Unexpected Jpeg encoding quality levels 6` on CM7's two-camera profile
(2 cameras × 3 levels), while Froyo's `CameraService` here exposes one camera.
`mkinitramfs.sh` with `ANDROID_FLAVOR=cm6` installs that same CM6 file as the
initramfs `/etc/media_profiles.xml` (the one actually read at boot); the
shared `device/nintendo3ds/media_profiles.xml` stays the two-camera CM7 file.

**Gyroscope:** `ctr_gyro.c` drives all models — ITG-3200/ITG-3270 on the
Old 3DS (I2C 2:0x68), ITG-1010 on the New 3DS XL (2:0x69/0x68) and L3GD20H
on the small New 3DS (2:0x6B). The driver probes all three addresses, so
the same kernel runs on every console; `/bin/gyrocal` stores the measured
zero-rate offset in `in_anglvel_*_calibbias`.

The HALs are built by `make` from the patched source; `build-cm6-source.sh`
packs them unchanged and `verify-system-img.py` fails the package step if
any is missing. Rebuild from source (`apply-cm6-device.sh` on a freshly
synced tree) rather than editing an image.

## Stock apps and the boot animation

Because `ctr.mk` inherits `core.mk` rather than `generic.mk` (and adds only a
short product list on top of CM's `common.mk`), several apps compiled from the
manifest were never installed into `/system/app`.  ADWLauncher's
`res/xml/default_workspace.xml` binds `com.android.protips/.ProtipWidget`
as the home-screen appwidget and includes a `<search>` bar, so their absence
showed a "Problem loading widget" toast on first boot.  `ctr.mk` now installs
`Protips`, `QuickSearchBox`, `SoundRecorder` and `CertInstaller` in
`PRODUCT_PACKAGES`; `build-cm6-source.sh` and `verify-system-img.py` fail
closed if any of the four APKs is missing from the built image.

Other stock apps are deliberately left out: Google/proprietary apps (no
`CYANOGEN_WITH_GOOGLE`, no blobs in the manifest), `RomManager.apk` (no
proprietary blobs), `Gallery3D` (GL-heavy on software GLES — the lighter 2D
`Gallery` is kept even though ADW's default shortcut names Cooliris), and
hardware-less telephony/voice/Bluetooth/FM apps (`Mms`, `Stk`, `Bluetooth`,
`FM`, `VoiceDialer`, `Torch`, `TSCalibration`).

`mkinitramfs.sh` previously appended `debug.sf.nobootanimation=1` to
`/default.prop` for every flavor.  CM6's `/system/bin/bootanimation` reads
that property and exits, so the boot logo never appeared; CM7's binary checks
`persist.sys.nobootanimation` instead, which is why CM7 still showed an
animation.  For `ANDROID_FLAVOR=cm6` the property is now removed rather than
set.  With no `bootanimation.zip` in the image, the CM6 binary falls back to
its built-in `images/android-logo-mask.png` and `-shine.png` assets, so the
stock Android boot animation plays without needing a custom zip.

## Fixed in-tree: the landscape keyboard

Froyo treats an implicit soft-keyboard request in fullscreen landscape as
denied, so the IME never starts in Term or Contacts.
`port/scripts/fix-cm6-ime.py` (run by `apply-cm6-device.sh` before `make`,
like CM7's `fix-cm7-ime.py`) flips
`InputMethodService.onEvaluateFullscreenMode()`'s landscape return from
true to false in the framework source, so implicit show requests are
accepted for every app in a rebuilt image. Verified in 3Beans: stock
`Term.apk` opens LatinIME after the patch.

## Sleep, power and the screen

Froyo owns the screen timeout and the slide lock screen here. The default
timeout (60 s) and any value set in Settings are left alone; a timeout or a
short POWER press blanks both panels and shows the stock keyguard. POWER,
HOME, L and a lid open wake to it (touch does not wake, as on stock Android).
`qwerty.kl` maps the MCU POWER button with `WAKE`, so
`PhoneWindowManager` handles short press (sleep/wake) and long press (power
menu); the MCU hardware long-hold remains the emergency force-off.

`CYANO3DS/screen-timeout` (milliseconds, or `-1` for never) is an explicit
override written into `settings.db` before Android starts, or after
`bootCompleted` on a fresh first boot. With no card flag the saved/user value
is never overwritten. Charging does not block sleep:
`stay_on_while_plugged_in` is migrated to `0` once (marker
`/data/.cyano3ds_stayon_reset`); a user can enable stay-awake later and it is
kept on subsequent boots.

Before each real suspend the kernel calls `/bin/presuspend` through the lid
driver's `presuspend_hook` to flush logs and `/data` to the card (same 120 s
bound as the old lid hook, no wake lock). The lid sensor is armed with
`lid_enabled=1` about 15 s after `bootCompleted`. Android's power menu ends
in `/bin/pre-shutdown`, which flushes logs/data, syncs and powers off without
repeating the `ACTION_SHUTDOWN` broadcast or process-kill loop. Deep PDN sleep
is disabled and unsafe until the FCRAM self-refresh path exists; light
screen-off sleep is the default suspend mode (see docs/INSTALL.md).

## Known issues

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
