# CyanogenMod 9.1 (Android 4.0.4) on the Nintendo 3DS

The ICS port is merged into this tree (the `cm9` flavor). It is the same
hardware, kernel and card layout as CM7.2 (see `CM7.md`); what changes is the
Android version (API 15 instead of API 10), the device tree, and the fact that
there is no HWUI: when `USE_OPENGL_RENDERER` is not set, no HWUI is built at
all and `HardwareRenderer.isAvailable()` returns false, so every window falls
back to Skia and `libagl`. This is the configuration Replicant and GPU-less
ARMv6 devices (HTC Wildfire/Tattoo) shipped on 4.0.4.

## Source tree

An ext4 image mounted with `fuse2fs`, not a directory: ICS's tree needs POSIX
permissions and exec bits, which the card's filesystem cannot hold.

| thing | value |
| --- | --- |
| image | `~/cm9/cm9.img` (64 GiB sparse, ~44 GiB free inside) |
| mount point | `~/cm9/cm9-mnt` (`fuse2fs -o fakeroot`) |
| source root | `~/cm9/cm9-mnt/cm9-src` (also `/cm9` inside the build chroot) |
| manifest | `https://github.com/CyanogenMod/android.git -b ics` (256 projects) |
| vendor product config | `vendor/cm/config/{common,common_full_phone}.mk` (there is no `vendor/cyanogen/products`) |

## Device tree and product

`port/userland/device/nintendo3ds-4.0/` is a fork of the CM7 tree
`port/userland/device/nintendo3ds/`:

| file | note |
| --- | --- |
| `BoardConfig.mk` | `armv6-vfp` / `armeabi-v6l`+`armeabi`; no `USE_OPENGL_RENDERER`, no `BOARD_EGL_CFG`, no copybit; `BOARD_USES_GENERIC_AUDIO`; wpa_supplicant 0.8 WEXT; 384 MiB `/system`, 256 MiB `/data` |
| `cm_nintendo3ds.mk` | the CM product; inherits `vendor/cm/config/common_full_phone.mk`, **not** `gsm.mk` (no modem) |
| `cm.mk` | required shim: `build/envsetup.sh` sets `CM_BUILD=<device>` and `build/core/product_config.mk:189` then imports only `device/*/<device>/cm.mk`, bypassing `AndroidProducts.mk` |
| `device_nintendo3ds.mk` | packages: `libEGL`, `libGLESv1_CM`, `libGLESv2`, `libGLES_android`, `gralloc.default`, `sensors.nintendo3ds`, `wpa_supplicant`, `wpa_cli`; permission XMLs; no overlay dir (a missing overlay makes aapt fail) |
| `sensors/` | unchanged from CM7 — `sensors_poll_device_t` (HAL 1.0) is the same on API 15 |
| `init.nintendo3ds.rc`, `ueventd.nintendo3ds.rc` | 4.0-grammar reference/deltas; not installed, the port's initramfs owns `/dev` and the mounts |
| `system.prop` | 120 dpi, `ro.opengles.version=65536`, `dalvik.vm.heapsize=48m`, `heapgrowthlimit=32m`, `dexopt-data-only=1` |

Key graphics facts, verified against the synced tree: `libagl` lives at
`frameworks/base/opengl/libagl/Android.mk:53` (`libGLES_android`); the EGL
loader falls back to the `android` tag when `egl.cfg` is absent
(`frameworks/base/opengl/libs/EGL/Loader.cpp:135,143-144`), so the tree ships
no `egl.cfg`; and `SurfaceFlinger` is itself an ES1 client, so no GLES2
provider is needed.

## Building

```bash
bash port/scripts/cm9-rootless.sh tools bootstrap chroot   # once (12.04 proot chroot)
bash port/scripts/cm9-rootless.sh image                    # verify cm9.img is mounted rw
bash port/scripts/cm9-rootless.sh port                     # install the device tree
bash port/scripts/cm9-rootless.sh build                    # lunch + make droidcore
bash port/scripts/cm9-rootless.sh package                  # verify-only pack
```

`cm9-rootless.sh` is a fork of `cm7-rootless.sh`: separate `$LOCAL`
(`~/.cache/cm9-rootless`), so the CM7 chroot is untouched. It needs OpenJDK 6,
gcc 4.6, make 3.81 and Python 2.7 — the same host toolchain as CM7, plus
`lib32*-dev`, `libgl1-mesa-dev`, `libx11-dev`, `libsdl1.2-dev`, `mingw32`,
`antlr`, `xsltproc` (Android 4.0 host tools). On Precise `xsltproc` is its own
package (`libxml2-utils` does *not* provide it), and `antlr` installs as
`/usr/bin/runantlr`, so the chroot needs an `antlr` symlink.

`port/scripts/apply-cm9-device.sh` installs the tree, drops a stale `egl.cfg`,
removes the two `vendor/cm/proprietary` prebuilts this checkout does not ship
(`Term.apk` and its JNI lib — a missing `PRODUCT_COPY_FILES` source is a hard
build failure), patches `development/samples/FmRadioTransmitter`, and registers
`cm_nintendo3ds-userdebug` in `vendor/cm/vendorsetup.sh`.

