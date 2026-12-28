# Cyano3DS

Cyano3DS runs old Android natively on a Nintendo 3DS — not in an emulator,
and not as a Horizon (3DS homebrew) app. A small FIRM payload boots a real
Linux kernel from the SD card, and Android's own `init`, Dalvik, SurfaceFlinger
and framework run on top of it. The Android UI is on the **bottom screen**; the
top screen shows the Linux kernel console.

| Console | Image | Android | Status |
| --- | --- | --- | --- |
| New 3DS / New 3DS XL / New 2DS XL | CyanogenMod 7.2 | 2.3.7 (API 10) | the main build |
| Old 3DS / 2DS | CyanogenMod 6 | 2.2 (API 8) | experimental |

On a New 3DS you can also boot the CM6 image, but it runs as an Old 3DS
there. Use CM7.2 on New consoles. See [docs/CM6.md](docs/CM6.md).

## How it boots

```
CyanogenMod userspace (init · Dalvik · SurfaceFlinger · software GLES)
─────────────────────────────────────────────────────────────────────
linux-3ds kernel 5.11.22 + ashmem + binder + 3DS drivers (ctr_*)
─────────────────────────────────────────────────────────────────────
firm_linux_loader.firm (ARM11) · arm9linuxfw.bin (ARM9: SD card + PXI)
─────────────────────────────────────────────────────────────────────
fastboot3DS / Luma3DS → boot9 → Nintendo 3DS hardware
```

Nothing is written to the NAND. Everything loads from the SD card.

## Documentation map

| I want to… | Read |
| --- | --- |
| install a release on my card | [docs/INSTALL.md](docs/INSTALL.md) |
| build from source | [docs/BUILD.md](docs/BUILD.md) |
| know what will not work, and why | [docs/SCOPE.md](docs/SCOPE.md) |
| understand the CM7.2 build (HALs, sensors, camera, SMP) | [docs/CM7.md](docs/CM7.md) |
| understand the Old 3DS / CM6 build | [docs/CM6.md](docs/CM6.md) |
| understand the display, backlight and brightness | [docs/DISPLAY.md](docs/DISPLAY.md) |
| understand Wi-Fi, or dump the firmware blobs it needs | [docs/WIFI.md](docs/WIFI.md) |

## Releases

| Version | Branch | Contents |
| --- | --- | --- |
| v0.2.0 | `main` | CM7.2 for New 3DS and CM6 for Old 3DS; FAT card only |
| v0.3.0-beta5 | `patch` | the same two images, plus the ext4 partition installer (required to boot Android) |

