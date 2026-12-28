#!/usr/bin/env python3
# fix-cm7-theme-manager-gid.py - give com.tmobile.permission.ACCESS_DRM_THEME
#                              a gid that exists
#
# Stock CM7 platforms.xml maps that permission to the group name
# "theme_manager", which does not exist in AID (android_filesystem_config.h
# has no such entry and there is no /etc/group).  PackageManagerService
# resolves it with Process.getGidForName(), which returns -1 for an unknown
# name, and stores -1 as thememanager's only supplementary gid.
#
# Every fork of com.tmobile.thememanager (uid 1300, the only package granted
# the permission) then dies in setgroups(): Java -1 -> (gid_t)-1 ->
# INVALID_GID -> EINVAL, and Dalvik aborts the child. PACKAGE_ADDED makes
# that fire on every install. Latent upstream bug, not a port regression.
#
# Name the numeric gid the permission was meant to have -- the
# shared-user uid 1300 (THEME_MAMANER_GUID in PackageManagerService).
# Numeric strings bypass getgrnam() in android_util_Process.cpp (atoi), so
# getGidForName("1300") returns 1300.  gids={1300} is redundant next to the
# primary gid but harmless, and keeps the permission's intent.
#
# Source-only fix: apply-cm7-device.sh runs this before `make`, so a
# from-source build keeps the fix.  There is no post-build image
# patching.  No /data wipe is needed: packages.xml does not persist
# gids for system shared-users, they are recomputed from platform.xml
# at every boot's package scan.
#
# Usage:
# CM7 tree: pass as arg 1, or set $CM7_DIR / $CM_DIR, or run from the tree root (CWD).
#   python3 port/scripts/fix-cm7-theme-manager-gid.py [CM7_DIR]
#
# Idempotent: safe to run repeatedly.

import os
import pathlib
import sys

def cm7_dir() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ('CM7_DIR', 'CM_DIR'):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()



CM7_DIR = cm7_dir()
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
