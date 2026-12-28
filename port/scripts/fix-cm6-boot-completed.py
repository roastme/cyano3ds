#!/usr/bin/env python3
# fix-cm6-boot-completed.py - publish sys.boot_completed=1 in CM6/Froyo.
#
# The 3DS bring-up init mounts the SD card before Android starts, so MountService
# never emits ACTION_MEDIA_MOUNTED itself.  init.rc's media_mounted oneshot waits
# for `on property:sys.boot_completed=1` (CM7/Gingerbread's
# ActivityManagerService.finishBooting() sets it).  Froyo's AMS does not:
# android.policy.jar sets dev.bootcomplete=1 too early, during
# PhoneWindowManager.systemReady() before AMS.systemReady()/MediaProvider are
# ready, so triggering the media scan on that property would lose the broadcast
# ("Attempt to launch receivers ... before boot completion").
#
# Set sys.boot_completed=1 in CM6's finishBooting() right before broadcasting
# ACTION_BOOT_COMPLETED, matching CM7 and keeping the shared init.rc trigger
# unchanged.  Idempotent.
#
# Usage: fix-cm6-boot-completed.py [CM6_DIR]
# CM6 tree: pass as arg 1, or set $CM6_DIR / $CM_DIR, or run from the tree root (CWD).

import os
import pathlib
import sys

def cm6_dir() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ('CM6_DIR', 'CM_DIR'):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()



CM6_DIR = cm6_dir()
SRC = CM6_DIR / "frameworks/base/services/java/com/android/server/am/ActivityManagerService.java"

MARKER = "// [3ds] publish sys.boot_completed before ACTION_BOOT_COMPLETED"
OLD = """            if (mFactoryTest != SystemServer.FACTORY_TEST_LOW_LEVEL) {
                // Tell anyone interested that we are done booting!
                broadcastIntentLocked(null, null,
                        new Intent(Intent.ACTION_BOOT_COMPLETED, null),
"""
NEW = """            if (mFactoryTest != SystemServer.FACTORY_TEST_LOW_LEVEL) {
                """ + MARKER + """
                // Froyo's dev.bootcomplete is set before AMS.systemReady(), so
                // the init.rc media_mounted oneshot must wait for this property
                // instead (matching CM7's finishBooting()).
                SystemProperties.set("sys.boot_completed", "1");
                // Tell anyone interested that we are done booting!
                broadcastIntentLocked(null, null,
                        new Intent(Intent.ACTION_BOOT_COMPLETED, null),
"""


def main() -> int:
    s = SRC.read_text()
    if MARKER in s:
        print("    ActivityManagerService.java: sys.boot_completed already patched")
        return 0
    if OLD not in s:
        print(f"cannot find finishBooting ACTION_BOOT_COMPLETED block in {SRC}", file=sys.stderr)
        return 1
    SRC.write_text(s.replace(OLD, NEW, 1))
    print("    ActivityManagerService.java: sys.boot_completed=1 in finishBooting()")
    return 0


if __name__ == "__main__":
    sys.exit(main())
