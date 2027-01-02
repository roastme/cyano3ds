#!/usr/bin/env python3
# scan-cm-source.py - assert every [3ds] source marker is present
#
# Fail-fast companion to the fix-*.py source patchers: apply-cm*-device.sh
# runs this after patching (before any compile) and the packaging scripts
# can run it again, so an unpatched or half-patched tree fails in seconds
# instead of producing an image that misbehaves on the console.  Prints
# each missing marker and exits non-zero if any expected marker is absent
# (or a forbidden leftover, e.g. a stub-camera link, is present).
#
# With --tar OUT.tar it also writes a tarball of exactly the checked
# source files (paths relative to CM_DIR) - the CI split package job
# reconstructs the patched source files from that tar without needing
# the port scripts' other inputs.
#
# Usage:
#   python3 port/scripts/scan-cm-source.py [--tar OUT.tar] <CM_DIR> <cm6|cm7|cm9>

import argparse
import pathlib
import sys
import tarfile

# Each check: (relative path, all-of markers, any-of markers).
# A check passes when every `all` marker is present and (if `any` is
# non-empty) at least one `any` marker is present.  `any` covers the
# manually hand-edited variants the patchers deliberately recognise
# and leave untouched (su sdk clamp, inline IME).
def _check(rel, all_of=(), any_of=()):
    return (rel, tuple(all_of), tuple(any_of))


SU = _check("system/extras/su/activity.cpp",
            all_of=("if (sdk_version < 7) sdk_version = 10;",))
IME = _check("frameworks/base/core/java/android/inputmethodservice/"
             "InputMethodService.java",
             any_of=("// [3ds] always inline",
                     "IME_FLAG_NO_FULLSCREEN) != 0) {\n"
                     "            return false;\n"
                     "        }\n"
                     "        return false;\n"))
INIT_DEV_MOUNT = _check("system/core/init/init.c",
                        all_of=("[3ds] initramfs already owns /dev",))
WIFI = _check("hardware/libhardware_legacy/wifi/wifi.c",
              all_of=("wifi_builtin_driver_present", "[3ds]"))
WPA = _check("external/wpa_supplicant_6/wpa_supplicant/src/drivers/"
             "driver_wext.c",
             all_of=("[3ds] cfg80211 wext-compat",))
INSTALLD = _check("frameworks/base/cmds/installd/commands.c",
                  all_of=("[3ds] dexopt child keeps root",))
SMP = _check("bionic/libc/private/bionic_tls.h",
             all_of=("[3ds-smp-armv6k]",))

# fix-cm-sleep.py markers: the 3DS shell lid is routed through Android's
# sleep/wake flow and the power menu runs the final log/data flush.  Froyo
# keeps PhoneWindowManager at frameworks/policies/base/phone/..., Gingerbread
# at frameworks/base/policy/src/...; ShutdownThread is shared.
LID_SLEEP = "[3ds] lid sleep via PowerManager"
LID_CONFIG = "[3ds] lid does not drive keyboard/rotation"
SHUTDOWN = "[3ds] pre-shutdown via Runtime.exec"
POWER_KEY = "[3ds] legacy power button shutdown"
KEYGUARD = "[3ds] legacy keyguard suppression"
PWM_CM6 = ("frameworks/policies/base/phone/com/android/internal/policy/impl/"
           "PhoneWindowManager.java")
PWM_CM7 = ("frameworks/base/policy/src/com/android/internal/policy/impl/"
           "PhoneWindowManager.java")
SHUTDOWN_JAVA = ("frameworks/base/core/java/com/android/internal/app/"
                 "ShutdownThread.java")

SLEEP_CM6 = [
    _check(PWM_CM6, all_of=(LID_SLEEP, LID_CONFIG, POWER_KEY, KEYGUARD)),
    _check(SHUTDOWN_JAVA, all_of=(SHUTDOWN,)),
]
SLEEP_CM7 = [
    _check(PWM_CM7, all_of=(LID_SLEEP, LID_CONFIG, POWER_KEY, KEYGUARD)),
    _check(SHUTDOWN_JAVA, all_of=(SHUTDOWN,)),
]

ORIENT = "[3ds] per-package orientation override"
DISPLAY_WMS = _check("frameworks/base/services/java/com/android/server/"
                     "WindowManagerService.java",
                     all_of=(ORIENT, "persist.cyano3ds.rotmap"))
# A CM6 PhoneWindowManager patched by the pre-reverse-landscape revision has
# mUpsideDownRotation but no mSeascapeRotation / case 8 (rotmap stays -1).
DISPLAY_PWM_CM6 = ("mSeascapeRotation",
                   "case 8: // [3ds] SCREEN_ORIENTATION_REVERSE_LANDSCAPE",
                   "return mSeascapeRotation;")
