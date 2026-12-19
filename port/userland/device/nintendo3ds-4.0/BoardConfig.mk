# BoardConfig.mk - CyanogenMod 9.1 / Android 4.0.4 (ICS, API 15) on the 3DS
#
# Forked from the CM7.2 board config.  The kernel and FIRM are still built
# outside Android: firm_linux_loader loads linux-3ds zImage + DTB + initramfs
# from the SD card, and the initramfs loop-mounts /system and /data from ext4
# images before exec'ing Android's init.
#
# CPU: ARM11 MPCore = ARMv6K + VFPv2, no NEON.  Verified in the synced ICS
# tree: build/core/combo/arch/arm/armv6-vfp.mk exists, and build/core/config.mk
# only requires TARGET_CPU_ABI to be non-empty (no whitelist), so
# armv6-vfp / armeabi-v6l + armeabi is usable here.
#
# Graphics: no GPU driver.  Verified in the tree:
#   frameworks/base/opengl/libagl/Android.mk:53  LOCAL_MODULE:= libGLES_android
#   frameworks/base/opengl/libs/Android.mk:22    LOCAL_MODULE:= libEGL
#   frameworks/base/opengl/libs/Android.mk:54-67 egl.cfg only when BOARD_EGL_CFG is set
#   frameworks/base/opengl/libs/Android.mk:79    LOCAL_MODULE:= libGLESv1_CM
#   frameworks/base/opengl/libs/Android.mk:108   LOCAL_MODULE:= libGLESv2
#   frameworks/base/opengl/libs/EGL/Loader.cpp:135,143-144  no egl.cfg => tag "android"
#   hardware/libhardware/modules/gralloc/Android.mk:30  LOCAL_MODULE := gralloc.default
# So ship no egl.cfg, no BOARD_EGL_CFG, no copybit HAL, and no
# USE_OPENGL_RENDERER (HWUI stays out; the framework uses Skia + libagl).
#
# Audio: hardware/alsa_sound exists but its ICS HAL is msm8960-only:
#   hardware/alsa_sound/Android.mk:6   gated on BOARD_USES_ALSA_AUDIO=true
#   hardware/alsa_sound/Android.mk:7   requires TARGET_BOARD_PLATFORM=msm8960
#   hardware/alsa_sound/Android.mk:37-40 Qualcomm mm-audio headers
#   hardware/alsa_sound/Android.mk:50,70,113  audio.primary.msm8960 / audio_policy.msm8960 / alsa.msm8960
#   hardware/libhardware/include/hardware/audio.h:259,348  audio_hw_device_t exists
# It cannot build for TARGET_BOARD_PLATFORM=nintendo3ds.  Fall back to the
# ICS stub (hardware/libhardware/modules/audio/Android.mk:25,
# audio.primary.default); the ALSA 2.0 HAL lands in P5 of the plan.
#
# Wi-Fi: the AR6014G is driven by the in-kernel ath6kl with CFG80211_WEXT.
# Verified: external/wpa_supplicant_8/Android.mk:1 gates on
# WPA_SUPPLICANT_VERSION=VER_0_8_X, and external/wpa_supplicant_8/
# wpa_supplicant/Android.mk:1395,1405 define wpa_cli and wpa_supplicant.
# BOARD_WEXT_NO_COMBO_SCAN keeps the proven CM7 standard-scan workaround.
# Wi-Fi HAL bring-up itself is P6; do not patch the source tree here.

LOCAL_PATH := $(call my-dir)

TARGET_ARCH            := arm
TARGET_ARCH_VARIANT    := armv6-vfp
TARGET_CPU_ABI         := armeabi-v6l
TARGET_CPU_ABI2        := armeabi
TARGET_BOARD_PLATFORM  := nintendo3ds
TARGET_BOOTLOADER_BOARD_NAME := nintendo3ds

TARGET_NO_BOOTLOADER   := true
TARGET_NO_KERNEL       := true
TARGET_NO_RADIOIMAGE   := true

# --- graphics ---------------------------------------------------------------
BOARD_NO_RGBX_8888                  := true
BOARD_NO_NATIVE_COPYBIT             := true
BOARD_NO_ALLOW_DEQUEUE_CURRENT_BUFFER := true
# Intentionally absent: USE_OPENGL_RENDERER, BOARD_EGL_CFG, BOARD_EGL_CFG-based
# egl.cfg install, copybit/fbtest modules and hwcomposer.

# --- HALs ------------------------------------------------------------------
USE_CAMERA_STUB         := true
BOARD_USES_GENERIC_AUDIO := true   # ALSA 2.0 HAL is P5; see verification above
BOARD_HAVE_BLUETOOTH    := false
BOARD_HAVE_GPS          := false   # unchanged from CM7: no GPS receiver

# --- Wi-Fi ------------------------------------------------------------------
BOARD_HAVE_WIFI             := true
WPA_SUPPLICANT_VERSION      := VER_0_8_X
BOARD_WPA_SUPPLICANT_DRIVER := WEXT
# ICS wpa_supplicant_8 declares the Android WExt hooks (driver_cmd,
# combo_scan, signal_poll) in src/drivers/driver_wext.c but defines none of
# them; the implementations come from a vendor static library. The 3DS uses
# the in-kernel ath6kl/ar6000, whose hooks live in
# hardware/atheros/wlan/ath6kl/wpa_supplicant_8_lib (gated on
# BOARD_WLAN_DEVICE). AOSP selects both with these two board variables.
BOARD_WLAN_DEVICE           := ath6kl
BOARD_WPA_SUPPLICANT_PRIVATE_LIB := lib_driver_cmd_ath6kl
BOARD_WEXT_NO_COMBO_SCAN    := true
WIFI_DRIVER_MODULE_NAME     := "ar6000"

# --- Dalvik ----------------------------------------------------------------
WITH_JIT                    := true
JS_ENGINE                   := v8

# --- images ----------------------------------------------------------------
TARGET_USERIMAGES_USE_EXT4          := true
# ICS' framework is larger than CM7's: 384 MiB (not 256 MiB) for /system.
BOARD_SYSTEMIMAGE_PARTITION_SIZE    := 402653184
BOARD_USERDATAIMAGE_PARTITION_SIZE  := 268435456
BOARD_FLASH_BLOCK_SIZE              := 4096

TARGET_OTA_ASSERT_DEVICE := nintendo3ds

# No kernel cmdline of our own: firm_linux_loader supplies it.
BOARD_KERNEL_CMDLINE :=
