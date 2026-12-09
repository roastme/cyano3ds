# cm.mk - CM9 product entry point for lunch cm_nintendo3ds-userdebug
#
# CM9's envsetup.sh sets CM_BUILD=nintendo3ds for every cm_* combo, and
# build/core/product_config.mk:189 then imports only
#   device/*/nintendo3ds/cm.mk
# instead of the AndroidProducts.mk list.  Without this file, lunch fails with
# "device/*/nintendo3ds/cm.mk does not exist" and falls back to the generic
# product.  Keep the real product definition in cm_nintendo3ds.mk and make this
# a thin shim so both lookup paths resolve to the same PRODUCT_NAME.

$(call inherit-product, device/nintendo/nintendo3ds/cm_nintendo3ds.mk)

PRODUCT_NAME := cm_nintendo3ds
