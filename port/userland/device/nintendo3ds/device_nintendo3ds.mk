# device_nintendo3ds.mk - product for the Nintendo 3DS (CyanogenMod 7.2)
#
# This is the AOSP-style half of the product.  The CM half lives in
# vendor/cyanogen/products/cyanogen_nintendo3ds.mk (which inherits this file),
# and is what `brunch nintendo3ds` builds.
#
# Notes:
#  * There is no boot.img/ramdisk: the kernel + initramfs are on the SD card
#    and loaded by firm_linux_loader, so PRODUCT_COPY_FILES must not put
#    init.rc into "root/...": port/scripts/mkinitramfs.sh installs the boot
#    stage into the initramfs instead, and the build script patches the
#    source-built root/init.rc for the 3DS (same patch set as the port's
#    established init.rc patch set).
#  * /system and /data live in ext4 image files on the SD card, loop mounted by
#    the initramfs; the build script packs them from the build's system/ tree.

$(call inherit-product, build/target/product/full_base.mk)
$(call inherit-product, build/target/product/languages_full.mk)

# Resource overlay: enables CM7's software auto-brightness and supplies the
# lux -> bottom-panel levels.  The sensors HAL reports a time-of-day policy
# (the 3DS has no addressable ambient-light sensor); see DISPLAY.md.
DEVICE_PACKAGE_OVERLAYS := device/nintendo/nintendo3ds/overlay

# Software GLES1 + generic fbdev gralloc (no GPU driver on the 3DS).
PRODUCT_PACKAGES += \
    libEGL \
    libGLESv1_CM \
    libGLESv2 \
    libGLES_android \
    gralloc.default

# ALSA audio HAL hardware modules.  libaudio/libaudiopolicy are pulled in as
# dependencies of the rebuilt libaudioflinger, but the hw modules
# (hw/alsa.default.so, hw/acoustics.default.so) are not, so list them here.
PRODUCT_PACKAGES += \
    alsa.default \
    acoustics.default

# Sensors HAL: the MCU accelerometer (IIO in_accel_*) and the New 3DS
# gyroscope (ctr_gyro.c, IIO in_anglvel_*) are polled from sysfs.
PRODUCT_PACKAGES += \
    sensors.nintendo3ds

# Lights HAL: the backlight half of the CM7 hardware interface.  Without it
# the Settings > Display > Brightness slider calls into a missing
# hw_get_module("lights") and writes nowhere; lights.c forwards the level to
# both /sys/class/backlight/ctr-bottom/brightness and ctr-top/brightness
# (kernel ctr_backlight.c, the two LCD PWM banks), so the top console and the
# bottom Android screen keep the same brightness.
PRODUCT_PACKAGES += \
    lights.nintendo3ds

# Permission files: the 3DS has a touchscreen and normal buttons.
#
# It is a Wi-Fi-only device, declared the way Gingerbread Wi-Fi-only tablets
# (Galaxy Tab Wi-Fi, Xoom Wi-Fi) declare themselves: android.hardware.wifi is
# present, android.hardware.telephony(.gsm/.cdma) is not (the product does not
# inherit gsm.mk, so nothing ships those files), and ro.carrier is wifi-only
# (below), which is what Market and the Google apps look at.
PRODUCT_COPY_FILES += \
    frameworks/base/data/etc/handheld_core_hardware.xml:system/etc/permissions/handheld_core_hardware.xml \
    frameworks/base/data/etc/android.hardware.touchscreen.xml:system/etc/permissions/android.hardware.touchscreen.xml \
    frameworks/base/data/etc/android.hardware.wifi.xml:system/etc/permissions/android.hardware.wifi.xml \
    device/nintendo/nintendo3ds/android.hardware.sensor.accelerometer.xml:system/etc/permissions/android.hardware.sensor.accelerometer.xml \
    device/nintendo/nintendo3ds/android.hardware.sensor.gyroscope.xml:system/etc/permissions/android.hardware.sensor.gyroscope.xml \
    device/nintendo/nintendo3ds/media_profiles.xml:system/etc/media_profiles.xml

# Wi-Fi: Atheros AR6014G via the in-kernel ath6kl (cfg80211 + CFG80211_WEXT).
# wpa_supplicant (0.6.x, WEXT) is only built when WPA_SUPPLICANT_VERSION and
# BOARD_WPA_SUPPLICANT_DRIVER are set (see BoardConfig.mk); it must be listed
# explicitly or it is not installed into /system/bin.
PRODUCT_PACKAGES += \
    wpa_supplicant \
    wpa_cli
PRODUCT_COPY_FILES += \
    device/nintendo/nintendo3ds/wifi/wpa_supplicant.conf:system/etc/wifi/wpa_supplicant.conf \
    device/nintendo/nintendo3ds/wifi/dhcpcd.conf:system/etc/dhcpcd/dhcpcd.conf

# Audio: map the Android ALSA PCM names (AndroidPlayback*) to the port's
# single CSND/TSC2117 card (hw:0,0).  See asound.conf for the details.
PRODUCT_COPY_FILES += \
    device/nintendo/nintendo3ds/asound.conf:system/etc/asound.conf

PRODUCT_PROPERTY_OVERRIDES += \
    ro.sf.lcd_density=120 \
    qemu.sf.lcd_density=120 \
    ro.opengles.version=65536 \
    ro.hardware=nintendo3ds \
    ro.board.platform=nintendo3ds \
    ro.product.device=nintendo3ds \
    ro.product.board=nintendo3ds \
    ro.telephony.default_network=0 \
    ro.carrier=wifi-only \
    ro.com.google.locationfeatures=0 \
    ro.com.google.networklocation=0 \
    ro.kernel.android.checkjni=0 \
    ro.setupwizard.mode=DISABLED \
    dalvik.vm.heapsize=64m \
    dalvik.vm.heapgrowthlimit=64m \
    dalvik.vm.stack-trace-file=/data/anr/traces.txt

PRODUCT_NAME       := nintendo3ds
PRODUCT_DEVICE     := nintendo3ds
PRODUCT_BRAND      := nintendo
PRODUCT_MODEL      := Nintendo 3DS
PRODUCT_MANUFACTURER := Nintendo
PRODUCT_LOCALES    += en_US
