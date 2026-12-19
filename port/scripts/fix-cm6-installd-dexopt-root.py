#!/usr/bin/env python3
# fix-cm6-installd-dexopt-root.py - let installd's dexopt child stay root
#
# CM6 (Froyo) has the same dexopt child as CM7:
#
#     pid = fork();
#     if (pid == 0) {
#         /* child -- drop privileges before continuing */
#         setgid(uid); setuid(uid);
#
# On this port a non-root dexopt dies with SIGSEGV (status 0x000b), so an APK
# installed from inside Android fails.  The boot init works around it by
# pre-dexopting /system as root; with a persistent ext4 /data that workaround
# can be retired, but only once installd's own dexopt can run.  Run the child
# as root, exactly as port/scripts/fix-cm7-installd-dexopt-root.py does:
#
#     setgid(0); setuid(0);
#
# The odex file is created and chown()ed to system:<uid> by the parent *before*
# the fork, so the resulting odex is still readable by the app.
#
# Source-only fix: apply-cm6-device.sh runs this before `make`, so a
# from-source installd carries the change (and the marker below) in the
# first place.  There is no post-build binary patching.
#
# Usage:
#   python3 port/scripts/fix-cm6-installd-dexopt-root.py [CM6_DIR]
#
# Idempotent: safe to run repeatedly.

import os
import pathlib
import sys

CM6_DIR = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else
                       os.path.expanduser("~/p3ds/cm6/src"))
COMMANDS_C = CM6_DIR / "frameworks" / "base" / "cmds" / "installd" / "commands.c"

MARK = "[3ds]"

# Froyo's block is byte-identical to CM7's (same comment, same LOGE lines).
ORIGINAL = """    pid = fork();
    if (pid == 0) {
        /* child -- drop privileges before continuing */
        if (setgid(uid) != 0) {
            LOGE("setgid(%d) failed during dexopt\\n", uid);
            exit(64);
        }
        if (setuid(uid) != 0) {
            LOGE("setuid(%d) during dexopt\\n", uid);
            exit(65);
        }
"""

REPLACEMENT = """    pid = fork();
    if (pid == 0) {
        /* %(mark)s dexopt child keeps root: on this port a non-root dexopt
         * dies with SIGSEGV (status 0x000b), so every install from inside
         * Android failed.  The odex file itself is created and chown()ed to
         * system:<uid> by the parent before this fork, so the app can still
         * read it.  Source fix: fix-cm6-installd-dexopt-root.py. */
        if (setgid(0) != 0) {
            LOGE("setgid(0) failed during dexopt\\n");
            exit(64);
        }
        if (setuid(0) != 0) {
            LOGE("setuid(0) during dexopt\\n");
            exit(65);
        }
"""


def main() -> int:
    if not COMMANDS_C.is_file():
        print("fix-cm6-installd: no such file: %s" % COMMANDS_C, file=sys.stderr)
        return 1
    s = COMMANDS_C.read_text()
    if MARK in s:
        print("fix-cm6-installd: already patched")
        return 0
    n = s.count(ORIGINAL)
    if n != 1:
        print("fix-cm6-installd: expected 1 dexopt child block, found %d "
              "(CM6 tree changed?)" % n, file=sys.stderr)
        return 1
    COMMANDS_C.write_text(s.replace(ORIGINAL, REPLACEMENT % {"mark": MARK}))
    print("fix-cm6-installd: dexopt child now runs as root (setgid/setuid 0)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
