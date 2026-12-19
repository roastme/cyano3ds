# BoardConfig.mk - CyanogenMod 7.2 (Android 2.3.7, API 10) on the Nintendo 3DS
#
# Built from source.  The result must match the existing working
# userspace: API 10, 32-bit binder (protocol 7), software GLES1
# (libGLES_android) on the generic fbdev gralloc (gralloc.default), driving the
# kernel's ctr_lcd_fb, which exposes the bottom panel as a normal landscape
# 320x240 RGB565 fbdev (fb1).  The kernel and FIRM do not change.
#
# Things that make this board unlike a 2011 phone:
#   * the kernel is NOT built by the Android build system (no boot.img): the
#     linux-3ds zImage + DTB + initramfs are loaded by firm_linux_loader from
#     the SD card, and the port's own initramfs mounts /system and /data from
#     ext4 image files and then execs Android's init;
#   * no GPU driver  -> software GLES1 only, no Adreno/Qcom blobs;
#   * no modem, Bluetooth or GPS (Wi-Fi, camera, audio and the
#     accelerometer/gyroscope are supported by the port's HALs).
#
# Cross-checked against the 3DS CPU: ARM11 MPCore = ARMv6K + VFPv2, which is
# CM7's `armv6-vfp` build variant (and the ABI CM7's ARMv6 devices such as
# cooper use: armeabi-v6l / armeabi).

LOCAL_PATH := $(call my-dir)

TARGET_ARCH            := arm
TARGET_ARCH_VARIANT    := armv6-vfp
# The CPU is an ARM11 MPCore = ARMv6K, not the plain ARMv6J (arm1136jf-s)
# that the armv6-vfp combo defaults to.  -mcpu=mpcore emits .arch armv6k,
# which is what lets the assembler accept the hardware TLS register access
# (mrc p15, 0, r0, c13, c0, 3) and the ARMv6 CP15 memory barriers.
TARGET_ARCH_VARIANT_CPU := mpcore
TARGET_CPU_ABI         := armeabi-v6l
TARGET_CPU_ABI2        := armeabi

# --- SMP / hardware TLS (all cores) -----------------------------------------
# The ARM11 MPCore has a real TLS register (TPIDRURO, ARMv6K).  The armv6-vfp
# combo file does not set ARCH_ARM_HAVE_TLS_REGISTER, so bionic fell back to
# reading the thread pointer from the single shared kuser slot at
# 0xffff0ff0 - correct only on one core.  BoardConfig.mk is read before
# combo/select.mk, so setting it here is enough for libc/linker/libdl to use
# `mrc p15, 0, rX, c13, c0, 3` (see docs/CM7.md "CPU cores and SMP", and
# port/scripts/scan-kuser-tls.py for checking a built tree).  TARGET_CPU_SMP
# stops libcutils/libdvm defining ANDROID_SMP=0 (compiler-only barriers) and
# stops dexpreopt --uniprocessor (Dalvik _VOLATILE opcodes).  The public ABI
# strings above are unchanged.  Requires the loader SGI-EOI fix and a
# TPIDRURO-only kernel (no 0xffff0ff0 mirror): see apply-kernel-port.sh.
ARCH_ARM_HAVE_TLS_REGISTER := true
TARGET_CPU_SMP             := true
TARGET_BOARD_PLATFORM  := nintendo3ds
TARGET_BOOTLOADER_BOARD_NAME := nintendo3ds

TARGET_NO_BOOTLOADER   := true
TARGET_NO_KERNEL       := true
TARGET_NO_RADIOIMAGE   := true

# --- graphics ---------------------------------------------------------------
# No GPU.  Keep Android's generic fbdev gralloc and the software GLES1
# library; no egl.cfg means libEGL's loader uses the default tag "android"
# (== libGLES_android.so).  No copybit HAL.
BOARD_NO_RGBX_8888          := true
BOARD_NO_NATIVE_COPYBIT     := true
BOARD_NO_ALLOW_DEQUEUE_CURRENT_BUFFER := true

