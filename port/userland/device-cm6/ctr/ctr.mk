# ctr.mk - AOSP-style product for the old Nintendo 3DS (Froyo)
#
# 128 MB of RAM, a 320x240 touch panel and no phone hardware, so this is a
# trimmed core.mk product: framework, Launcher2, Settings, the Music, Gallery,
# Camera, Calendar and Email apps and a few small ones,
# not generic.mk's full application set.
#
# Launcher2's res/xml/default_workspace.xml (the launcher installed by this
# product) binds com.android.protips/.ProtipWidget as its home-screen
# appwidget and a <search> bar, so Protips and QuickSearchBox must be in
# PRODUCT_PACKAGES:
# core.mk never installs them even though the manifest compiles both.  The
# other restored stock apps (SoundRecorder, CertInstaller) are small and only
# omitted because this product is trimmed.
#
# Genuine exclusions: Google/proprietary apps (CYANOGEN_WITH_GOOGLE is off and
# their projects are not in port/cm6-manifest/default.xml), RomManager.apk
# (no proprietary blobs), Gallery3D (GL-heavy on software GLES; the lighter
# 2D Gallery is kept even though ADW's default shortcut points at Cooliris),
# and hardware-less telephony/voice/bluetooth/FM apps (Mms, Stk, Bluetooth,
# FM, VoiceDialer, Torch, TSCalibration).  Phone.apk still comes from core.mk.

$(call inherit-product, build/target/product/core.mk)
$(call inherit-product, build/target/product/languages_small.mk)

PRODUCT_PACKAGES += \
    Launcher2 \
    Settings \
    Provision \
    LatinIME \
    Calculator \
    DeskClock \
    AlarmProvider \
    Music \
    Gallery \
    Camera \
    Calendar \
    CalendarProvider \
    Email \
    libEGL \
    libGLESv1_CM \
    libGLESv2 \
    libGLES_android \
    gralloc.default \
    Protips \
    QuickSearchBox \
    SoundRecorder \
    CertInstaller \
    wpa_supplicant \
    wpa_cli \
    dhcpcd \
    dhcpcd-run-hooks \
    lights.ctr \
    sensors.ctr


PRODUCT_COPY_FILES += \
    device/nintendo/ctr/handheld_core_hardware.xml:system/etc/permissions/handheld_core_hardware.xml \
    frameworks/base/data/etc/android.hardware.touchscreen.xml:system/etc/permissions/android.hardware.touchscreen.xml \
    frameworks/base/data/etc/android.hardware.wifi.xml:system/etc/permissions/android.hardware.wifi.xml \
    device/nintendo/ctr/android.hardware.sensor.accelerometer.xml:system/etc/permissions/android.hardware.sensor.accelerometer.xml \
    device/nintendo/ctr/android.hardware.sensor.gyroscope.xml:system/etc/permissions/android.hardware.sensor.gyroscope.xml \
    device/nintendo/ctr/media_profiles.xml:system/etc/media_profiles.xml \
    device/nintendo/ctr/wifi/wpa_supplicant.conf:system/etc/wifi/wpa_supplicant.conf \
    device/nintendo/ctr/wifi/dhcpcd.conf:system/etc/dhcpcd/dhcpcd.conf \
    device/nintendo/ctr/cyano3ds-source-build:system/etc/cyano3ds-source-build

PRODUCT_PROPERTY_OVERRIDES += \
    ro.sf.lcd_density=120 \
    qemu.sf.lcd_density=120 \
    ro.opengles.version=65536 \
    ro.hardware=ctr \
    wifi.interface=wlan0 \
    ro.board.platform=ctr \
    ro.telephony.default_network=0 \
    ro.kernel.android.checkjni=0 \
    ro.setupwizard.mode=DISABLED \
    keyguard.no_require_sim=true \
    dalvik.vm.heapsize=32m \
    dalvik.vm.stack-trace-file=/data/anr/traces.txt \
    dalvik.vm.dexopt-data-only=1 \
    dalvik.vm.execution-mode=int:fast

# /default.prop is loaded before build.prop, so these early values must be
# right from the first process.  Product config is parsed before
# build/core/main.mk's variant default block, and none of these keys collide
# with the variant defaults.  In particular
# dalvik.vm.dexopt-data-only=1 keeps the port's single
# /data/dalvik-cache authoritative instead of the throwaway /cache tmpfs.
ADDITIONAL_DEFAULT_PROPERTIES += \
    ro.sf.lcd_density=120 \
    ro.hardware=ctr \
    dalvik.vm.heapsize=32m \
    dalvik.vm.dexopt-data-only=1 \
    dalvik.vm.execution-mode=int:fast

PRODUCT_NAME         := ctr
PRODUCT_DEVICE       := ctr
PRODUCT_BRAND        := nintendo
PRODUCT_MODEL        := Nintendo 3DS
PRODUCT_MANUFACTURER := Nintendo
PRODUCT_LOCALES      := en_US

# CM6 Camera's GLRootView checks R.bool.softwareGLOnly: when false it asks
# for a 4-bit stencil EGL config, which libGLES_android.so (libagl) does not
# provide, crashing on GLThread with "No configs match configSpec".
# The overlay sets softwareGLOnly=true so Camera requests stencil=0.
DEVICE_PACKAGE_OVERLAYS += device/nintendo/ctr/overlay
