# cm_nintendo3ds.mk - CyanogenMod 9.1 product for the Nintendo 3DS
# (Android 4.0.4 / ICS, API 15)
#
# The ICS tree has no vendor/cyanogen/products/: CM's product configs live in
# vendor/cm/config/ (verified: vendor/cm/config/common_full_phone.mk:1-2
# inherits vendor/cm/config/common.mk; vendor/cm/config/common.mk:3-5 installs
# the bootanimation named by TARGET_BOOTANIMATION_NAME).
#
# No gsm.mk: the 3DS has no modem/SIM/RIL.  common_full_phone.mk does not
# inherit gsm.mk itself (grep of vendor/cm/config found no gsm.mk reference).
# The lunch combo is cm_nintendo3ds-userdebug, registered by
# port/scripts/apply-cm9-device.sh in vendor/cm/vendorsetup.sh.

# The device half: board choices, packages, copy files and properties.
$(call inherit-product, device/nintendo/nintendo3ds/device_nintendo3ds.mk)

# Common CyanogenMod 9 phone extras.  Not gsm.mk.
$(call inherit-product, vendor/cm/config/common_full_phone.mk)

PRODUCT_NAME         := cm_nintendo3ds
PRODUCT_DEVICE       := nintendo3ds
PRODUCT_BRAND        := nintendo
PRODUCT_MODEL        := Nintendo 3DS
PRODUCT_MANUFACTURER := Nintendo
PRODUCT_RELEASE_NAME := nintendo3ds

# Closest real asset in vendor/cm/prebuilt/common/bootanimation/:
#   vertical-240x320.zip (the bottom panel is 320x240, portrait wiring
#   transposed in ctr_lcd_fb).  CM's default would be vertical-480x800.zip
#   (vendor/cm/config/common_full_phone.mk:30-32), which does not fit.
TARGET_BOOTANIMATION_NAME := vertical-240x320
