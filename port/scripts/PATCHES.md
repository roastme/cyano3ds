# port/scripts patch registry

`port/scripts/` contains the build drivers plus a set of small, single-purpose
Python scripts that patch the kernel, firmware or CyanogenMod trees in place.
Each one takes the target tree as its first argument, is safe to run more than
once (idempotent), refuses source it does not recognise, and prints what it
changed. The build drivers call them from `apply-*.sh` / `build-*.sh`; the
table below is the index so a new script is never left undocumented.

Two rules keep the Android builds honest:

* **Every Android fix is a source patch or a tracked device-tree/product
  file, applied before `make`.** The apply drivers
  (`apply-cm6-device.sh`, `apply-cm7-device.sh`) copy
  the device/product trees in, run these patchers in place, and assert the
  `[3ds]` markers landed — CI fails in seconds, not after a compile, when a
  fresh upstream sync moved an anchor.
* **Packaging is verify-only.** `build-cm6-source.sh` / `build-cm7-source.sh`
  and `mksd.sh` only copy/pack/verify: they run
  `scan-cm-source.py` before packing and the read-only
  `verify-system-img.py` after packing (and `mksd.sh` verifies before
  staging). They never modify a compiled binary, jar, APK, `build.prop`,
  `init.rc` or ext4 image. Post-build image patching is not supported:
  rebuild from source; `mksd.sh` refuses images without the source-build
  stamp/markers.

Run the registry check with:

```bash
python3 port/tests/test_patch_registry.py
python3 port/tests/test_patch_idempotence.py
```

## Kernel scripts (applied by `port/scripts/apply-kernel-port.sh`)

