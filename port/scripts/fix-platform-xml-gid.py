#!/usr/bin/env python3
# fix-platform-xml-gid.py - give ACCESS_DRM_THEME the numeric gid 1300 in an
#                           already-built /system image
#
# The image-side companion of fix-cm7-theme-manager-gid.py (see that
# script for the full story): stock platform.xml maps
# com.tmobile.permission.ACCESS_DRM_THEME to the nonexistent AID group
# "theme_manager", getGidForName() returns -1, and thememanager's zygote
# children abort in setgroups() with gids={-1} -- firing on every APK
# install (PACKAGE_ADDED -> ThemePackageReceiver) and killing ThemeChooser.
#
# Rewrites that one attribute in /etc/permissions/platform.xml inside the
# image (debugfs), restoring the stock file's mode/ownership afterwards.
# Idempotent; an image whose platform.xml already reads gid="1300" is
# left untouched.  Unknown/absent platform.xml is refused, mirroring
# fix-installd.sh's "refuse what it does not recognise".
#
# Usage:
#   python3 port/scripts/fix-platform-xml-gid.py <image> [<image> ...]
#   <image> may be a bare /system image (path /etc/permissions/platform.xml)
#   or an ext4 partition with the full layout (/system/etc/permissions/...).
#   Do NOT run this against a mounted filesystem; unmount first.

import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

OLD = b'<group gid="theme_manager" />'
NEW = b'<group gid="1300" />'


def run(*args):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE).stdout


def debugfs(image, *cmds, write=False):
    for cmd in cmds:
        run("debugfs", *(["-w"] if write else []), image, "-R", cmd)


def find_path(image):
    for path in ("/etc/permissions/platform.xml",
                 "/system/etc/permissions/platform.xml"):
        try:
            out = run("debugfs", image, "-R", "stat %s" % path)
        except subprocess.CalledProcessError:
            continue
        if b"Inode:" in out:
            return path
    raise RuntimeError("no platform.xml in image")


def dump(image, path, dest):
    debugfs(image, "dump %s %s" % (path, dest))
    if not os.path.isfile(dest):
        raise RuntimeError("debugfs did not dump %s" % path)


def stat(image, path):
    text = run("debugfs", image, "-R", "stat %s" % path).decode("utf-8", "replace")

    def field(name, base=10):
        m = re.search(r"%s:\s+(\d+)" % name, text)
        if not m:
            raise RuntimeError("cannot read %s of %s from debugfs" % (name, path))
        return int(m.group(1), base)

    return field("Mode", 8), field("User"), field("Group")


def patch_image(image, tmp):
    path = find_path(image)
    src = tmp / "platform.xml"
    dump(image, path, src)
    data = src.read_bytes()
    mode, uid, gid = stat(image, path)

    if OLD not in data:
        if NEW in data:
            print("fix-platform-xml-gid: %s: already patched [%s]" %
                  (image, path), flush=True)
            return
        raise RuntimeError("neither theme_manager nor 1300 gid found; refusing")

    patched = tmp / "platform.xml.new"
    patched.write_bytes(data.replace(OLD, NEW, 1))

    # debugfs write creates a fresh inode; restore the stock metadata
    # (the CM7 image ships platform.xml as 0664, uid/gid 1001/1001).
    debugfs(image, "rm %s" % path, "write %s %s" % (patched, path), write=True)
    debugfs(image, "sif %s mode 0100%03o" % (path, mode & 0o7777),
            "sif %s uid %d" % (path, uid),
            "sif %s gid %d" % (path, gid), write=True)

    check = tmp / "platform.xml.check"
    dump(image, path, check)
    if check.read_bytes() != patched.read_bytes():
        raise RuntimeError("verification failed: bytes differ")
    print("fix-platform-xml-gid: %s: ACCESS_DRM_THEME gid theme_manager -> "
          "1300 [%s]" % (image, path), flush=True)


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: fix-platform-xml-gid.py <image> [<image> ...]",
              file=sys.stderr)
        return 2
    failed = 0
    with tempfile.TemporaryDirectory(prefix="fix-platform-xml-") as td:
        tmp = Path(td)
        for image in sys.argv[1:]:
            try:
                patch_image(image, tmp)
            except Exception as exc:
                failed += 1
                print("fix-platform-xml-gid: %s: FAILED: %s" %
                      (image, exc), file=sys.stderr, flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