# --- HALs ------------------------------------------------------------------
# The framework libcameraservice is built in-tree from
# CameraHardwareN3ds (port/scripts/apply-cm7-device.sh installs the tracked
# CameraHardwareN3ds.{cpp,h} + the RGB565 CameraService patch into
# frameworks/base/services/camera/libcameraservice), so the stub must stay
# off: exactly one libcameraservice.so module is produced.
USE_CAMERA_STUB             := false
# Audio: the port's kernel driver (ctr_snd.c) initialises the TSC2117/AIC3010
# codec and exposes a normal ALSA PCM playback card fed by the CSND hardware
# (I2S2), with no XpertTeak DSP firmware needed.  Use CyanogenMod's ALSA HAL
# (hardware/alsa_sound) instead of the generic/stub one.  The device tree
# ships /system/etc/asound.conf so the Android* PCM names resolve to hw:0,0.
BOARD_USES_GENERIC_AUDIO    := false
BOARD_USES_ALSA_AUDIO       := true
BOARD_HAVE_BLUETOOTH        := false
BOARD_HAVE_GPS              := false

# --- Wi-Fi ------------------------------------------------------------------
# Atheros AR6014G (AR6002/hw2 family) on the second SDIO controller, driven by
# the *in-kernel* mainline ath6kl.  The Nintendo NWM firmware is uploaded by
# the Wi-Fi driver and installed in the initramfs at
# /lib/firmware/ath6k/AR6014/, so there is no loadable module: libhardware_
# legacy's wifi.c would insmod /system/lib/modules/... and fail.  The port
# patches it (port/scripts/fix-cm7-wifi.py) to treat an existing wlan0 netdev
# as "driver loaded".
#
# ath6kl is a cfg80211 driver and the kernel has CONFIG_CFG80211_WEXT=y, so
# CM7.2's own wpa_supplicant_6 WEXT driver can drive it.  (The nl80211 backend
# needs external/libnl, which this CM7 tree does not ship.)  The "ar6000"
# module name is deliberate: wifi.c special-cases it to bring wlan0 up before
# the supplicant starts, which the AR6k firmware needs in order to scan.
BOARD_HAVE_WIFI             := true
WPA_SUPPLICANT_VERSION      := VER_0_6_X
BOARD_WPA_SUPPLICANT_DRIVER := WEXT
WIFI_DRIVER_MODULE_NAME     := "ar6000"
WIFI_DRIVER_MODULE_PATH     := "/system/lib/modules/ar6000.ko"
WIFI_DRIVER_MODULE_ARG      := ""

# CM7's WEXT wpa_supplicant defaults to the TI/AR6k vendor "combo scan"
# (SIOCSIWPRIV "cscan"), which a mainline cfg80211 driver does not implement,
# so every scan failed and the stack never reached "connected".  AOSP/CM's
# BOARD_WEXT_NO_COMBO_SCAN=true selects the standard SIOCSIWSCAN/SIOCGIWSCAN
# path, which cfg80211's wext-compat (CONFIG_CFG80211_WEXT=y) does implement.
# The matching CM7 source patch (fix-cm7-wpa-wext.py) additionally removes the
# vendor-command failures that made WifiStateTracker power-cycle the interface
# in an endless on/off loop.
BOARD_WEXT_NO_COMBO_SCAN    := true

# --- Dalvik ----------------------------------------------------------------
# No JIT for the SMP build: Gingerbread's ARMv6 JIT emits Thumb-1 code, which
# cannot encode the ARM-mode MCR barrier ARMv6K SMP needs (its armv6-vfp
# ArchVariant #errors with ANDROID_SMP != 0).  The interpreter carries the
# volatile-field barriers (port/scripts/fix-smp-armv6k.py).
WITH_JIT                    := false
ENABLE_JSC_JIT              := true
JS_ENGINE                   := v8

# --- images ----------------------------------------------------------------
# The port repacks /system and /data itself with mke2fs (the images are loop
# mounted from the SD card), but keep the sizes sane so `make systemimage`
# works if it is ever invoked.
TARGET_USERIMAGES_USE_EXT4  := true
BOARD_SYSTEMIMAGE_PARTITION_SIZE   := 268435456
BOARD_USERDATAIMAGE_PARTITION_SIZE := 268435456
BOARD_FLASH_BLOCK_SIZE      := 4096

TARGET_OTA_ASSERT_DEVICE    := nintendo3ds

# No kernel cmdline of our own: firm_linux_loader supplies it.
BOARD_KERNEL_CMDLINE        :=
