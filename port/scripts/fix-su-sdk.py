#!/usr/bin/env python3
# fix-su-sdk.py - force a modern SDK level in su's activity.cpp (CM6/CM7).
#
# su's send_intent() reads ro.build.version.sdk with property_get() and
# builds the Superuser REQUEST intent parcel for the activity service:
# below SDK 4 there is no package name, below SDK 7 no Eclair selector.
# On this port a process that was not started by zygote (a root shell, an
# init script, anything exec'd from there) cannot read the property area
# at all, so property_get() returns "" and the parcel is built as a
# Cupcake-era one.  A Gingerbread ActivityManager reads that misaligned
# by 8 bytes, logs "readBundle: bad magic number", NPEs in
# ComponentName.hashCode() and the broadcast never reaches the
# Superuser app -- su then hangs in the binder transaction and denies.
#
# Nothing below Eclair is supported by these images, so force sdk >= 7
# after the property read.  This is the source counterpart of the old
# binary su patch; apply-cm6-device.sh / apply-cm7-device.sh run it
# before `make`, so a from-source su carries the fix.  No post-build
# binary patching.
#
# A locally hand-edited tree (the manual CM6 edit that carries a
# "Cyano3DS:" comment and the same forced line) is recognised and left
# byte-identical.
#
# Usage:
#   python3 port/scripts/fix-su-sdk.py <CM_DIR>   # CM6 or CM7 source tree
#
# Idempotent: safe to run repeatedly.  Refuses unknown/changed source.

import pathlib
import sys

if len(sys.argv) != 2:
    print("usage: fix-su-sdk.py <CM6|CM7 source tree>", file=sys.stderr)
    raise SystemExit(2)

CM_DIR = pathlib.Path(sys.argv[1])
ACTIVITY_CPP = CM_DIR / "system" / "extras" / "su" / "activity.cpp"

MARK = "[3ds] force modern sdk"
ANCHOR = "int sdk_version = atoi(sdk_version_prop);"
FORCED = "if (sdk_version < 7) sdk_version = 10;"

INSERT = (
    "\n"
    "    /* [3ds] force modern sdk: a non-zygote process cannot read the\n"
    "     * property area on this port, so the property_get() above\n"
    "     * returned \"\".  Nothing below Eclair is supported here;\n"
    "     * never build a Cupcake-era intent parcel. */\n"
    "    if (sdk_version < 7) sdk_version = 10;"
)


def main() -> int:
    if not ACTIVITY_CPP.is_file():
        raise SystemExit("no su activity.cpp at %s (wrong CM_DIR?)"
                         % ACTIVITY_CPP)
    s = ACTIVITY_CPP.read_text()
    if MARK in s and FORCED in s:
        print("    su activity.cpp: already patched (%s)" % MARK)
        return 0
    # Manually edited tree (local CM6): Cyano3DS comment + forced line.
    if "Cyano3DS:" in s and FORCED in s:
        print("    su activity.cpp: manual Cyano3DS edit already present, "
              "left untouched")
        return 0
    # Hand edit without either comment: functionally already patched.
    if FORCED in s:
        print("    su activity.cpp: sdk already forced, left untouched")
        return 0
    if s.count(ANCHOR) != 1:
        raise SystemExit(
            "expected exactly one '%s' in %s, found %d - refusing to guess"
            % (ANCHOR, ACTIVITY_CPP, s.count(ANCHOR)))
    ACTIVITY_CPP.write_text(s.replace(ANCHOR, ANCHOR + INSERT, 1))
    print("    su activity.cpp: forced modern sdk after property read")
    return 0


if __name__ == "__main__":
    sys.exit(main())
