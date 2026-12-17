# Cyano3DS

CyanogenMod 7.2 (Android 2.3.7, API 10) running natively on the **New Nintendo
3DS / New 3DS XL / New 2DS XL**, and an experimental CyanogenMod 6 (Android
2.2) build for the Old 3DS ([docs/CM6.md](docs/CM6.md)).

Cyano3DS is not an emulator and not a Horizon app. `firm_linux_loader` starts a
linux-3ds kernel, and Android's own init, Dalvik, SurfaceFlinger and framework
run on top of it. The Android UI is on the bottom screen; the top screen is the
kernel console.

```
        CyanogenMod 7.2 userspace  (bionic · dalvik · surfaceflinger · software GLES)
        ───────────────────────────────────────────────────────────────────────
        linux-3ds kernel 5.11.22  +  ashmem  +  mainline binder  +  ctr_lcd_fb
        ───────────────────────────────────────────────────────────────────────
        firm_linux_loader.firm (ARM11)   ·   arm9linuxfw.bin (ARM9, SD + PXI)
        ───────────────────────────────────────────────────────────────────────
        fastboot3DS  →  boot9  →  Nintendo New 3DS hardware
```

It boots as a **FIRM payload** from the SD card (`Cyano3DS.firm`), launched
from fastboot3DS or Luma3DS; nothing on the NAND is written.

## Releases

| Version | Branch | What is in it |
| --- | --- | --- |
| v0.2.0 | `main` | CyanogenMod 7.2 for New 3DS and CyanogenMod 6 for Old 3DS; FAT card only |
| v0.3.0-beta1 | `patch` | the same two cards plus the ext4 partition installer, now required to boot Android |

