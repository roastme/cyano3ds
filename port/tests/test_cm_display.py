#!/usr/bin/env python3
"""Per-package display orientation override (issue #12, Sonic Unleashed).

Sonic Unleashed v3.1.2 declares portrait but rotates its own canvas, so on
the 3DS natural-landscape 320x240 panel CM's ROTATION_90 portrait mapping
leaves the game 180 degrees upside-down.  The generic fix is a per-package
override (persist.cyano3ds.rotmap) in WindowManagerService, wired into the
CM6/CM7 source patchers, with Sonic's package mapped to reversePortrait by
default.  Property names are capped at 31 chars by Android's property service.
"""
import pathlib
import subprocess
import tempfile
import xml.etree.ElementTree as ET

from t3ds import *

WMS_REL = ("frameworks/base/services/java/com/android/server/"
           "WindowManagerService.java")
PWM_CM6_REL = ("frameworks/policies/base/phone/com/android/internal/policy/impl/"
               "PhoneWindowManager.java")

WMS_FIXTURE = """package com.android.server;
import android.content.pm.ActivityInfo;
import android.os.SystemProperties;
class WindowManagerService {
    int computeForcedAppOrientationLocked() {
        int req = getOrientationFromWindowsLocked();
        if (req == ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED) {
            req = getOrientationFromAppTokensLocked();
        }
        return req;
    }
}
"""

PWM_CM6_FIXTURE = """package com.android.internal.policy.impl;
public class PhoneWindowManager {
    int mLandscapeRotation = -1;
    int mPortraitRotation = -1;
    public int rotationForOrientationLw(int orientation, int lastRotation,
            boolean displayEnabled) {
        if (mPortraitRotation < 0) {
            Display d = ((WindowManager)mContext.getSystemService(Context.WINDOW_SERVICE))
                    .getDefaultDisplay();
            if (d.getWidth() > d.getHeight()) {
                mPortraitRotation = Surface.ROTATION_90;
                mLandscapeRotation = Surface.ROTATION_0;
            } else {
                mPortraitRotation = Surface.ROTATION_0;
                mLandscapeRotation = Surface.ROTATION_90;
            }
        }
        synchronized (mLock) {
            switch (orientation) {
                case ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE:
                    return mLandscapeRotation;
                case ActivityInfo.SCREEN_ORIENTATION_PORTRAIT:
                    return mPortraitRotation;
            }
            return Surface.ROTATION_0;
        }
    }
}
"""


def write(root, rel, text):
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    return path


def run_patcher(root, flavor):
    return subprocess.run(
        ["python3", str(SCRIPTS / "fix-cm-display.py"), str(root), flavor],
        capture_output=True, text=True, check=False)


for flavor, rev in (("cm7", "ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT"),
                    ("cm6", "9 /* SCREEN_ORIENTATION_REVERSE_PORTRAIT */")):
    with tempfile.TemporaryDirectory() as td:
        root = pathlib.Path(td)
        wms = write(root, WMS_REL, WMS_FIXTURE)
        if flavor == "cm6":
            pwm = write(root, PWM_CM6_REL, PWM_CM6_FIXTURE)
        r1 = run_patcher(root, flavor)
        check(r1.returncode == 0, f"fix-cm-display.py {flavor} failed: {r1.stderr}")
        s1 = read(wms)
        check("[3ds] per-package orientation override" in s1,
              f"fix-cm-display.py {flavor}: no [3ds] marker")
        check("cyano3dsOrientationOverrideLocked(req)" in s1,
              f"fix-cm-display.py {flavor}: computeForcedAppOrientationLocked not patched")
        check('SystemProperties.get("persist.cyano3ds.rotmap", "")' in s1,
              f"fix-cm-display.py {flavor}: no rotmap property read")
        check('"reversePortrait".equals(mode)' in s1 and rev in s1,
              f"fix-cm-display.py {flavor}: reversePortrait mapping missing")
        check("ws.mAttrs.packageName" in s1 and "mAppTokens.size()" in s1,
              f"fix-cm-display.py {flavor}: no top app package lookup")
        if flavor == "cm6":
            p = read(pwm)
            check("mUpsideDownRotation = Surface.ROTATION_270;" in p
                  and "mUpsideDownRotation = Surface.ROTATION_180;" in p
                  and "return mUpsideDownRotation;" in p,
                  "fix-cm-display.py cm6: PhoneWindowManager lacks reverse portrait")
            check("int mSeascapeRotation = -1;" in p
                  and "mSeascapeRotation = Surface.ROTATION_180;" in p
                  and "mSeascapeRotation = Surface.ROTATION_270;" in p
                  and "case 8: // [3ds] SCREEN_ORIENTATION_REVERSE_LANDSCAPE" in p
                  and "return mSeascapeRotation;" in p,
                  "fix-cm-display.py cm6: PhoneWindowManager lacks reverse landscape")
        r2 = run_patcher(root, flavor)
        check(r2.returncode == 0, f"fix-cm-display.py {flavor} second run failed: {r2.stderr}")
        check(read(wms) == s1, f"fix-cm-display.py {flavor} is not idempotent")
        if flavor == "cm6":
            check(read(pwm) == p, "fix-cm-display.py cm6 PWM is not idempotent")

