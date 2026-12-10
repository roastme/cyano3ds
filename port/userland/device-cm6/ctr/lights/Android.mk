# Android.mk - lights HAL for the Old 3DS (CM6/Froyo)
#
# hw_get_module() looks for lights.<ro.hardware>.so and CM6's build.prop
# sets ro.hardware=ctr.  lights.c is the same source the CM7 product builds;
# apply-cm6-device.sh copies it here from
# port/userland/device/nintendo3ds/lights/lights.c so there is one copy.

LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE := lights.ctr
LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := lights.c
LOCAL_SHARED_LIBRARIES := liblog libcutils
LOCAL_PRELINK_MODULE := false
include $(BUILD_SHARED_LIBRARY)
