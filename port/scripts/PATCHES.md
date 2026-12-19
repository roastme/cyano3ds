# port/scripts patch registry

`port/scripts/` contains the build drivers plus a set of small, single-purpose
Python scripts that patch the kernel, firmware or CyanogenMod trees in place.
Each one takes the target tree (or image) as its first argument, is safe to
run more than once (idempotent), and prints what it changed.  The build
drivers call them from `apply-*.sh` / `build-*.sh`; the table below is the
index so a new script is never left undocumented.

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
| `add-ctr-sleep.py` | kernel tree | Lid suspend/resume and CPU hotplug hooks in `pm.c`/`platsmp.c` | — |
| `add-heartbeat.py` | kernel tree | Early ARM11 zImage-decompressor heartbeat band | — |
| `add-mcu-poweroff.py` | kernel tree | Power-button reboot notifier through the MCU power-off regulator | — |
| `add-vfat-android-volume-id.py` | kernel tree | `VFAT_IOCTL_GET_VOLUME_ID` ioctl for Gingerbread MediaProvider | — |
| `fix-binder-32bit.py` | kernel tree | Binder protocol-7 32-bit ABI for Android | — |
| `fix-buttons.py` | kernel tree | HID pad button → Android keycode DT mapping | `test_patch_idempotence.py` |
| `fix-cacheflush-pan.py` | kernel tree | Make `cacheflush(2)` work with software PAN | — |
| `fix-cgroup-sched-perm.py` | kernel tree | Let CAP_SYS_NICE migrate tasks in cgroup v1 | — |
| `fix-cpu-arch.py` | kernel tree | Report the ARM11 as ARMv6K, not ARMv7 | `test_patch_idempotence.py` |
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

## CyanogenMod scripts

| Script | Applied by | Purpose | Tests |
| --- | --- | --- | --- |
| `fix-cm6-audio.py` | `apply-cm6-device.sh` | Audio HAL routing for Froyo | — |
| `fix-cm6-ime-fullscreen.py` | `mksd.sh` | Let Froyo's IME accept implicit keyboard requests in landscape | — |
| `fix-cm6-installd-dexopt-root.py` | `apply-cm6-device.sh` | Keep the dexopt child as root | — |
| `fix-cm6-lowmem.py` | `apply-cm6-device.sh` | Cap cached background processes on 128 MB | `test_patch_idempotence.py` |
| `fix-cm6-oomadj.py` | `apply-cm6-device.sh` | Relay ActivityManager oom_adj to a root helper | `test_patch_idempotence.py` |
| `fix-cm6-packages-timestamp.py` | `apply-cm6-device.sh` | Keep PackageManager alive on packages.xml from another Android version (missing `ts=`) | `test_patch_idempotence.py` |
| `fix-cm7-ime.py` | `apply-cm7-device.sh` | Always use the inline IME | — |
| `fix-cm7-ime-fullscreen.py` | manual (prebuilt `system.img`) | Patch IME behaviour in an existing image | — |
| `fix-cm7-installd-dexopt-root.py` | `apply-cm7-device.sh` | Keep the dexopt child as root | — |
| `fix-cm7-theme-manager-gid.py` | `apply-cm7-device.sh` | Set the DRM theme permission gid | — |
| `fix-cm7-throttle.py` | `apply-cm7-device.sh` | Stop ThrottleService killing `system_server` | — |
| `fix-cm7-wifi.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | In-tree ath6kl WEXT Wi-Fi HAL | — |
| `fix-cm7-wpa-wext.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | `wpa_supplicant_6` WEXT compatibility | — |
| `fix-smp-armv6k.py` | `apply-cm6-device.sh`, `apply-cm7-device.sh` | ARMv6K SMP userspace: Thumb-1 TLS kuser helper, CP15 barriers/mterp | — |

## Image / packaging / investigation helpers

| Script | Used by | Purpose | Tests |
| --- | --- | --- | --- |
| `fix-platform-xml-gid.py` | `mksd.sh` | Rewrite `platform.xml` permission gid in an existing image | — |
| `fix-throttle-services.py` | `mksd.sh` | Patch `services.jar` in an existing image | — |
| `patch-framework-res.py` | manual (documented in `docs/DISPLAY.md`) | Toggle CM7 software auto-brightness in `framework-res.apk` | — |
| `blocked-gzip.py` | `build-installer.sh` | Multi-member gzip + index for parallel installer inflate | — |
| `nwm-extract.py` | manual (documented in `docs/BUILD.md`, `docs/WIFI.md`) | Carve Wi-Fi firmware from a dumped NWM code blob | — |
| `scan-kuser-tls.py` | manual (SMP workflow, `docs/CM7.md`) | Find leftover legacy kuser-TLS slot users in built libraries | — |

Related shell helpers outside this Python registry: `fix-installd.sh`,
`fix-su.sh`, `install-system-hals.sh`, `cleanup-cm7-tree.sh` and
`stage-svox.sh`.
