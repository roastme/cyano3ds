# device_nintendo3ds.mk - AOSP-style product half for the 3DS on CM9.1
# (Android 4.0.4 / ICS, API 15)
#
# The CM half is cm_nintendo3ds.mk in this same directory; lunching
# cm_nintendo3ds-userdebug inherits both.  There is no boot.img/ramdisk: the
# kernel + initramfs live on the SD card and the initramfs mounts /system and
# /data from ext4 images, so no init.rc is installed into "root/..." here.
#
# No resource overlays are shipped; naming a missing overlay dir makes aapt
# fail.  No copybit, no hwcomposer and no egl.cfg (ICS's EGL loader defaults to
# the "android" tag: frameworks/base/opengl/libs/EGL/Loader.cpp:135,143-144).

$(call inherit-product, build/target/product/full_base.mk)
$(call inherit-product, build/target/product/languages_full.mk)

# Software GLES1 + generic fbdev gralloc; module names verified in the synced
# ICS tree:
#   frameworks/base/opengl/libs/Android.mk:22,79,108  libEGL / libGLESv1_CM / libGLESv2
#   frameworks/base/opengl/libagl/Android.mk:53       libGLES_android
#   hardware/libhardware/modules/gralloc/Android.mk:30 gralloc.default
PRODUCT_PACKAGES += \
    libEGL \
    libGLESv1_CM \
    libGLESv2 \
    libGLES_android \
    gralloc.default

# Sensors HAL: the MCU accelerometer (IIO in_accel_*) and New 3DS gyroscope
# (IIO in_anglvel_*) are polled from sysfs.  Sensors HAL 1.0's
# sensors_poll_device_t API is unchanged from CM7 (API 10) to ICS (API 15).
PRODUCT_PACKAGES += \
    sensors.nintendo3ds

# Permission files: touchscreen + buttons, Wi-Fi-only hardware, and the two
# sensors.  cm_nintendo3ds.mk deliberately does not inherit gsm.mk, so no
# telephony feature XML is installed.
PRODUCT_COPY_FILES += \
    frameworks/base/data/etc/handheld_core_hardware.xml:system/etc/permissions/handheld_core_hardware.xml \
    frameworks/base/data/etc/android.hardware.touchscreen.xml:system/etc/permissions/android.hardware.touchscreen.xml \
    frameworks/base/data/etc/android.hardware.wifi.xml:system/etc/permissions/android.hardware.wifi.xml \
    frameworks/base/data/etc/android.hardware.sensor.accelerometer.xml:system/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/base/data/etc/android.hardware.sensor.gyroscope.xml:system/etc/permissions/android.hardware.sensor.gyroscope.xml \
    device/nintendo/nintendo3ds/qwerty.kl:system/usr/keylayout/qwerty.kl \
    device/nintendo/nintendo3ds/cyano3ds-source-build:system/etc/cyano3ds-source-build

# Wi-Fi: wpa_supplicant 0.8 WEXT.  Verified in the ICS tree:
#   external/wpa_supplicant_8/Android.mk:1                 gates on VER_0_8_X
#   external/wpa_supplicant_8/wpa_supplicant/Android.mk:1395,1405  wpa_cli / wpa_supplicant
PRODUCT_PACKAGES += \
    wpa_supplicant \
    wpa_cli
PRODUCT_COPY_FILES += \
    device/nintendo/nintendo3ds/wifi/wpa_supplicant.conf:system/etc/wifi/wpa_supplicant.conf \
    device/nintendo/nintendo3ds/wifi/dhcpcd.conf:system/etc/dhcpcd/dhcpcd.conf

# Audio: the CM7 ALSA config is copied verbatim for reference, but the ICS
# audio HAL is P5 (BoardConfig.mk uses the generic stub for now).
PRODUCT_COPY_FILES += \
    device/nintendo/nintendo3ds/asound.conf:system/etc/asound.conf

# Kept from the CM7 set; the heaps shrink for ICS' larger framework on the
# port's ~217 MB usable RAM.  dexopt-data-only is an ICS addition.
# Note: ro.product.model is intentionally not listed here - its value
# ("Nintendo 3DS") contains a space, which make would split into two
# words.  PRODUCT_MODEL (cm_nintendo3ds.mk) and system.prop supply it.
PRODUCT_PROPERTY_OVERRIDES += \
    ro.product.brand=nintendo \
    ro.product.name=nintendo3ds \
    ro.product.device=nintendo3ds \
    ro.product.board=nintendo3ds \
    ro.product.manufacturer=nintendo \
    ro.product.locale.language=en \
    ro.product.locale.region=US \
    ro.sf.lcd_density=120 \
    qemu.sf.lcd_density=120 \
    ro.opengles.version=65536 \
    ro.hardware=nintendo3ds \
    ro.board.platform=nintendo3ds \
    ro.telephony.default_network=0 \
    ro.carrier=wifi-only \
    ro.com.google.locationfeatures=0 \
    ro.com.google.networklocation=0 \
    ro.kernel.android.checkjni=0 \
    ro.setupwizard.mode=DISABLED \
    dalvik.vm.heapsize=48m \
    dalvik.vm.heapgrowthlimit=32m \
    dalvik.vm.stack-trace-file=/data/anr/traces.txt \
    dalvik.vm.dexopt-data-only=1 \
    wifi.interface=wlan0

# /default.prop is loaded before build.prop, so these early values must be
# right from the first process.  Exactly the additions the packaging step
# used to append to the built default.prop; product config is parsed before
# build/core/main.mk's variant default block, and none of these keys
# collide with the variant defaults.  In particular
# dalvik.vm.dexopt-data-only=1 keeps the port's single /data/dalvik-cache
# authoritative instead of the throwaway /cache tmpfs.
ADDITIONAL_DEFAULT_PROPERTIES += \
    ro.sf.lcd_density=120 \
    ro.opengles.version=65536 \
    ro.hardware=nintendo3ds \
    ro.board.platform=nintendo3ds \
    dalvik.vm.heapsize=48m \
    dalvik.vm.heapgrowthlimit=32m \
    dalvik.vm.dexopt-data-only=1
