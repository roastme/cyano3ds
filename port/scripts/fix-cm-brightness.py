#!/usr/bin/env python3
# fix-cm-brightness.py - disarm the lights HAL's boot brightness override when
#                        the user changes brightness through CM7/CM6
#
# The initramfs hands the user's per-panel brightness (CYANO3DS/brightness*
# card flags or Settings.System cyano3ds_brightness*) to lights.c before
# Android starts.  PowerManagerService then applies stock screen_brightness a
# few seconds into boot; lights.c honours the handoff instead of raising a
# panel the user set low (e.g. 1 -> 102).  To keep CM7's own brightness slider
# authoritative once the user actually moves it, setBacklightBrightness()
# sets sys.cyano3ds.brightness_user=1 (a per-boot system property).  The HAL
# sees the property, clears the boot override, and both panels follow CM7
# normally again.  setBacklightBrightness() is the user-facing entry point
# (Settings slider, SystemUI brightness controls, `service call power 17`);
# PowerManagerService's internal boot/dim/wake path never calls it.
#
# Usage:
#   python3 port/scripts/fix-cm-brightness.py <CM6|CM7_DIR> <cm6|cm7>
#
# Idempotent ([3ds] marker); refuses missing/ambiguous anchors and writes
# nothing when any check fails.

import pathlib
import sys

MARK = "[3ds] user brightness change"
PMS_REL = "frameworks/base/services/java/com/android/server/PowerManagerService.java"

ANCHOR = (
    "    public void setBacklightBrightness(int brightness) {\n"
    "        mContext.enforceCallingOrSelfPermission(android.Manifest.permission.DEVICE_POWER, null);\n"
)

INSERT = (
    "        // [3ds] user brightness change: disarm the lights HAL's one-shot\n"
    "        // boot brightness override so the Settings slider drives both panels.\n"
    "        if (!\"1\".equals(android.os.SystemProperties.get(\n"
    "                \"sys.cyano3ds.brightness_user\", \"\"))) {\n"
    "            android.os.SystemProperties.set(\"sys.cyano3ds.brightness_user\", \"1\");\n"
    "        }\n"
)


def fail(message):
    raise SystemExit("fix-cm-brightness: %s" % message)


def main():
    if len(sys.argv) != 3 or sys.argv[2] not in ("cm6", "cm7"):
        fail("usage: fix-cm-brightness.py <CM_DIR> <cm6|cm7>")
    cm_dir = pathlib.Path(sys.argv[1])
    p = cm_dir / PMS_REL
    if not p.is_file():
        fail("missing %s (wrong CM_DIR?)" % p)
    text = p.read_text(errors="replace")
    if MARK in text:
        print("    %s: already patched" % PMS_REL)
        return 0
    hits = text.count(ANCHOR)
    if hits != 1:
        fail("%s: expected exactly one setBacklightBrightness anchor, found %d"
             % (PMS_REL, hits))
    p.write_text(text.replace(ANCHOR, ANCHOR + INSERT, 1))
    print("    %s: wrote" % PMS_REL)
    return 0


if __name__ == "__main__":
    sys.exit(main())