| Script | Target | Purpose | Tests |
| --- | --- | --- | --- |
| `add-ctr-cam.py` | kernel tree | MT9V113 camera driver wiring: Kconfig/Makefile, cam DT node, capture/CSI clocks | — |
| `add-ctr-cpufreq.py` | kernel tree | ARM11 CPU clock provider + cpufreq driver and DT cpuclk/twdclk nodes | `test_patch_idempotence.py` |
| `add-ctr-gyro.py` | kernel tree | Gyroscope driver (all models), Kconfig/Makefile and I2C DT nodes | `test_sensors.py` |
| `add-ctr-sleep.py` | kernel tree | Lid suspend/resume, CPU hotplug hooks in `pm.c`/`platsmp.c`, and idle `preempt_count` reset before a returning `cpu_die()` restarts `secondary_start_kernel()` | `test_patch_idempotence.py` |
| `add-heartbeat.py` | kernel tree | Early ARM11 zImage-decompressor heartbeat band | — |
| `add-mcu-poweroff.py` | kernel tree | Power-button reboot notifier through the MCU power-off regulator | — |
| `add-oops-summary.py` | kernel tree | Repeat the oops PC/LR/addr pair (`OOPS-SUM`) at the end of the scrolling dump and record the kernel fault address (`3ds-far`) in `__do_kernel_fault` (extracted from `apply-kernel-port.sh`) | `test_p1_kernel_drivers.py` |
| `add-phone-sleep.py` | kernel tree | Phone-like sleep: Android wakelock retry, MCU RTC alarm wake, wake-mappable charger/alarm IRQs and I2C deep-PDN LCD re-init helper (extracted from `apply-kernel-port.sh`) | `test_patch_idempotence.py` |
| `add-vfat-android-volume-id.py` | kernel tree | `VFAT_IOCTL_GET_VOLUME_ID` ioctl for Gingerbread MediaProvider | — |
| `fix-binder-32bit.py` | kernel tree | Binder protocol-7 32-bit ABI for Android | — |
| `fix-buttons.py` | kernel tree | HID pad button → Android keycode DT mapping | `test_patch_idempotence.py` |
| `fix-cacheflush-pan.py` | kernel tree | Make `cacheflush(2)` work with software PAN | — |
| `fix-cgroup-sched-perm.py` | kernel tree | Let CAP_SYS_NICE migrate tasks in cgroup v1 | — |
| `fix-cpu-arch.py` | kernel tree | Report the ARM11 as ARMv6K, not ARMv7 | `test_patch_idempotence.py` |
| `fix-ctr-time-cleanup.py` | kernel tree | Remove leftover `CTR_TIME` Kconfig/Makefile entries and `ctr_time.c` from trees an older apply left behind (extracted from `apply-kernel-port.sh`) | `test_p1_kernel_drivers.py` |
| `fix-i2c-ack.py` | kernel tree | Report missing I2C devices and recover the bus | `test_i2c.py` |
| `fix-mcu-battery.py` | kernel tree | Live MCU battery/charger attributes | — |
| `fix-mcu-home-button.py` | kernel tree | Split Home into its own `gpio-keys` device mapped to KEY_HOME | `test_patch_idempotence.py` |
| `fix-pxi-capture.py` | kernel tree | ARM11 PXI capture-buffer mapping | — |
| `fix-pxi-flush-on-timeout.py` | kernel tree | Flush PXI FIFOs and report I/O error on timeout | — |
| `fix-pxi-notify-always.py` | kernel tree | Always notify the peer on PXI transfers | — |
| `fix-pxi-notify-defer.py` | kernel tree | Defer PXI notify out of IRQ context | — |
| `fix-smp-hardware.py` | kernel tree | Hardware SMP stability: VFP11 EX save, CSD IPI recovery, re-kick CPU stop, match bottom VRAM mapping | — |
| `fix-smp-ipi-barriers.py` | kernel tree | DSBs on GIC IPI-send and CPU-interface-init paths | — |
| `fix-thread-size.py` | kernel tree | Android-sized kernel thread stack | — |
| `fix-tls-slot.py` | kernel tree | Drop the legacy kuser software-TLS slot mirror | — |
| `fix-tsc-snd.py` | kernel tree | Wire 3DS audio codec bring-up into the TSC driver | — |
| `fix-tsc-speaker-clock.py` | kernel tree | Enable the speaker clock bit before TSC probe | — |
| `fix-vectors-rw.py` | kernel tree | Keep the high-vectors page read-only (legacy TLS exception) | — |
| `fix-virtblk-loop-guard.py` | kernel tree | Bound virtio-blk request loop | — |
| `fix-wifi-octoblimp.py` | kernel tree | Install Octoblimp AR6K Wi-Fi driver + SDIO host changes | — |

## Firmware / loader scripts

| Script | Target | Purpose | Tests |
| --- | --- | --- | --- |
| `fix-arm9-capture.py` | arm9linuxfw tree | Wire ARM9 black-box capture into the firmware | — |
| `fix-arm9-pxi-timeout.py` | arm9linuxfw tree | Bound ARM9 PXI FIFO waits | `test_patch_idempotence.py` |
| `fix-arm9-sdcard-jobbound.py` | arm9linuxfw tree | Bound SD jobs per ARM9 call | — |
| `fix-arm9-sdmmc-timeout.py` | arm9linuxfw tree | Bound ARM9 SD/MMC busy-waits | — |
| `patch-firm-loader-clock.py` | firm_linux_loader | Restore the final 804 MHz upclock | `test_patch_idempotence.py` |
| `patch-firm-loader-old3ds.py` | firm_linux_loader | Build the Old 3DS/CTR loader variant | — |
| `patch-firm-loader-smp-eoi.py` | firm_linux_loader | EOI CPU1's boot-ROM SGI for SMP | `test_patch_idempotence.py` |

## CyanogenMod source scripts

Applied to the freshly synced source tree by the `apply-cm*-device.sh`
driver, before `make`. Config lives in the tracked device trees / product
files these drivers install (`system.prop`, `ADDITIONAL_DEFAULT_PROPERTIES`,
`PRODUCT_COPY_FILES`), so the built `root/` is already correct.

