# Android.mk - sensors HAL for the Old 3DS (CM6/Froyo)
#
# hw_get_module() looks for sensors.<ro.hardware>.so and CM6's build.prop
# sets ro.hardware=ctr.  Froyo uses the control/data API, so this is a
# separate source from the CM7 poll() HAL in device/nintendo3ds/sensors.

LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE := sensors.ctr
LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := sensors_nintendo3ds.c
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_PRELINK_MODULE := false
include $(BUILD_SHARED_LIBRARY)