Release zips are attached on the
[releases page](https://github.com/roastme/cyano3ds/releases); unzip one into
the root of the SD card.

## What works

| Area | Status |
| --- | --- |
| Boot | fastboot3DS → FIRM payload → Linux → CM7.2 → ADWLauncher + SystemUI on the bottom screen |
| Display | bottom screen 320x240 RGB565, rotated in the kernel (`ctr_lcd_fb`); software GLES (`libGLES_android`); backlight brightness through the lights HAL (Settings dims both panels together) |
| Input | resistive touchscreen (direct-touch evdev) and the full button set |
| Sensors | accelerometer (MCU/LIS331DLH) and the New 3DS gyroscope (ITG-1010 on the XL, L3GD20H on the small New 3DS) through `sensors.nintendo3ds.so` on CM7; automatic brightness is a time-of-day policy (there is no addressable ambient-light sensor — see [docs/DISPLAY.md](docs/DISPLAY.md#71-automatic-brightness-a-time-of-day-policy-not-a-light-sensor-loop)); CM6 has no sensors HAL installed in the image |
| Audio | CSND + TSC2117/AIC3010 codec through CM7's ALSA HAL (mono); microphone capture is unreliable |
| Storage | read-only `/system`; `/data` on an ext4 partition if the card was set up with the bundled installer, otherwise a RAM tar snapshot seeded from the card |
| Battery / RTC | MCU (`BAT0`/`ADP0`) |
| CPU | 804 MHz, all four cores (New 3DS) |
| Wi-Fi | AR6014G driver (pre-mainline staging AR6K) + Nintendo NWM firmware; WPA2 handshake works, DHCP link stability on hardware is unverified |
| Sleep | closing the lid suspends and Android wakelocks block it (screen off, CPU up); opening the lid resumes — proven on 3Beans, not on physical hardware |
| Camera | the MT9V113 driver probes all sensors, but the release zip does not bundle the camera HAL ([docs/CM7.md](docs/CM7.md#camera)) |

## Not working

- **No GPU driver.** Rendering is software only (`libGLES_android` /
  PixelFlinger).
- **One display.** Android uses the bottom screen; the top screen stays the
  kernel console.
- **No verified whole-system power-down.** Lid sleep suspends to RAM with the
  backlights off; the deeper PDN sleep (`ctr_deep_sleep=1`) does not wake up
  on hardware and stays opt-in.
- No Bluetooth, GPS or telephony.
- **No camera HAL in the release zip.** Without a separately built
  `CYANO3DS/libcameraservice.so` the preview is the white/grey Android stub;
  CM6's Camera app crashes on it ([docs/CM6.md](docs/CM6.md)).
- **Wi-Fi link stability is unverified on hardware.** The WPA2 handshake
  completes, but a hardware run lost the link ~2 s later before DHCP finished.
- **Microphone capture is unreliable** (~40 % rate, then silent after ~0.4 s
  in one hardware run).
- **CM6 gaps:** no lights HAL (brightness sliders do nothing), no sensors HAL,
  and no landscape IME (the keyboard does not open). See
  [docs/CM6.md](docs/CM6.md).

The hard limits of the platform are collected in
[docs/SCOPE.md](docs/SCOPE.md).

## Controls

| 3DS | Android |
| --- | --- |
| Touchscreen | Touch |
| D-pad | Navigation |
| A | Select / OK |
| B | Back |
| X / Y | `[` / `]` |
| START | Enter |
| SELECT | Tab |
| L | Menu |
| R | Search |
| ZL / ZR (New 3DS) | Volume down / up |
| HOME | Home |

## Installing

Build the card contents with `mksd.sh` (see below), copy them to the root of
the 3DS's SD card and boot `Cyano3DS.firm` from fastboot3DS (*Boot setup…* →
slot → pick the payload, or *Boot from file…*).  0.3.0 also needs the ext4
partition below; without it the top screen says so and powers off.

The full card layout, first-boot expectations and troubleshooting are in
[docs/INSTALL.md](docs/INSTALL.md). **Make a NAND backup first** and keep a
boot slot pointing at your normal `boot.firm`.

For a **persistent `/data`** (installed apps and settings survive a power cut),
which 0.3.0 requires to boot Android, copy the release's `installer/`
directory and its installer FIRM to the card root as well and boot that FIRM
once.  It asks how much space Android should get, asks A = install / B =
cancel before anything is written, and whether to check the release's
`SHA256SUMS`; only then does it shrink the FAT32 partition in place, add the
ext4 partition and install `/system` there.  Afterwards boot `Cyano3DS.firm`
as usual.  See
[docs/INSTALL.md](docs/INSTALL.md#required-the-ext4-partition).

## Card flags

Optional files read from `CYANO3DS/` on the card at boot (all are documented
where they are implemented):

| File | Values | Effect |
| --- | --- | --- |
| `brightness` | 0..255 | both panels' backlight, before Android starts |
| `brightness_top` | 0..255 | top/console panel only; wins over `brightness` |
| `auto_brightness` | `off`, `night=`, `day=`, `scale=`, `fixed=`, `dawn=`, `sunrise=`, `dusk=`, `nightfall=`, `tz=`, `hour=` | automatic-brightness time curve; see [docs/DISPLAY.md](docs/DISPLAY.md#71-automatic-brightness-a-time-of-day-policy-not-a-light-sensor-loop) |
| `screen-timeout` | milliseconds | Android screen-off timeout; see [docs/INSTALL.md](docs/INSTALL.md) |

## Building

The build runs on Linux (Ubuntu; WSL2 works too). It needs the ARM
cross-toolchains, a device-tree compiler, `qemu-user-static`, `cpio`, Python 3 and a JDK. Nothing
in the build needs root except installing those packages with `apt`.
`bash port/scripts/check-deps.sh <stage>` lists anything missing, with the
apt package name, before a stage starts.

Stages run in this order. Step 3 (CM7.2) takes hours on the first run and is
resumable. Steps 4 and 5 need its output.

```bash
# 1. kernel: install the 3DS port into a vanilla 5.11.22 tree and build
bash port/scripts/apply-linux3ds-delta.sh    # 3DS platform port (tracked patch)
bash port/scripts/apply-kernel-port.sh       # Cyano3DS overlay
bash port/scripts/build-kernel.sh            # -> out/zImage, out/nintendo3ds_ktr.dtb

# 2. FIRM payload + ARM9 firmware
bash port/scripts/build-loader.sh           # -> out/Cyano3DS.firm, out/arm9linuxfw.bin

# 3. userspace: CM7.2 in a rootless 12.04 chroot (see docs/BUILD.md step 4)
bash port/scripts/cm7-rootless.sh           # tools, bootstrap, chroot, sync
bash port/scripts/cm7-rootless.sh port build package   # -> out/android/{system,data}.img

# 4. initramfs (needs step 3's out/cm7-init/; ALLOW_NO_ANDROID=1 to skip it)
bash port/scripts/mkinitramfs.sh            # -> out/initramfs.cpio.gz

# 5. assemble the card staging (needs step 3's system.img and data.img)
bash port/scripts/mksd.sh --with-android    # -> out/sd/
```

See [docs/BUILD.md](docs/BUILD.md) for host setup, the CM7 source build and the
firmware the build needs.

### Firmware

Cyano3DS ships no Nintendo firmware. A build needs the four Wi-Fi blobs from
your own console's **NWM** system module; they are dumped with GodMode9 and
carved with `port/scripts/nwm-extract.py`. See [docs/BUILD.md](docs/BUILD.md)
and [docs/WIFI.md](docs/WIFI.md).

## AI disclosure

Cyano3DS is developed with the assistance of AI coding tools. AI-generated
code, patches and documentation are reviewed and tested by the human
maintainer before they are committed; the maintainer is responsible for
everything that ships.

## Credits and license

Kernel code (port/kernel/) is GPL-2.0; the rest of Cyano3DS is Apache License
2.0, except files that state another license. See [COPYING](COPYING),
[LICENSE](LICENSE) and [NOTICE](NOTICE).

It builds on:

- [linux-3ds](https://github.com/linux-3ds) — the kernel port, ARM11 FIRM
  loader and ARM9 SD/PXI firmware;
- [Android3DS / Octoblimp](https://github.com/Octoblimp/Android-Eclair-3DS) —
  an Android 2.0 port to the same hardware, whose AR6K Wi-Fi driver, SDIO
  host changes and touchscreen driver are reused here;
- CyanogenMod and the Android Open Source Project — the userspace.

Android is a trademark of Google LLC. Nintendo 3DS is a trademark of Nintendo.
This project is not affiliated with or endorsed by either.
