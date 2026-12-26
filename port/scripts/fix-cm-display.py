#!/usr/bin/env python3
# fix-cm-display.py - per-package display orientation override for legacy games
#
# Sonic Unleashed v3.1.2 (com.gameloft.android.GAND.GloftSOUN.EN) declares
# screenOrientation=portrait in its manifest but renders its own 90-degree
# rotated buffer.  On the 3DS the natural panel is 320x240 landscape, so CM's
# PhoneWindowManager maps portrait to ROTATION_90; combined with the game's
# internal rotation the UI comes out 180 degrees upside-down (GitHub issue #12).
# Rotating the whole display 180 degrees globally (ro.sf.hwrotation=180 or
# swapping mPortraitRotation/mUpsideDownRotation) would break every other app,
# so add a generic, per-package orientation override in WindowManagerService:
#
#   persist.cyano3ds.rotmap=<pkg>=<mode>[,<pkg>=<mode>...]
#
# where <mode> is reversePortrait, portrait, reverseLandscape or landscape.
# The default in system.prop maps Sonic's package to reversePortrait, which
# selects ROTATION_270 instead of ROTATION_90 for that app (exactly 180
# degrees) while leaving every other app untouched.  Because it is a persist
# property, users can add/remove overrides with setprop without rebuilding.
#
# Idempotent via the "[3ds] per-package orientation override" marker.
#
# Usage:
#   python3 port/scripts/fix-cm-display.py <CM_DIR> <cm6|cm7>

import pathlib
import sys

MARKER = "[3ds] per-package orientation override"
WMS = "frameworks/base/services/java/com/android/server/WindowManagerService.java"
PWM_CM6 = ("frameworks/policies/base/phone/com/android/internal/policy/impl/"
           "PhoneWindowManager.java")


def wms_helper(cm6):
    """Java helper inserted into WindowManagerService.

    Froyo's ActivityInfo has no REVERSE_PORTRAIT/REVERSE_LANDSCAPE constants,
    so cm6 uses the Gingerbread numeric values (9 and 8) directly.
    """
    if cm6:
        rev_p = "9 /* SCREEN_ORIENTATION_REVERSE_PORTRAIT */"
        rev_l = "8 /* SCREEN_ORIENTATION_REVERSE_LANDSCAPE */"
    else:
        rev_p = "ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT"
        rev_l = "ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE"
    return f"""    /* {MARKER}: a few legacy (targetSdk <= 5) games declare portrait and
     * rotate their own canvas, so on the 3DS natural-landscape panel they
     * come out 180 degrees inverted.  Allow a per-package orientation
     * override from persist.cyano3ds.rotmap without rotating the whole
     * system or patching APKs. */
    private int cyano3dsOrientationOverrideLocked(int req) {{
        String spec = SystemProperties.get("persist.cyano3ds.rotmap", "");
        if (spec == null || spec.length() == 0
                || req == ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED) {{
            return req;
        }}
        String pkg = null;
        for (int i = mAppTokens.size() - 1; i >= 0; i--) {{
            AppWindowToken wtoken = mAppTokens.get(i);
            if (wtoken.hidden || wtoken.hiddenRequested || wtoken.willBeHidden) {{
                continue;
            }}
            for (int j = wtoken.allAppWindows.size() - 1; j >= 0; j--) {{
                WindowState ws = wtoken.allAppWindows.get(j);
                if (ws.mAttrs != null && ws.mAttrs.packageName != null) {{
                    pkg = ws.mAttrs.packageName;
                    break;
                }}
            }}
            if (pkg != null) {{
                break;
            }}
        }}
        if (pkg == null) {{
            return req;
        }}
        for (String entry : spec.split(",")) {{
            String[] kv = entry.trim().split("=");
            if (kv.length != 2 || !kv[0].trim().equals(pkg)) {{
                continue;
            }}
            String mode = kv[1].trim();
            int mapped = req;
            if ("reversePortrait".equals(mode)
                    && req == ActivityInfo.SCREEN_ORIENTATION_PORTRAIT) {{
                mapped = {rev_p};
            }} else if ("portrait".equals(mode) && req == {rev_p}) {{
                mapped = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT;
            }} else if ("reverseLandscape".equals(mode)
                    && req == ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE) {{
                mapped = {rev_l};
            }} else if ("landscape".equals(mode) && req == {rev_l}) {{
                mapped = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE;
            }}
            if (mapped != req) {{
                Slog.i(TAG, "{MARKER}: " + pkg + ": " + req + " -> " + mapped);
            }}
            return mapped;
        }}
        return req;
    }}

"""


