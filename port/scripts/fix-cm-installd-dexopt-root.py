#!/usr/bin/env python3
# fix-cm-installd-dexopt-root.py - let installd's dexopt child stay root
#
# Shared by CM6 (Froyo) and CM7.2 (Gingerbread): both have the same dexopt
# child in frameworks/base/cmds/installd/commands.c:
#
#     pid = fork();
#     if (pid == 0) {
#         /* child -- drop privileges before continuing */
#         setgid(uid); setuid(uid);
#
# On this port every *non-root* dexopt dies with SIGSEGV (installd reports
# status 0x000b); the same dexopt run as root succeeds.  PackageManager's
# install path always goes through installd's fork -> setgid/setuid -> exec
# dexopt, so run the child as root instead:
#
#     if (pid == 0) {
#         /* [3ds] dexopt child keeps root: a non-root dexopt SIGSEGVs */
#         setgid(0); setuid(0);
#
# The odex file is created and chown()ed by the parent *before* the fork
# (fchown(odex_fd, AID_SYSTEM, uid)), and the parent restores its mode with
# fchmod(), so the resulting odex is still system:<uid> 0640/0644 and readable
# by the app.  Nothing else in installd changes.  With a persistent ext4 /data
# the boot init may skip its root pre-dexopt once installd's own dexopt works.
#
# Source-only fix: apply-cm6-device.sh / apply-cm7-device.sh run this before
# `make`, so a from-source installd carries the change in the first place.
# There is no post-build binary patching.
#
# Usage:
#   python3 port/scripts/fix-cm-installd-dexopt-root.py CM_DIR
#   (CM_DIR may also come from $CM_DIR / $CM6_DIR / $CM7_DIR, or from CWD)
#
# Idempotent: safe to run repeatedly.

import os
import pathlib
import sys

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
         * read it.  Source fix: fix-cm-installd-dexopt-root.py. */
        if (setgid(0) != 0) {
            LOGE("setgid(0) failed during dexopt\\n");
            exit(64);
        }
        if (setuid(0) != 0) {
            LOGE("setuid(0) during dexopt\\n");
            exit(65);
        }
"""


def cm_dir() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ("CM_DIR", "CM6_DIR", "CM7_DIR"):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()


def main() -> int:
    commands_c = cm_dir() / "frameworks" / "base" / "cmds" / "installd" / "commands.c"
    if not commands_c.is_file():
        print("fix-cm-installd: no such file: %s (pass CM_DIR as argument)" %
              commands_c, file=sys.stderr)
        return 1
    s = commands_c.read_text()
    if MARK in s:
        print("fix-cm-installd: already patched")
        return 0
    n = s.count(ORIGINAL)
    if n != 1:
        print("fix-cm-installd: expected 1 dexopt child block, found %d "
              "(CM tree changed?)" % n, file=sys.stderr)
        return 1
    commands_c.write_text(s.replace(ORIGINAL, REPLACEMENT % {"mark": MARK}))
    print("fix-cm-installd: dexopt child now runs as root (setgid/setuid 0)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