# A CM6 tree patched by the pre-reverse-landscape revision has only
# mUpsideDownRotation / case 9.  The current patcher must add the missing
# mSeascapeRotation / case 8 fragments instead of skipping the file.
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    write(root, WMS_REL, WMS_FIXTURE)
    pwm = write(root, PWM_CM6_REL, PWM_CM6_FIXTURE)
    old = pwm.read_text()
    old = old.replace("    int mPortraitRotation = -1;\n",
                      "    int mPortraitRotation = -1;\n"
                      "    int mUpsideDownRotation = -1; // [3ds] 180 deg from portrait\n")
    old = old.replace("                mLandscapeRotation = Surface.ROTATION_0;\n",
                      "                mLandscapeRotation = Surface.ROTATION_0;\n"
                      "                mUpsideDownRotation = Surface.ROTATION_270;\n")
    old = old.replace("                mLandscapeRotation = Surface.ROTATION_90;\n",
                      "                mLandscapeRotation = Surface.ROTATION_90;\n"
                      "                mUpsideDownRotation = Surface.ROTATION_180;\n")
    old = old.replace("                    return mPortraitRotation;\n",
                      "                    return mPortraitRotation;\n"
                      "                case 9: // [3ds] SCREEN_ORIENTATION_REVERSE_PORTRAIT\n"
                      "                    return mUpsideDownRotation;\n")
    pwm.write_text(old)
    scan_cmd = ["python3", str(SCRIPTS / "scan-cm-source.py"), str(root), "cm6"]
    r = subprocess.run(scan_cmd, capture_output=True, text=True)
    check(r.returncode != 0 and "mSeascapeRotation" in r.stdout,
          "scan-cm-source.py cm6 did not flag an incomplete display patch")
    r = run_patcher(root, "cm6")
    check(r.returncode == 0, f"fix-cm-display.py cm6 upgrade failed: {r.stderr}")
    p = read(pwm)
    check("int mSeascapeRotation = -1;" in p
          and "mSeascapeRotation = Surface.ROTATION_180;" in p
          and "mSeascapeRotation = Surface.ROTATION_270;" in p
          and "case 8: // [3ds] SCREEN_ORIENTATION_REVERSE_LANDSCAPE" in p
          and "return mSeascapeRotation;" in p
          and p.count("mUpsideDownRotation") == old.count("mUpsideDownRotation"),
          "fix-cm-display.py cm6 did not incrementally add reverse landscape")
    r2 = run_patcher(root, "cm6")
    check(r2.returncode == 0 and read(pwm) == p,
          "fix-cm-display.py cm6 upgrade is not idempotent")
    r = subprocess.run(scan_cmd, capture_output=True, text=True)
    check("mSeascapeRotation" not in r.stdout,
          "scan-cm-source.py cm6 still flags a completed display patch")

