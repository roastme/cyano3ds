# [3ds/CM9] Written for CM7 (Android 2.3.7 / API 10).  Sensors HAL 1.0
# (sensors_poll_device_t: activate/setDelay/poll) is unchanged in ICS / API 15,
# so the module below is copied verbatim from the CM7 device tree.
# Android.mk - sensors HAL for the Nintendo 3DS
#
# hw_get_module() loads /system/lib/hw/sensors.<ro.product.board>.so, and
# BoardConfig.mk sets ro.product.board=nintendo3ds.

LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE := sensors.nintendo3ds
LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := sensors_nintendo3ds.c
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_PRELINK_MODULE := false
include $(BUILD_SHARED_LIBRARY)