def patch_wms(cm_dir, cm6):
    p = cm_dir / WMS
    s = p.read_text()
    if MARKER in s:
        print(f"    {WMS}: orientation override already present")
        return
    old = ("    int computeForcedAppOrientationLocked() {\n"
           "        int req = getOrientationFromWindowsLocked();\n"
           "        if (req == ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED) {\n"
           "            req = getOrientationFromAppTokensLocked();\n"
           "        }\n"
           "        return req;\n"
           "    }\n")
    if old not in s or s.count(old) != 1:
        raise SystemExit(f"error: {p}: computeForcedAppOrientationLocked not found")
    new = wms_helper(cm6) + old.replace(
        "        return req;\n",
        "        return cyano3dsOrientationOverrideLocked(req);\n", 1)
    p.write_text(s.replace(old, new, 1))
    print(f"    {WMS}: per-package orientation override applied")


def _insert_once(s, anchor, addition, path, label):
    """Insert ``addition`` after ``anchor`` unless already present."""
    if addition in s:
        return s, False
    if s.count(anchor) != 1:
        raise SystemExit(f"error: {path}: {label} not found")
    return s.replace(anchor, anchor + addition, 1), True


def patch_pwm_cm6(cm_dir):
    """Froyo's policy has no 180-degree portrait/landscape rotation at all.

    Apply the reverse-portrait and reverse-landscape fragments incrementally so
    a tree patched by an older revision (mUpsideDownRotation only) gains the
    missing mSeascapeRotation / case 8 instead of being skipped as "patched".
    """
    p = cm_dir / PWM_CM6
    s = p.read_text()

    up_field = "    int mUpsideDownRotation = -1; // [3ds] 180 deg from portrait\n"
    sea_field = "    int mSeascapeRotation = -1; // [3ds] 180 deg from landscape\n"
    up_270 = "                mUpsideDownRotation = Surface.ROTATION_270;\n"
    sea_180 = "                mSeascapeRotation = Surface.ROTATION_180;\n"
    up_180 = "                mUpsideDownRotation = Surface.ROTATION_180;\n"
    sea_270 = "                mSeascapeRotation = Surface.ROTATION_270;\n"
    up_case = ("                case 9: // [3ds] SCREEN_ORIENTATION_REVERSE_PORTRAIT\n"
               "                    return mUpsideDownRotation;\n")
    sea_case = ("                case 8: // [3ds] SCREEN_ORIENTATION_REVERSE_LANDSCAPE\n"
                "                    return mSeascapeRotation;\n")

    old_field = "    int mPortraitRotation = -1;\n"
    a0 = ("            if (d.getWidth() > d.getHeight()) {\n"
          "                mPortraitRotation = Surface.ROTATION_90;\n"
          "                mLandscapeRotation = Surface.ROTATION_0;\n")
    a90 = ("            } else {\n"
           "                mPortraitRotation = Surface.ROTATION_0;\n"
           "                mLandscapeRotation = Surface.ROTATION_90;\n")
    old_case = ("                case ActivityInfo.SCREEN_ORIENTATION_PORTRAIT:\n"
                "                    //always return portrait if orientation set to portrait\n"
                "                    return mPortraitRotation;\n")
    if old_case not in s:
        # Tolerate a variant without the upstream comment.
        old_case = ("                case ActivityInfo.SCREEN_ORIENTATION_PORTRAIT:\n"
                    "                    return mPortraitRotation;\n")

    edits = []
    s, done = _insert_once(s, old_field, up_field, p, "mPortraitRotation field")
    edits.append(done)
    s, done = _insert_once(s, up_field if up_field in s else old_field,
                           sea_field, p, "mUpsideDownRotation field")
    edits.append(done)
    s, done = _insert_once(s, a0, up_270, p, "rotation init (wide display)")
    edits.append(done)
    s, done = _insert_once(s, a90, up_180, p, "rotation init (tall display)")
    edits.append(done)
    s, done = _insert_once(s, a0 + up_270 if up_270 in s else a0,
                           sea_180, p, "rotation init (wide display)")
    edits.append(done)
    s, done = _insert_once(s, a90 + up_180 if up_180 in s else a90,
                           sea_270, p, "rotation init (tall display)")
    edits.append(done)
    s, done = _insert_once(s, old_case, up_case, p, "portrait rotation case")
    edits.append(done)
    s, done = _insert_once(s, old_case + up_case if up_case in s else old_case,
                           sea_case, p, "reverse portrait rotation case")
    edits.append(done)

    if any(edits):
        p.write_text(s)
        print(f"    {PWM_CM6}: reverse portrait/landscape rotation applied")
    else:
        print(f"    {PWM_CM6}: reverse portrait/landscape rotation already present")


def main():
    if len(sys.argv) != 3 or sys.argv[2] not in ("cm6", "cm7"):
        print("usage: fix-cm-display.py <CM_DIR> <cm6|cm7>", file=sys.stderr)
        return 2
    cm_dir = pathlib.Path(sys.argv[1])
    cm6 = sys.argv[2] == "cm6"
    patch_wms(cm_dir, cm6)
    if cm6:
        patch_pwm_cm6(cm_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
