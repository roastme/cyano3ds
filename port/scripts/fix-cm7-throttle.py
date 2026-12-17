#!/usr/bin/env python3
# fix-cm7-throttle.py - ThrottleService must not kill system_server
#
# Why: after a system_server restart, ThrottleService.DataRecorder's
# constructor calls getDataFile(), which calls
# TelephonyManager.getSubscriberId() before the phone process is up.
# On this port that throws SecurityException (READ_PHONE_STATE check),
# uncaught, and system_server dies in its own init -- then the *next*
# system_server crashes the same way in onRebootRecovery(): a crash
# loop after any watchdog kill (Dec 11 restart #2 died exactly there).
#
# Fix: wrap both getSubscriberId() calls (getDataFile and
# checkForSubscriberId) in catch (SecurityException) and treat it as
# "no IMSI yet" (the MRU data file / early return the code already has
# for a null IMSI).  Identical change to the one living in the cm7.mp
# image tree's cm7-src; this script is the repo counterpart so a fresh
# CM7 tree keeps it.  The already-built /system/framework/services.jar
# is patched offline by fix-throttle-services.py (baksmali/smali);
# this is the source side.
#
# Usage:
#   python3 port/scripts/fix-cm7-throttle.py [CM7_DIR]
#
# Idempotent: safe to run repeatedly.

import os
import pathlib
import sys

CM7_DIR = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/p3ds/cm7"))
THROTTLE = (CM7_DIR / "frameworks" / "base" / "services" / "java" /
            "com" / "android" / "server" / "ThrottleService.java")

MARK = "[3ds]"

SITE1_ORIGINAL = "            String mImsi = mTelephonyManager.getSubscriberId();\n"
SITE1_REPLACEMENT = """            // %(mark)s getSubscriberId() may throw SecurityException on this
            // port (permission check races phone-process startup after a
            // system_server restart); an uncaught throw here kills the
            // system process from DataRecorder's constructor. Treat it
            // like "no IMSI yet".
            String mImsi = null;
            try {
                mImsi = mTelephonyManager.getSubscriberId();
            } catch (SecurityException e) {
                Slog.w(TAG, "getSubscriberId denied, using MRU file");
            }
""" % {"mark": MARK}

SITE2_ANCHOR = """        private void checkForSubscriberId() {
            if (mImsi != null) return;

"""
SITE2_CALL = "            mImsi = mTelephonyManager.getSubscriberId();\n"
SITE2_REPLACEMENT = """            // [3ds] see getDataFile(): never let this kill system_server.
            try {
                mImsi = mTelephonyManager.getSubscriberId();
            } catch (SecurityException e) {
                Slog.w(TAG, "getSubscriberId denied");
                return;
            }
"""


def main() -> int:
    if not THROTTLE.is_file():
        print("no %s" % THROTTLE, file=sys.stderr)
        return 1

    s = THROTTLE.read_text()
    if "getSubscriberId() may throw SecurityException" in s:
        print("    ThrottleService.java: already patched")
        return 0

    if s.count(SITE1_ORIGINAL) != 1:
        print("ThrottleService.java: getDataFile call site not found "
              "exactly once; refusing" % "", file=sys.stderr)
        return 1
    if SITE2_ANCHOR not in s or s.count(SITE2_CALL) != 1:
        print("ThrottleService.java: checkForSubscriberId call site not "
              "found exactly once; refusing", file=sys.stderr)
        return 1

    s = s.replace(SITE1_ORIGINAL, SITE1_REPLACEMENT, 1)
    s = s.replace(SITE2_ANCHOR + SITE2_CALL, SITE2_ANCHOR + SITE2_REPLACEMENT, 1)
    THROTTLE.write_text(s)
    print("    ThrottleService.java: both getSubscriberId() calls are "
          "SecurityException-proof")
    return 0


if __name__ == "__main__":
    sys.exit(main())
