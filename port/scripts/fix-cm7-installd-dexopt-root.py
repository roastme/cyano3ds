#!/usr/bin/env python3
# fix-cm7-installd-dexopt-root.py - let installd's dexopt child stay root
#
# Why: on this port every *non-root* dexopt dies with SIGSEGV (see
# work/2026-11-14d-dexopt-sigsegv-no-gltest.md), so installing an APK from
# inside Android fails with
#
#     installd: DexInv: --- END '/data/app/...apk' --- status=0x000b
#     installd: dexopt failed on '/data/dalvik-cache/...odex' res = 11
#
# (status 0x000b = signal 11).  The boot init works around it by pre-dexopting
# /system as root, but PackageManager's install path always goes through
# installd's fork -> setgid(uid)/setuid(uid) -> exec dexopt, which the port
# cannot do yet.  The same dexopt run as root succeeds.
#
# Until the non-root exec is understood, run the dexopt child as root:
#
#     if (pid == 0) {
#         /* child -- drop privileges before continuing */
#         setgid(uid); setuid(uid);
#
# becomes
#
#     if (pid == 0) {
#         /* [3ds] dexopt child stays root: a non-root dexopt SIGSEGVs */
#         setgid(0); setuid(0);
#
# The odex file is created and chown()ed by the parent *before* the fork
# (fchown(odex_fd, AID_SYSTEM, uid)), and the parent restores its mode with
# fchmod(), so the resulting odex is still system:<uid> 0640/0644 and readable
# by the app.  Nothing else in installd changes.
#
# The already-built /system/bin/installd is patched offline by
# port/scripts/fix-installd.sh (same two instruction sites, `movs r0,#0`).
#
# Usage:
#   python3 port/scripts/fix-cm7-installd-dexopt-root.py [CM7_DIR]
#
# Idempotent: safe to run repeatedly.

import os
import pathlib
import sys

CM7_DIR = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/p3ds/cm7"))
COMMANDS_C = CM7_DIR / "frameworks" / "base" / "cmds" / "installd" / "commands.c"

MARK = "[3ds]"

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
         * read it.  See port/scripts/fix-installd.sh. */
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
        print("fix-cm7-installd: no such file: %s" % COMMANDS_C, file=sys.stderr)
        return 1
    s = COMMANDS_C.read_text()
    if MARK in s:
        print("fix-cm7-installd: already patched")
        return 0
    n = s.count(ORIGINAL)
    if n != 1:
        print("fix-cm7-installd: expected 1 dexopt child block, found %d "
              "(CM7 tree changed?)" % n, file=sys.stderr)
        return 1
    COMMANDS_C.write_text(s.replace(ORIGINAL, REPLACEMENT % {"mark": MARK}))
    print("fix-cm7-installd: dexopt child now runs as root (setgid/setuid 0)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
