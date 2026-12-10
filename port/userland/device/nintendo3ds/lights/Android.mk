# Android.mk - lights HAL for the Nintendo 3DS
#
# hw_get_module("lights") loads /system/lib/hw/lights.<ro.hardware>.so and
# BoardConfig.mk/system.prop set ro.hardware=nintendo3ds.  Only the backlight
# is real: the slider writes /sys/class/backlight/ctr-bottom/brightness, which
# the kernel's ctr_backlight.c turns into the bottom panel's LCD PWM duty.

LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE := lights.nintendo3ds
LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := lights.c
LOCAL_SHARED_LIBRARIES := liblog
LOCAL_PRELINK_MODULE := false
include $(BUILD_SHARED_LIBRARY)
