# AndroidProducts.mk - products defined by the Nintendo 3DS device directory
# (CM9.1 / ICS, Android 4.0.4, API 15)
#
# Use the CM product via:
#   . build/envsetup.sh
#   lunch cm_nintendo3ds-userdebug
#   make droidcore -j2

PRODUCT_MAKEFILES := \
    $(LOCAL_DIR)/cm_nintendo3ds.mk
