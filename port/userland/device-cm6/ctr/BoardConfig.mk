# BoardConfig.mk - CyanogenMod 6 (Android 2.2 Froyo, API 8) on the OLD
# Nintendo 3DS / 2DS ("CTR": ARM11 MPCore at 268 MHz, 128 MB FCRAM)
#
# Like the CM7 tree this is a "no kernel" board: the linux-3ds zImage, DTB and
# initramfs are loaded from the SD card by firm_linux_loader, and the port's
# initramfs mounts /system and /data from ext4 image files and execs Android's
# init.  No GPU (software GLES1 on the generic fbdev gralloc), no modem, no
# camera, no Bluetooth, no GPS.  Sound and Wi-Fi are real (see below).
#
# Froyo has no armeabi-v6l ABI: the ARM11 (ARMv6K + VFPv2) runs the armv6-vfp
# variant (arm1136jf-s, softfp) as plain "armeabi".

TARGET_ARCH                := arm
TARGET_ARCH_VARIANT        := armv6-vfp
# ARM11 MPCore = ARMv6K: -mcpu=mpcore emits .arch armv6k so the hardware TLS
# register access (mrc p15, 0, r0, c13, c0, 3) assembles; arm1136jf-s (the
# armv6-vfp default) is plain ARMv6J and rejects it.
TARGET_ARCH_VARIANT_CPU    := mpcore
TARGET_CPU_ABI             := armeabi
TARGET_BOARD_PLATFORM      := ctr

# --- SMP / hardware TLS (2 cores on Old 3DS) --------------------------------
# Same fix as CM7 (docs/CM7.md "CPU cores and SMP"): the armv6-vfp combo
# does not set ARCH_ARM_HAVE_TLS_REGISTER, so Froyo bionic reads the thread
# pointer from the shared kuser slot at 0xffff0ff0, which another core's
# context switch overwrites.  Use TPIDRURO and build the SMP atomics/barriers
# (TARGET_CPU_SMP).  Public ABI (armeabi) unchanged.  Check a built tree
# with port/scripts/scan-kuser-tls.py before dropping maxcpus=1 for CM6.
ARCH_ARM_HAVE_TLS_REGISTER := true
TARGET_CPU_SMP             := true
TARGET_BOOTLOADER_BOARD_NAME := ctr

TARGET_NO_BOOTLOADER       := true
TARGET_NO_KERNEL           := true
TARGET_NO_RADIOIMAGE       := true

# Software GLES1 + generic gralloc, no copybit.
BOARD_NO_RGBX_8888         := true
BOARD_NO_NATIVE_COPYBIT    := true

# The framework libcameraservice is built in-tree from CameraHardwareN3ds
# (port/scripts/apply-cm6-device.sh installs the tracked
# CameraHardwareN3ds.{cpp,h} + the RGB565 CameraService patch into
# frameworks/base/camera/libcameraservice), so the stub must stay off:
# exactly one libcameraservice.so module is produced.
USE_CAMERA_STUB            := false
# Sound: Froyo has no ALSA HAL, so the generic HAL is patched to play through
# the kernel's /dev/snd/pcmC0D0p (port/scripts/fix-cm6-audio.py).
BOARD_USES_GENERIC_AUDIO   := true
BOARD_HAVE_BLUETOOTH       := false
BOARD_HAVE_GPS             := false

# --- Dalvik ----------------------------------------------------------------
# Froyo's build/core/combo/TARGET_linux-arm.mk enables the JIT by default
# whenever WITH_JIT is unset, and Init.c then defaults to kExecutionModeJit.
# Build without the JIT compiler: its ARMv6 Thumb-1 self-modifying output
# needs cacheflush/SMP care on the ARM11 MPCore and is not worth the risk on
# the 128 MB Old 3DS.  The runtime execution-mode property in ctr.mk /
# system.prop reinforces interpreter mode if an older libdvm is kept.
WITH_JIT                    := false

# ext4 images for `make systemimage`; the port repacks /system and /data itself.
TARGET_USERIMAGES_USE_EXT4 := true
BOARD_SYSTEMIMAGE_PARTITION_SIZE   := 201326592
BOARD_USERDATAIMAGE_PARTITION_SIZE := 134217728
BOARD_FLASH_BLOCK_SIZE     := 4096

BOARD_KERNEL_CMDLINE       :=

# Wi-Fi: Atheros AR6014G on SDIO, driven by the in-kernel ath6kl (cfg80211 +
# CONFIG_CFG80211_WEXT), so Froyo's own wpa_supplicant_6 runs with the "wext"
# driver.  There is no .ko: libhardware_legacy's wifi.c is patched
# (port/scripts/fix-cm7-wifi.py, shared with CM7) to treat an existing wlan0
# netdev as "driver loaded", and driver_wext.c is patched
# (port/scripts/fix-cm7-wpa-wext.py) so the Android vendor driver commands
# cannot trip the HANGED/power-cycle loop.  The module name/path below are only
# there so wifi.c compiles with sensible strings.
BOARD_WPA_SUPPLICANT_DRIVER := WEXT
WPA_SUPPLICANT_VERSION      := VER_0_6_X
WIFI_DRIVER_MODULE_NAME     := "ar6000"
WIFI_DRIVER_MODULE_PATH     := "/system/lib/modules/ar6000.ko"
WIFI_DRIVER_MODULE_ARG      := ""
