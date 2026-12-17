#!/usr/bin/env python3
# fix-cm7-theme-manager-gid.py - give com.tmobile.permission.ACCESS_DRM_THEME
#                              a gid that exists
#
# Why: stock CM7 platforms.xml maps that permission to the group name
# "theme_manager", which does not exist in AID (android_filesystem_config.h
# has no such entry and there is no /etc/group).  PackageManagerService
# resolves it with Process.getGidForName(), which returns -1 for an unknown
# name, and stores -1 as thememanager's only supplementary gid.
#
# Every fork of com.tmobile.thememanager (uid 1300, the only package granted
# the permission) then dies in the zygote child:
#
#     ActivityManager: Start proc com.tmobile.thememanager ... gids={-1}
#     dalvikvm: cannot setgroups(): Invalid argument
#     DEBUG: signal 11 (SIGSEGV), fault addr deadd00d.
#
# (Java -1 -> (gid_t)-1 -> make_kgid() is INVALID_GID -> the kernel's
# setgroups() correctly returns EINVAL; Dalvik aborts the child.)  Because
# thememanager is registered for PACKAGE_ADDED, this fired on *every* APK
# install: ~10 s broadcast timeout, a full ANR dump, and ThemeChooser
# unusable ("provider in dying process").  Same failure on every kernel;
# latent upstream bug, not a port regression.
#
# Fix: name the numeric gid the permission was always meant to have -- the
# shared-user uid 1300 (THEME_MAMANER_GUID in PackageManagerService).
# Numeric strings bypass getgrnam() in android_util_Process.cpp (atoi), so
# getGidForName("1300") returns 1300.  gids={1300} is redundant next to the
# primary gid but harmless, and keeps the permission's intent.
#
# An already-built image is patched by fix-platform-xml-gid.py (debugfs);
# this is the source counterpart so a from-source build keeps the fix.
# No /data wipe is needed for either: packages.xml does not persist gids
# for system shared-users, they are recomputed from platform.xml at every
# boot's package scan.
#
# Usage:
#   python3 port/scripts/fix-cm7-theme-manager-gid.py [CM7_DIR]
#
# Idempotent: safe to run repeatedly.

import os
import pathlib
import sys

CM7_DIR = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/p3ds/cm7"))
PLATFORM_XML = CM7_DIR / "frameworks" / "base" / "data" / "etc" / "platform.xml"

MARK = "[3ds]"

ORIGINAL = """    <!-- Permissions to read DRM-protected theme resources. -->
    <permission name="com.tmobile.permission.ACCESS_DRM_THEME" >
        <group gid="theme_manager" />
    </permission>
"""

REPLACEMENT = """    <!-- Permissions to read DRM-protected theme resources. -->
    <!-- %(mark)s "theme_manager" is not an AID group: getGidForName()
         returned -1, thememanager was forked with gids={-1} and every
         zygote child died in setgroups() EINVAL (deadd00d).  1300 is the
         shared-user uid the permission was meant to name. -->
    <permission name="com.tmobile.permission.ACCESS_DRM_THEME" >
        <group gid="1300" />
    </permission>
""" % {"mark": MARK}


def main() -> int:
    if not PLATFORM_XML.is_file():
        print("no %s" % PLATFORM_XML, file=sys.stderr)
        return 1

    s = PLATFORM_XML.read_text()
    if MARK in s and 'gid="1300"' in s:
        print("    platform.xml: already patched")
        return 0
    if ORIGINAL not in s:
        print("platform.xml: ACCESS_DRM_THEME block not found verbatim; "
              "refusing to guess", file=sys.stderr)
        return 1

    PLATFORM_XML.write_text(s.replace(ORIGINAL, REPLACEMENT, 1))
    print("    platform.xml: theme_manager group -> gid 1300")
    return 0


if __name__ == "__main__":
    sys.exit(main())