BRIGHTNESS_PMS = _check("frameworks/base/services/java/com/android/server/"
                        "PowerManagerService.java",
                        all_of=("[3ds] user brightness change",
                                "sys.cyano3ds.brightness_user"))
PANIC_SYSCTLS = ("write /proc/sys/kernel/panic_on_oops 0",
                 "write /proc/sys/kernel/panic 0")

INIT_RC = {
    "cm6": _check("system/core/rootdir/init.rc",
                 all_of=("Android-3DS port additions (Froyo)",
                         "export ANDROID_CACHE /data",
                         "service wpa_supplicant "
                         "/system/bin/wpa_supplicant -Dwext") + PANIC_SYSCTLS),
    "cm7": _check("system/core/rootdir/init.rc",
                 all_of=("Android-3DS port additions (CyanogenMod 7.2, "
                         "source build)",
                         "export ANDROID_CACHE /data",
                         "service media_mounted",
                         "service adbd /sbin/adbd",
                         "on property:service.adb.tcp.port=5555",
                         "on property:service.adb.tcp.port=0") + PANIC_SYSCTLS),
    "cm9": _check("system/core/rootdir/init.rc",
                 all_of=("Android-3DS port additions (CyanogenMod 9.1 / "
                         "ICS, source build)",) + PANIC_SYSCTLS),
}

CAMERA_HW = ("N3DS_CAMERA_HAL", "/dev/ctr_cam")

CHECKS_CM6 = [
    SU,
    IME,
    INIT_DEV_MOUNT,
    INIT_RC["cm6"],
    _check("frameworks/base/libs/audioflinger/AudioHardwareGeneric.cpp",
           all_of=("[3ds] ALSA playback",)),
    WIFI,
    WPA,
    _check("frameworks/base/core/jni/android_util_Process.cpp",
           all_of=('open("/dev/oomadj"',)),
    _check("frameworks/base/services/java/com/android/server/am/"
           "ActivityManagerService.java",
           all_of=("MAX_HIDDEN_APPS = 3; // [3ds]",
                   "[3ds] publish sys.boot_completed",
                   'SystemProperties.set("sys.boot_completed", "1")')),
    SMP,
    INSTALLD,
    _check("frameworks/base/services/java/com/android/server/"
           "PackageManagerService.java",
           all_of=("[3ds] package settings from another Android version",)),
    _check("frameworks/base/camera/libcameraservice/CameraHardwareN3ds.cpp",
           all_of=CAMERA_HW),
    _check("frameworks/base/camera/libcameraservice/CameraService.cpp",
           all_of=("N3DS_CAMERA_RGB565",)),
    _check("frameworks/base/camera/libcameraservice/Android.mk",
           all_of=("[3ds] N3DS camera HAL", "CameraHardwareN3ds.cpp",
                   "-DN3DS_FROYO", "libjpeg")),
] + SLEEP_CM6 + [DISPLAY_WMS, BRIGHTNESS_PMS]

CHECKS_CM7 = [
    SU,
    IME,
    INIT_DEV_MOUNT,
    INIT_RC["cm7"],
    WIFI,
    WPA,
    INSTALLD,
    _check("frameworks/base/services/java/com/android/server/"
           "ThrottleService.java",
           all_of=("[3ds] getSubscriberId() may throw SecurityException",)),
    _check("frameworks/base/data/etc/platform.xml",
           all_of=('<group gid="1300" />',)),
    SMP,
    _check("frameworks/base/services/camera/libcameraservice/"
           "CameraHardwareN3ds.cpp",
           all_of=CAMERA_HW),
    _check("frameworks/base/services/camera/libcameraservice/"
           "CameraService.cpp",
           all_of=("N3DS_CAMERA_RGB565",)),
    _check("frameworks/base/services/camera/libcameraservice/Android.mk",
           all_of=("[3ds] N3DS camera HAL", "CameraHardwareN3ds.cpp",
                   "libjpeg")),
    _check("packages/apps/Settings/src/com/android/settings/Cyano3DS.java",
           all_of=("[3ds] Cyano3DS settings", "cyano3ds_screen_timeout",
                   "cyano3ds_power_mode", "cyano3ds_lid_sleep",
                   "cyano3ds_power_key", "cyano3ds_calibrate")),
    _check("packages/apps/Settings/res/xml/cyano3ds_settings.xml",
           all_of=("[3ds] Cyano3DS settings", "cyano3ds_brightness_top",
                   "cyano3ds_power_mode", "cyano3ds_suspend_mode",
                   "cyano3ds_power_key", "WirelessAdbSettings")),
    _check("packages/apps/Settings/res/xml/settings.xml",
           all_of=("[3ds] Cyano3DS settings", "com.android.settings.Cyano3DS")),
    _check("packages/apps/Settings/AndroidManifest.xml",
           all_of=("[3ds] Cyano3DS settings", 'android:name="Cyano3DS"',
                   "WirelessAdbSettings")),
    _check("packages/apps/Settings/src/com/android/settings/"
           "WirelessAdbSettings.java",
           all_of=("[3ds] Wireless ADB", "sys.adb.tcp.ready",
                   "service.adb.tcp.port")),
    _check("system/core/adb/adb.c",
           all_of=("[3ds] N3DS_ADBD_TCP_FAIL_CLOSED",
                   "[3ds] N3DS_ADBD_ROOT")),
    _check("system/core/adb/transport_local.c",
           all_of=("[3ds] N3DS_ADBD_TCP_READY", "sys.adb.tcp.ready")),
] + SLEEP_CM7 + [DISPLAY_WMS, BRIGHTNESS_PMS]