Download a release zip from the
[releases page](https://github.com/roastme/cyano3ds/releases) and unzip it
into the root of the SD card.

## What works

| Area | Status |
| --- | --- |
| Boot | fastboot3DS → FIRM payload → Linux → CM7.2 → ADWLauncher + SystemUI on the bottom screen |
| Display | bottom screen 320×240 RGB565, rotated in the kernel (`ctr_lcd_fb`); software GLES (`libGLES_android`); the Settings brightness slider dims both panels (lights HAL) |
| Input | resistive touchscreen (direct-touch evdev) and the full button set (see *Controls*) |
| Sensors | accelerometer (MCU/LIS331DLH) and gyroscope (ITG-1010 on the New 3DS XL, L3GD20H on the small New 3DS, ITG-3200/3270 on the Old 3DS) via `sensors.nintendo3ds.so` on CM7 and `sensors.ctr.so` on CM6. There is no magnetometer and no usable ambient-light sensor — see [docs/DISPLAY.md](docs/DISPLAY.md#automatic-brightness-time-of-day-policy) |
| Audio | CSND + TSC2117/AIC3010 codec through CM7's ALSA HAL (mono playback). Microphone capture is unreliable |
| Storage | `/system` is read-only. Since 0.3.0, `/data` lives on an ext4 partition created by the bundled installer, so apps and settings survive a power cut. The old FAT-only layout (RAM `/data`, restored from a tar snapshot) exists for bring-up only |
| Battery / RTC | MCU (`BAT0`/`ADP0`) |
| CPU | 804 MHz, **one core** on the New 3DS in the shipped release build (`maxcpus=1` in the release boot args). Multi-core (4 on New 3DS, 2 on Old 3DS) is implemented in this tree — loader SGI-EOI fix, TPIDRURO-only kernel TLS, hardware-TLS CM7/CM6 rebuild flags — and awaits its build + hardware verification; see [docs/CM7.md](docs/CM7.md#cpu-cores-and-smp) |
| Wi-Fi | AR6014G driver (pre-mainline staging AR6K) + Nintendo NWM firmware. WPA2 association and DHCP work; long-term link stability on hardware is unverified |
| Sleep | **Legacy 3DS** mode is the default (`cyano3ds_power_mode=legacy`, overridable with `CYANO3DS/power-mode` or Settings → Cyano3DS): short POWER is a clean shutdown (`/bin/powerkey`), kernel-direct lid-close sleep is on by default (`sleep_on_close=1`, no lock screen, instant wake, unless disabled via `CYANO3DS/lid-sleep=0` or Settings), and the screen stays on (`-1` unless `CYANO3DS/screen-timeout` is set). **Android** mode is opt-in: Android owns POWER (short press sleeps/wakes to the stock lock screen, long press opens the power menu), automatic screen timeout, the stock lock screen, and opt-in `SW_LID` lid sleep; opening the lid wakes it, touch does not. A held wakelock keeps the CPU up while the panels stay dark. Light screen-off sleep is the only safe suspend mode; deep PDN sleep is disabled (no FCRAM self-refresh) and corrupts RAM |
| Camera | the MT9V113 kernel driver plus a real HAL. A source-built CM7 image builds the HAL in-tree as part of the product, so a freshly installed card has a working camera; the optional `CYANO3DS/libcameraservice.so` card file is a test override only and is not in the release zip (it is not needed). See [docs/CM7.md](docs/CM7.md#camera) |

## What does not work

- **No GPU driver.** Rendering is software only (`libGLES_android` /
  PixelFlinger), so the UI is usable but not fast.
- **One Android display.** Android uses the bottom screen; the top screen
  stays the kernel console.
- **Deep PDN sleep is not hardware-validated and is off by default.**
  Light screen-off sleep is the default suspend state. Deep PDN sleep
  (`ctr_deep_sleep=1`) corrupts RAM on hardware because it does not put FCRAM
  into self-refresh (see `PDN_FCRAM_CNT`) and wakes immediately on the MCU
  line; 3Beans cannot model that power behaviour.
- **Microphone capture is unreliable** (about 40 % of the expected rate, then
  silent after ~0.4 s).
- **Wi-Fi link stability is unverified on hardware.** The WPA2 handshake
  completes, but the link can drop ~2 s later, before DHCP finishes.
- No Bluetooth, GPS or telephony.
- **CM6 known issues:** silent microphone, a `KeyCharacterMap` log error,
  and `dbus-daemon` restarting about every 5 s.
  See [docs/CM6.md](docs/CM6.md#known-issues).

The platform limits behind most of this are collected in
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

Power & sleep mode defaults to **Legacy 3DS** (`cyano3ds_power_mode=legacy`,
overridable with `CYANO3DS/power-mode`): `/bin/powerkey` grabs `KEY_POWER` for
short-press clean shutdown (`/bin/shutdown`), closing the lid uses kernel-direct
`sleep_on_close=1` (no lock screen, instant wake, on by default unless disabled
via `CYANO3DS/lid-sleep=0` or Settings), and the screen stays on (`-1` unless
`CYANO3DS/screen-timeout` is set). Switching to **Android** mode stops
`powerkey` before Android starts and hands `KEY_POWER`, screen timeout, the
stock lock screen, and opt-in `SW_LID` lid sleep back to Android (short POWER
press sleeps/wakes to the lock screen, long press opens the power menu);
when enabled, opening the lid wakes it. Touch does not wake (stock behaviour).
See [docs/INSTALL.md](docs/INSTALL.md#8-sleep-screen-timeout-and-diagnostics).

## Installing

**Make a NAND backup first**, and keep a boot slot pointing at your normal
`boot.firm` so you can always get back.

1. Build the card contents with `mksd.sh` (see *Building* below), copy them
   to the root of the SD card, and boot `Cyano3DS.firm` from fastboot3DS.
2. Since 0.3.0, booting Android also requires the ext4 partition described
   above. Boot the release's installer FIRM once to create it: it asks how
   much space Android should get, asks **A = install / B = cancel** before
   writing anything, then shrinks the FAT32 partition in place, adds the
   ext4 partition and installs `/system` there. Without the partition the
   top screen tells you to run the installer and powers off.

Card layout, first-boot behaviour and troubleshooting are in
[docs/INSTALL.md](docs/INSTALL.md).

## Settings screen and card flags

On CM7, stock **Settings → Cyano3DS** is the normal way to set brightness,
screen timeout, animation scale, JIT, console log level, diagnostics, selftest,
touch calibration / input test one-shots, and sleep/power behaviour (lid sleep,
suspend mode). It writes `Settings.System` `cyano3ds_*` keys to `settings.db`;
changes are read by init and **applied on the next restart**. Automatic
screen-off/lock (`screen_off_timeout=-1`) and lid sleep are opt-in; light
screen-off sleep is the only safe suspend mode (deep PDN stays disabled).

Optional files read from `CYANO3DS/` on the card at boot remain bring-up,
diagnostic and rescue overrides: a card flag wins over the corresponding
Cyano3DS setting, then the built-in default.

| File | Values | Effect |
| --- | --- | --- |
| `brightness` | 0–255 | both panels' backlight, before Android starts |
| `brightness_top` | 0–255 | top/console panel only; wins over `brightness` |
| `auto_brightness` | `off`, `night=`, `day=`, `scale=`, `fixed=`, `dawn=`, `sunrise=`, `dusk=`, `nightfall=`, `tz=`, `hour=` | time-of-day automatic-brightness curve; see [docs/DISPLAY.md](docs/DISPLAY.md#automatic-brightness-time-of-day-policy) |
| `screen-timeout` | milliseconds, `-1` = never | Optional override of Android's screen-off timeout; with no card flag the Cyano3DS default is `-1` (never auto-sleep/lock), or the value chosen in Settings → Cyano3DS. See [docs/INSTALL.md](docs/INSTALL.md#8-sleep-screen-timeout-and-diagnostics) |
| `power-mode` | `legacy` or `android` | Override `Settings.System cyano3ds_power_mode` (`legacy` default: `powerkey` shutdown, kernel `sleep_on_close=1`, no lock screen, screen stays on; `android`: stock phone-like power menu, timeout, lock screen, opt-in `SW_LID` lid sleep) |
| `lid-sleep` | empty, `0`/`off`/`false`, or any other value | Opt in/out of sleep on lid close (on by default in `legacy` mode via `sleep_on_close`; off by default in `android` mode via `lid_enabled`) |

## Building

The build runs on Linux (Ubuntu; WSL2 works too). It needs the ARM
cross-toolchains, a device-tree compiler, `qemu-user-static`, `cpio`,
Python 3 and a JDK. Nothing needs root except installing those packages with
`apt`. Run `bash port/scripts/check-deps.sh <stage>` to list anything
missing (with the apt package name) before a stage starts.

Run the stages in this order. Step 3 (CM7.2) takes hours and is resumable;
steps 4 and 5 need its output. The Wi-Fi firmware blobs (step 4 in
[docs/BUILD.md](docs/BUILD.md)) must be in place before the initramfs stage
or it refuses to build.

```bash
# 1. kernel: install the 3DS port into a vanilla 5.11.22 tree and build
KDIR=~/linux-5.11.22
bash port/scripts/apply-linux3ds-delta.sh "$KDIR"  # 3DS platform port (tracked patch)
bash port/scripts/apply-kernel-port.sh "$KDIR"     # Cyano3DS overlay
bash port/scripts/build-kernel.sh "$KDIR"          # -> out/zImage, out/nintendo3ds_ktr.dtb

# 2. FIRM payload + ARM9 firmware
bash port/scripts/build-loader.sh            # -> out/Cyano3DS.firm, out/arm9linuxfw.bin

# 3. userspace: CM7.2 in a rootless 12.04 chroot (see docs/BUILD.md step 5)
bash port/scripts/cm7-rootless.sh            # tools, bootstrap, chroot, sync
bash port/scripts/cm7-rootless.sh port build package   # -> out/android/{system,data}.img

# 4. initramfs (needs step 3's out/cm7-init/; ALLOW_NO_ANDROID=1 to skip it)
bash port/scripts/mkinitramfs.sh             # -> out/initramfs.cpio.gz

# 5. assemble the card staging (needs step 3's system.img and data.img)
bash port/scripts/mksd.sh --with-android     # -> out/sd/
```

Every Android fix is applied to the source tree before `make`
(`apply-cm*-device.sh` during the `port` stage); packaging and `mksd.sh`
only pack and verify read-only, and refuse prebuilt/unverified images.

GitHub Actions is the standard frequent build path for CM6/CM7: nightly,
on pushes to `main`/`patch` (paths `port/**`, `.github/workflows/**`), and
on manual dispatch (`gh workflow run cm7.yml --ref main` /
`gh workflow run cm6.yml --ref main`). Each workflow splits into a build
job (fresh sync → port → fail-fast `scan-cm-source.py` marker check →
compile; artifact `cm{6,7}-build-<github.sha>-<run_number>`, 7 days) and a
package job (verify-only packaging + read-only `verify-system-img.py`,
uploading `android/{system.img,data.img}`, the `cm*-init/` boot stage,
`verification.log` and `SHA256SUMS` as
`cm{6,7}-package-<github.sha>-<run_number>`, 14 days). A full card still
needs the kernel/loader/firmware and initramfs steps above. See
[docs/BUILD.md](docs/BUILD.md#ci-builds-github-actions).

A separate **Boot smoke (3Beans)** workflow boots CI-built canary cards headless
in a pinned 3Beans emulator with a synthetic boot-ROM rig (no Nintendo boot ROM
blobs) and asserts real Android boot evidence for both CM7 and CM6; see
[docs/BOOT-SMOKE.md](docs/BOOT-SMOKE.md).

See [docs/BUILD.md](docs/BUILD.md) for host setup, the CM7 source build and
the firmware the build needs.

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

Kernel code (`port/kernel/`) is GPL-2.0; the rest of Cyano3DS is Apache
License 2.0, except files that state another license. See [COPYING](COPYING),
[LICENSE](LICENSE) and [NOTICE](NOTICE).

It builds on:

- [linux-3ds](https://github.com/linux-3ds) — the kernel port, ARM11 FIRM
  loader and ARM9 SD/PXI firmware;
- [Android3DS / Octoblimp](https://github.com/Octoblimp/Android-Eclair-3DS) —
  an Android 2.0 port to the same hardware, whose AR6K Wi-Fi driver, SDIO
  host changes and touchscreen driver are reused here;
- CyanogenMod and the Android Open Source Project — the userspace.

Android is a trademark of Google LLC. Nintendo 3DS is a trademark of
Nintendo. This project is not affiliated with or endorsed by either.