| Script | Applied by | Purpose | Tests |
| --- | --- | --- | --- |
| `fix-cm-init-dev-mount.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | Disable Android init's `mount("tmpfs", "/dev", ...)`: the port's initramfs already owns `/dev` | `test_patch_idempotence.py` |
| `fix-cm-init-rc.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | Apply the 3DS `init.rc` deltas (`ANDROID_CACHE=/data`, storage mounts and apanic/LMK writes commented out, unusable services dropped, `panic_on_oops=0` and `panic=0` panic hardening, 3DS on init/boot/post-fs + Wi-Fi additions; on CM7 the stock adbd service/triggers are commented out and replaced by a disabled-by-default TCP-only `[3ds] Wireless ADB` `service adbd /sbin/adbd` running as root, started on `service.adb.tcp.port=5555` and stopped on `0`/`-1`) to the source `init.rc` for cm6/cm7 | `test_patch_idempotence.py` `test_wireless_adb.py` |
| `fix-cm-adbd.py` | `apply-cm7-device.sh` | Make CM7 adbd TCP-only and fail-closed: drop the device-side 5037 smart-socket listener, strictly parse `service.adb.tcp.port` with `strtol()` (no USB or default-port fallback), stay root, and publish `sys.adb.tcp.ready` only once the TCP listener is bound (`system/core/adb/adb.c`, `system/core/adb/transport_local.c`) | `test_wireless_adb.py` |
| `fix-cm-brightness.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | Set `sys.cyano3ds.brightness_user=1` in `PowerManagerService.setBacklightBrightness()` so a user brightness change disarms the lights HAL's one-shot boot brightness handoff (preserves top/bottom brightness across reboot without CM7's boot-time `screen_brightness` raising it) | `test_brightness_persistence.py` |
| `fix-cm-display.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | Per-package display orientation override (`persist.cyano3ds.rotmap`) in `WindowManagerService` (plus Froyo's `PhoneWindowManager` reverse-portrait and reverse-landscape rotations), fixing legacy games such as Sonic Unleashed v3.1.2 that render 180 degrees inverted on the 3DS natural-landscape panel | `test_cm_display.py` |
| `fix-cm-sleep.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | Route the 3DS shell `EV_SW/SW_LID` through Android's normal sleep/wake (lid close -> `goToSleep` + keyguard, lid open -> keyguard wake; no slider rotation/keyboard side effects), run `/bin/pre-shutdown` log/data flush from the power menu before `Power.shutdown()`, and restore legacy short-press clean power-off via `cyano3ds_power_key` (default `shutdown`; `android` keeps Android's power button); cache `cyano3ds_power_mode`/`cyano3ds_power_key` via a `ContentObserver` and re-enable keyguard on switching to Android mode (CM6 Froyo + CM7 Gingerbread) | `test_android_sleep_patches.py` |
| `fix-cm6-audio.py` | `apply-cm6-device.sh` | Audio HAL routing for Froyo | — |
| `fix-cm6-boot-completed.py` | `apply-cm6-device.sh` | Set `sys.boot_completed=1` in Froyo's `ActivityManagerService.finishBooting()` (before `ACTION_BOOT_COMPLETED`), matching CM7 so the shared `init.rc` `media_mounted` oneshot triggers the external media scan only once AMS is ready | `test_patch_idempotence.py` |
| `fix-cm6-camera.py` | `apply-cm6-device.sh` | Build the real camera HAL (`CameraHardwareN3ds` + RGB565 `CameraService`) into Froyo's `libcameraservice` in-tree | `test_patch_idempotence.py` |
| `fix-cm6-ime.py` | `apply-cm6-device.sh` | Always use the inline IME (framework source; landscape fullscreen-extract eats keystrokes) | `test_patch_idempotence.py` |
| `fix-cm-installd-dexopt-root.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | Keep the dexopt child as root | — |
| `fix-cm6-lowmem.py` | `apply-cm6-device.sh` | Cap cached background processes on 128 MB | `test_patch_idempotence.py` |
| `fix-cm6-oomadj.py` | `apply-cm6-device.sh` | Relay ActivityManager oom_adj to a root helper | `test_patch_idempotence.py` |
| `fix-cm6-packages-timestamp.py` | `apply-cm6-device.sh` | Keep PackageManager alive on packages.xml from another Android version (missing `ts=`) | `test_patch_idempotence.py` |
| `fix-cm7-camera.py` | `apply-cm7-device.sh` | Build the real camera HAL (`CameraHardwareN3ds` + RGB565 `CameraService`) into Gingerbread's `libcameraservice` in-tree | `test_patch_idempotence.py` |
| `fix-cm7-ime.py` | `apply-cm7-device.sh` | Always use the inline IME | — |
| `fix-cm7-settings.py` | `apply-cm7-device.sh` | Add the Cyano3DS settings screen (`Cyano3DS.java`, preference XML/strings, main Settings entry and manifest activity) backed by `Settings.System` `cyano3ds_*` keys, including `cyano3ds_power_key` (legacy power-off vs Android power button) and per-mode `cyano3ds_lid_sleep_legacy`/`cyano3ds_lid_sleep_android` keys, plus a Wireless ADB screen (`WirelessAdbSettings.java`, linked from the Cyano3DS screen) that toggles TCP adbd on port 5555 via `service.adb.tcp.port` and reports the bound listener via `sys.adb.tcp.ready` | `test_cm7_settings.py` `test_wireless_adb.py` |
| `fix-cm7-theme-manager-gid.py` | `apply-cm7-device.sh` | Set the DRM theme permission gid | — |
| `fix-cm7-throttle.py` | `apply-cm7-device.sh` | Stop ThrottleService killing `system_server` | — |
| `fix-cm7-wifi.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | In-tree ath6kl WEXT Wi-Fi HAL | — |
| `fix-cm7-wpa-wext.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | `wpa_supplicant_6` WEXT compatibility | — |
| `fix-smp-armv6k.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | ARMv6K SMP userspace: Thumb-1 TLS kuser helper, CP15 barriers/mterp | — |
| `fix-su-sdk.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | Force `su`'s sdk parcel to 10 outside zygote (Superuser prompt) in `system/extras/su/activity.cpp`; recognises the manual CM6 edit | `test_patch_idempotence.py` |

## Packaging / verification / investigation helpers

These never modify the tree or an image's contents. `scan-cm-source.py`
(read-only marker scan; `--tar OUT.tar` also writes a tar of the scanned
tree) runs right after the apply stage in CI and again before packing;
`verify-system-img.py` (read-only `debugfs`, fails closed) runs after
packing and again in `mksd.sh` before staging.

| Script | Used by | Purpose | Tests |
| --- | --- | --- | --- |
| `scan-cm-source.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh`, `build-cm6-source.sh`, `build-cm7-source.sh` | Assert every expected `[3ds]` source marker for cm6/cm7 is present; exit non-zero on any missing marker (also called by `.github/workflows/cm6.yml`/`cm7.yml` right after the port stage) | `test_patch_idempotence.py` `test_workflows.py` |
| `verify-system-img.py` | `build-cm6-source.sh`, `build-cm7-source.sh`, `mksd.sh` | Read-only release gate on a packed `system.img`: source-build stamp, `su` mode/owner, installd marker, platform gid, HALs/feature files/media profiles | `test_p0_failclosed.py` |
| `blocked-gzip.py` | `build-installer.sh` | Multi-member gzip + index for parallel installer inflate | — |
| `nwm-extract.py` | manual (documented in `docs/BUILD.md`, `docs/WIFI.md`) | Carve Wi-Fi firmware from a dumped NWM code blob | — |
| `scan-kuser-tls.py` | manual (SMP workflow, `docs/CM7.md`) | Find leftover legacy kuser-TLS slot users in built libraries | — |

Related shell helpers outside this Python registry: `cleanup-cm7-tree.sh`
and `stage-svox.sh`.