# CM9 is parked: mechanical cleanup only - the init source patches.
CHECKS_CM9 = [
    INIT_DEV_MOUNT,
    INIT_RC["cm9"],
]

CHECKS = {"cm6": CHECKS_CM6, "cm7": CHECKS_CM7, "cm9": CHECKS_CM9}

# Strings that must NOT be present any more (the patch removed them).
FORBIDDEN = {
    "cm6": [("frameworks/base/camera/libcameraservice/Android.mk",
             "LOCAL_STATIC_LIBRARIES += libcamerastub")],
    "cm7": [("frameworks/base/services/camera/libcameraservice/Android.mk",
             "LOCAL_STATIC_LIBRARIES += libcamerastub")],
    "cm9": [],
}


def main() -> int:
    ap = argparse.ArgumentParser(
        description="assert all [3ds] source markers for a CM tree")
    ap.add_argument("--tar", metavar="OUT.tar", default=None,
                    help="also write a tar of the checked source files")
    ap.add_argument("cm_dir")
    ap.add_argument("flavor", choices=("cm6", "cm7", "cm9"))
    args = ap.parse_args()

    cm_dir = pathlib.Path(args.cm_dir)
    checks = CHECKS[args.flavor]
    missing = []
    checked_files = []
    for rel, all_of, any_of in checks:
        if rel not in checked_files:
            checked_files.append(rel)
        path = cm_dir / rel
        if not path.is_file():
            missing.append("missing: %s: file not found" % rel)
            continue
        text = path.read_text(errors="replace")
        for marker in all_of:
            if marker not in text:
                missing.append("missing: %s: %s" % (rel, marker))
        if any_of and not any(m in text for m in any_of):
            missing.append("missing: %s: one of: %s"
                           % (rel, " | ".join(m.replace("\n", "\\n")
                                               for m in any_of)))
    if args.flavor == "cm6":
        pwm = cm_dir / PWM_CM6
        if pwm.is_file():
            text = pwm.read_text(errors="replace")
            if "mUpsideDownRotation" in text:
                for marker in DISPLAY_PWM_CM6:
                    if marker not in text:
                        missing.append(
                            "missing: %s: %s (incomplete display patch; "
                            "run fix-cm-display.py cm6)" % (PWM_CM6, marker))
    for rel, forbidden in FORBIDDEN[args.flavor]:
        path = cm_dir / rel
        if path.is_file() and forbidden in path.read_text(errors="replace"):
            missing.append("FORBIDDEN: %s: %s (stub camera must not be "
                           "linked)" % (rel, forbidden))

    if args.tar:
        tar_path = pathlib.Path(args.tar)
        tar_path.parent.mkdir(parents=True, exist_ok=True)
        with tarfile.open(tar_path, "w") as tf:
            for rel in sorted(set(checked_files)):
                path = cm_dir / rel
                if path.is_file():
                    tf.add(path, arcname=rel)
        print("scan-cm-source: wrote %s (%d files)"
              % (tar_path, len([r for r in set(checked_files)
                                if (cm_dir / r).is_file()])))

    if missing:
        for line in missing:
            print(line)
        print("scan-cm-source: FAIL (%s, %d problem(s)) - run the "
              "matching apply-cm*-device.sh / fix-*.py source patchers "
              "before building" % (args.flavor, len(missing)))
        return 1
    print("scan-cm-source: OK (%s, %d checks passed)"
          % (args.flavor, len(checks)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
