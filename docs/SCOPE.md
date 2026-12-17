# Scope and hard limits

Cyano3DS runs CyanogenMod 7.2 (Android 2.3.7, API 10) on the **New Nintendo
3DS family** only. This file lists the things that are *not* going to change,
so they are not mistaken for bugs.

## Hardware

- **No GPU driver.** The 3DS has a PICA200, but there is no Linux driver for
  it. Rendering is software (`libGLES_android` / PixelFlinger), which is why
  the UI is usable but not fast. This is also why later Android releases are
  out of reach (see below).
- **One display.** Android's WindowManager and SurfaceFlinger assume a single
  screen, so Android uses the bottom screen and the top screen stays the kernel
  console. Dual-screen apps or a second Android display would need framework
  work that does not exist.
- **No full-system suspend.** Closing the lid turns the screens off and idles
  the CPU, but the whole-system sleep (`ctr_deep_sleep=1`) does not wake up,
  so it is off by default.
- **CPU.** Four ARM11 MPCore cores (ARMv6K, no NEON) at 804 MHz on the New
  3DS; the Old 3DS has two at 268 MHz. The released kernel brings up **one**
  core on both models (`maxcpus=1`); see [CM7.md](CM7.md#cpu-cores-and-smp)
  for the two independent problems that blocks and what enabling SMP takes.
  Code must be `armeabi` (ARMv5) or `armv6`; `armeabi-v7a` will not run.
- **RAM.** 256 MiB shared with the kernel, framebuffer and DMA buffers.

## Supported console

CyanogenMod 7.2 runs on the **New Nintendo 3DS / New 3DS XL / New 2DS XL**
(`nintendo3ds_ktr.dtb`). The Old 3DS and 2DS (128 MB, two ARM11 cores at
268 MHz, one online) only have the experimental CyanogenMod 6 build; see
[CM6.md](CM6.md).

## Wireless

- **Wi-Fi is 2.4 GHz only** (the AR6014G chip). Open and WPA/WPA2-Personal
  networks; WPA3-only and enterprise (802.1X) networks are not supported.
- **No cellular radio.** The 3DS has none, and Cyano3DS does not simulate one:
  there is no dialer, no SMS/telephony service and no "mobile data" over Wi-Fi.
- **No Bluetooth or GPS.**

## Motion sensors

The accelerometer (ST LIS331DLH behind the MCU) and the gyroscope on I2C bus 2
(InvenSense ITG-3200/ITG-3270 on the Old 3DS, ITG-1010 on the New 3DS XL, ST
L3GD20H on the small New 3DS) are exposed to Android by
`sensors.nintendo3ds.so` (CM7) / `sensors.ctr.so` (CM6), which poll their IIO
sysfs attributes. There is no magnetometer, so there is no compass or
absolute-orientation sensor.

## Camera

The kernel driver is the real MT9V113 capture path; `build-cm7-source.sh` bakes
the HAL into `system.img` and a freshly installed card gets it (CM6 builds the
Froyo HAL the same way). See [CM7.md](CM7.md#camera).

## Android version ceiling

**Gingerbread (API 10) is the last Android release that can work here.**

- Android 4.0 (ICS) and later require an **ARMv7** CPU, a **hardware OpenGL ES
  2.0** GPU (HWUI is the default renderer and `copybit` was removed) and
  **≥340 MB** RAM. The New 3DS is ARMv6K with no GPU driver and
  256 MiB.
- Gingerbread is the last release that still runs on the software GLES 1.x
  stack and the old `/dev/log` logging ABI.

So the app compatibility ceiling is API 10.

## Not a full-system emulator

Cyano3DS chainloads a real Linux kernel, so it needs real hardware with
custom firmware installed. It is not a Horizon-hosted app and it cannot run
under an emulator such as Citra (which emulates Horizon, not a chainloaded
Linux kernel).

## Scope of the repository

This repository carries the port's own code: the kernel patches and drivers,
the device tree, the CM7 and CM6 device trees, the initramfs/boot stage and
the build scripts. The Linux kernel, `firm_linux_loader`, `arm9linuxfw`, the
AOSP and CyanogenMod sources it builds against are fetched separately; see
[BUILD.md](BUILD.md).