# Default rotmap property: short enough for Android's 31-char name limit,
# present in the shipped system.prop files for both CM flavors.
SONIC = "com.gameloft.android.GAND.GloftSOUN.EN"
for rel in ("port/userland/device/nintendo3ds/system.prop",
            "port/userland/device-cm6/ctr/system.prop"):
    prop = read(REPO / rel)
    entry = f"persist.cyano3ds.rotmap={SONIC}=reversePortrait"
    check(entry in prop, f"{rel}: default Sonic orientation override missing")
check(len("persist.cyano3ds.rotmap") <= 31,
      "persist.cyano3ds.rotmap exceeds Android's 31-char property name limit")
check(len(f"{SONIC}=reversePortrait") <= 91,
      "default rotmap value exceeds Android's 91-char property value limit")

# CM6 Camera resource overlay: libagl has no stencil config, so Camera's
# GLRootView must take the softwareGLOnly=true branch (stencil=0) instead of
# requesting stencil=4 and crashing GLSurfaceView$BaseConfigChooser.
CTR_ROOT = REPO / "port/userland/device-cm6/ctr"
BOOLS = CTR_ROOT / "overlay/packages/apps/Camera/res/values/bools.xml"
check(BOOLS.is_file(), "CM6 Camera softwareGLOnly overlay bools.xml is missing")
if BOOLS.is_file():
    bools_text = read(BOOLS)
    check(bools_text.lstrip().startswith('<?xml version="1.0" encoding="utf-8"?>'),
          "CM6 Camera bools.xml lacks the utf-8 XML declaration")
    check("libagl" in bools_text and "stencil" in bools_text,
          "CM6 Camera bools.xml lacks the libagl/no-stencil explanation")
    try:
        root = ET.fromstring(bools_text)
        val = root.findtext("bool[@name='softwareGLOnly']")
        check(root.tag == "resources" and val == "true",
              f"CM6 Camera softwareGLOnly overlay must be true (got {val!r})")
    except ET.ParseError as e:
        check(False, f"CM6 Camera bools.xml is invalid XML: {e}")
ctr_mk = read(CTR_ROOT / "ctr.mk")
check(any(line.strip() == "DEVICE_PACKAGE_OVERLAYS += device/nintendo/ctr/overlay"
          for line in ctr_mk.splitlines()),
      "CM6 ctr.mk does not register device/nintendo/ctr/overlay")
check('cp -a "$REPO/port/userland/device-cm6/ctr/."' in read(SCRIPTS / "apply-cm6-device.sh"),
      "apply-cm6-device.sh no longer copies device-cm6/ctr/ recursively")

# CM6 key character map for the kernel hid_buttons input device: without
# hid_buttons.kcm.bin, KeyCharacterMap warns and falls back to qwerty.
kcm = CTR_ROOT / "hid_buttons.kcm"
check(kcm.is_file() and kcm.stat().st_size > 0,
      "CM6 hid_buttons.kcm is missing or empty")
board_mk = read(CTR_ROOT / "AndroidBoard.mk")
check("LOCAL_SRC_FILES := hid_buttons.kcm" in board_mk
      and "BUILD_KEY_CHAR_MAP" in board_mk,
      "CM6 AndroidBoard.mk does not build hid_buttons.kcm.bin")

# Source scan fails fast when patchers were not applied.
for flavor in ("cm6", "cm7"):
    with tempfile.TemporaryDirectory() as td:
        root = pathlib.Path(td)
        write(root, WMS_REL, WMS_FIXTURE)
        write(root, "system/core/rootdir/init.rc", "on init\n    start servicemanager\n")
        write(root, "system/extras/su/activity.cpp", "int main() { return 0; }\n")
        r = subprocess.run(["python3", str(SCRIPTS / "scan-cm-source.py"),
                            str(root), flavor], capture_output=True, text=True)
        check(r.returncode != 0 and "orientation override" in r.stdout,
              f"scan-cm-source.py {flavor} does not require the display patch")

done()
