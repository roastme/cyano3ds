#!/usr/bin/env python3
# fix-cm6-packages-timestamp.py - keep CM6's PackageManager alive on
#                                  packages.xml from another Android version.
#
# Froyo's PackageManagerService reads a package's last-modified timestamp from
# the "ts" attribute in /data/system/packages.xml (and packages-backup.xml).
# An install that keeps /data across a CM7 (Gingerbread, API 10) -> CM6
# (Froyo, API 8) switch has CM7's packages.xml, which stores ft/it/ut instead
# of ts.  readPackageLP() then calls setTimeStamp(timeStamp, null), making
# PackageSettingBase.timeStampString null; after scanning, writeLP() passes
# getTimeStampStr() to FastXmlSerializer.attribute(), which dereferences it in
# escapeAndAppendString() and throws NullPointerException.  The core service
# "PackageManager" fails to start, every dependent service fails, and
# system_server dies in a loop before the launcher appears.
#
# Keep the timestamp string non-null at the setter, the single place all the
# XML readers feed it.  Usage: fix-cm6-packages-timestamp.py [CM6_DIR]
# CM6 tree: pass as arg 1, or set $CM6_DIR / $CM_DIR, or run from the tree root (CWD).
# Idempotent.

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
SRC = CM6_DIR / "frameworks/base/services/java/com/android/server/PackageManagerService.java"

OLD = """        public void setTimeStamp(long newStamp, String newStampStr) {
            timeStamp = newStamp;
            timeStampString = newStampStr;
        }
"""

NEW = """        public void setTimeStamp(long newStamp, String newStampStr) {
            timeStamp = newStamp;
            /* [3ds] package settings from another Android version (for example
             * CM7's packages.xml) can omit ts=.  Never leave timeStampString
             * null: writePackage() passes it to FastXmlSerializer.attribute(),
             * which calls string.length() and crashed system_server at boot. */
            timeStampString = newStampStr != null
                    ? newStampStr : Long.toString(newStamp);
        }
"""

MARKER = "[3ds] package settings from another Android version"


def main() -> int:
    if not SRC.is_file():
        print("missing %s" % SRC, file=sys.stderr)
        return 1
    s = SRC.read_text()
    if MARKER in s:
        print("    PackageManagerService.java: timestamp patch already applied")
        return 0
    if s.count(OLD) != 1:
        print("cannot find unique PackageSettingBase.setTimeStamp(long, String) in %s" % SRC,
              file=sys.stderr)
        return 1
    SRC.write_text(s.replace(OLD, NEW, 1))
    print("    PackageManagerService.java: null ts= from foreign packages.xml kept non-null")
    return 0


if __name__ == "__main__":
    sys.exit(main())
