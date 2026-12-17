# Scope and hard limits

This page lists the things Cyano3DS cannot do because of the hardware or
because of the Android version it runs — so they are not mistaken for bugs.
For what does work, see the status tables in [README.md](../README.md) and
[CM7.md](CM7.md#status).

## Supported consoles

- **CM7.2 (Android 2.3.7, API 10)** — New Nintendo 3DS, New 3DS XL and
  New 2DS XL only (`nintendo3ds_ktr.dtb`).
- **CM6 (Android 2.2, API 8)** — the Old 3DS and 2DS (128 MB RAM, two ARM11
  cores at 268 MHz, one brought up). Experimental. See [CM6.md](CM6.md).

## Hardware limits

- **No GPU driver.** The 3DS has a PICA200, but there is no Linux driver for
  it. Rendering is software (`libGLES_android` / PixelFlinger): the UI is
  usable, not fast. This is also one of the reasons later Android versions
  are out of reach (see *Android version ceiling* below).
- **One display.** Android's WindowManager and SurfaceFlinger assume a
  single screen, so Android uses the bottom screen and the top screen stays
  the kernel console. Dual-screen apps would need framework work that does
  not exist.
- **One CPU core for now.** The New 3DS has four ARM11 MPCore cores
  (ARMv6K, no NEON) at up to 804 MHz and the Old 3DS has two at 268 MHz, but
  the release kernel passes `maxcpus=1`, so only one core comes up on either
  model. Two independent bugs block multi-core boot; both are analysed in
  [CM7.md](CM7.md#cpu-cores-and-smp). Code must be `armeabi` (ARMv5) or
  `armv6`; `armeabi-v7a` will not run.
- **256 MiB RAM** on the New 3DS (128 MiB on the Old 3DS), shared with the
  kernel, framebuffer and DMA buffers.
- **No full-system suspend.** Closing the lid turns the screens off and
  idles the CPU. The deeper whole-system sleep (`ctr_deep_sleep=1`) does
  not wake up on hardware, so it is off by default.

## Wireless limits

- **Wi-Fi is 2.4 GHz only** (the AR6014G chip). Open and WPA/WPA2-Personal
  networks work; WPA3-only and enterprise (802.1X) networks do not.
- **No cellular radio.** The 3DS has none, and Cyano3DS does not simulate
  one: there is no dialer, no SMS/telephony service and no "mobile data"
  over Wi-Fi.
- **No Bluetooth or GPS.**

## Sensors

The accelerometer (ST LIS331DLH, behind the MCU) and the gyroscope on I2C
bus 2 (InvenSense ITG-3200/ITG-3270 on the Old 3DS, ITG-1010 on the New 3DS
XL, ST L3GD20H on the small New 3DS) are exposed to Android by the sensors
HAL (`sensors.nintendo3ds.so` on CM7, `sensors.ctr.so` on CM6), which polls
their IIO sysfs attributes. See [CM7.md](CM7.md#motion-sensors).

There is **no magnetometer**, so there is no compass or absolute-orientation
(rotation-vector) sensor. There is also no ambient-light sensor this kernel
can read, so "automatic brightness" is a time-of-day policy, not a light
loop — see [DISPLAY.md](DISPLAY.md#automatic-brightness-time-of-day-policy).

## Camera

The kernel driver (`ctr_cam.c`) is the real MT9V113 capture path. On CM7,
`build-cm7-source.sh` rebuilds CM7's `libcameraservice.so` with the real HAL
and bakes it into `system.img`, so a freshly installed card has a working
camera without any card file. The release zip does not contain the optional
`CYANO3DS/libcameraservice.so` card override, because it is only needed to
test a HAL without rebuilding the image. CM6 builds its Froyo HAL the same
way. Details: [CM7.md](CM7.md#camera).

## Android version ceiling

**Gingerbread (API 10) is the last Android release that can work here.**

- Android 4.0 (ICS) and later require an **ARMv7** CPU, a **hardware
  OpenGL ES 2.0** GPU (HWUI is the default renderer and `copybit` was
  removed) and **≥340 MB** RAM. The New 3DS is ARMv6K with no GPU driver
  and 256 MiB.
- Gingerbread is the last release that still runs on the software GLES 1.x
  stack and the old `/dev/log` logging ABI.

So the app compatibility ceiling is API 10 (API 8 on the CM6 image).

## Not an emulator, not a Horizon app

Cyano3DS chainloads a real Linux kernel, so it needs real hardware with
custom firmware installed. It is not a Horizon-hosted app and it cannot run
under an emulator such as Citra (which emulates Horizon, not a chainloaded
Linux kernel). The 3Beans emulator can run parts of the boot path for
bring-up, but it does not model the cameras, gyroscope, backlight PWM or
ARM9 timers, so those need real hardware.

## What is in this repository

This repository carries the port's own code: the kernel patches and
drivers, the device trees, the CM7 and CM6 device trees, the
initramfs/boot stage and the build scripts. The Linux kernel,
`firm_linux_loader`, `arm9linuxfw`, the AOSP and CyanogenMod sources it
builds against are fetched separately; see [BUILD.md](BUILD.md).