Two build failures are fixed *in the tree*, not in the AOSP sources, because
`droidcore` stops on them and a `repo sync` would reintroduce them:

* `wpa_supplicant_8` links `$(BOARD_WPA_SUPPLICANT_PRIVATE_LIB)` but ICS defines
  none of the Android WExt hooks itself, so without
  `BOARD_WLAN_DEVICE := ath6kl` and
  `BOARD_WPA_SUPPLICANT_PRIVATE_LIB := lib_driver_cmd_ath6kl` the link fails on
  `wpa_driver_wext_combo_scan`, `wpa_driver_signal_poll` and
  `wpa_driver_wext_driver_cmd`. `hardware/atheros/wlan/ath6kl/
  wpa_supplicant_8_lib` has all three; its `Android.mk` is gated on those
  variables.
* `development/samples/FmRadioTransmitter` compiled against the API-15 SDK
  stubs (`android.hardware.fm`, `Context.RADIO_FM_TRANSMITTER_SERVICE`). CM9's
  FM API is `com.stericsson.hardware.fm` in `framework.jar`, and the service is
  registered under the literal `"fm_transmitter"`, so the sample needs
  `LOCAL_SDK_VERSION` dropped and the imports/lookup rewritten. The apply
  script does that in place and reports "already patched" on a rerun.

`port/scripts/check-deps.sh cm9` checks the host side before a stage: the image
is mounted, ~40 GiB free on the image filesystem, `python3` for the repo
launcher, `fakeroot`/`e2fsck` for packing.

## Packaging and boot

`port/scripts/build-cm9-source.sh` packs `out/android/system.img` (384 MiB
ext4) and `data.img` (256 MiB) from the AOSP output and stages
`out/cm9-init/{init,init.rc,default.prop,ueventd.rc}` with the 4.0 grammar:
yaffs2/apanic/LMK lines commented out, `ueventd`/`ril-daemon`/`dbus`/
`bluetoothd` dropped (the initramfs owns `/dev`), Wi-Fi services appended as
`class late_start`.

`ANDROID_FLAVOR=cm9 bash port/scripts/mkinitramfs.sh out` then packs the
initramfs with `data-cm9.tar` as the `/data` snapshot and the **ICS boot
classpath** (9 jars: `core`, `core-junit`, `bouncycastle`, `ext`, `framework`,
`android.policy`, `services`, `apache-xml`, `filterfw`) at the three places the
script hardcodes it — `app_process` refuses a VM whose BCP does not match the
framework jars. It also keeps the ICS-safe 48m/32m heaps instead of forcing the
CM7 64m/64m.

## Kernel

The CM7 kernel boots this image unchanged. Two deltas are in the tracked
defconfig:

* `CONFIG_KSM=y` — Android 4.x relies on page merging on low-RAM devices
  (not set in the shared `nintendo3ds_android_defconfig`, which is tuned
  for CM6/CM7; enable it when building a CM9 kernel);
* the built-in netfilter/ip_tables/NAT set `netd` needs for `iptables`
  (`NET` and `INET` must be set *in the defconfig*: `build-kernel.sh` enables
  them only after Kconfig has read the file, which otherwise silently drops the
  whole netfilter menu).

**No low-memory killer.** `drivers/staging/android/Kconfig` still defines
`CONFIG_ANDROID_LOW_MEMORY_KILLER` (an AOSP `android-base.config` remnant) but
`lowmemorykiller.c` was removed upstream in 5.3 and this tree never vendored
it. ICS 4.0 has no `lmkd`, so without the driver only the global OOM killer
protects the launcher on 217 MB. Vendoring
`drivers/staging/android/lowmemorykiller.c` (from an android-common branch) plus
one `obj-$(CONFIG_ANDROID_LOW_MEMORY_KILLER) +=` line is the fix; acceptance is
`/sys/module/lowmemorykiller/parameters/{minfree,adj}` existing and the killer
firing before global OOM.

## Not done (v1)

* Audio: CM9's `hardware/alsa_sound` HAL is msm8960-only, so the product builds
  the generic `audio.primary.default` stub. A real `audio_hw_device_t` over the
  existing ALSA PCM is P5.
* Wi-Fi: `wpa_supplicant` 0.8 and `dhcpcd` are packaged with the proven WEXT
  settings, but `libhardware_legacy`'s insmod path for the built-in ath6kl still
  needs the CM7 fix forwarded. P6.
* Camera: the CM7 `CameraHardwareN3ds` is the 2.3 `camera_device_t` API. P8,
  cuttable.
* LMK, as above.
* No HWUI, no ES2 apps, no video/YouTube, no camera preview (ES2 external
  texture), unchanged from the plan's "what will not work".

## Status

First `droidcore` attempt: see the session notes. `lunch
cm_nintendo3ds-userdebug` resolves correctly (`TARGET_PRODUCT=cm_nintendo3ds`,
`TARGET_ARCH_VARIANT=armv6-vfp`, `BOARD_SYSTEMIMAGE_PARTITION_SIZE=402653184`,
`$ANDROID_PRODUCT_OUT=/cm9/out/target/product/nintendo3ds`). Nothing has been
booted on hardware or in 3Beans yet.
