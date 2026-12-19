#!/bin/bash
# fix-installd.sh - make installd's dexopt child run as root
#
# On this port a dexopt launched as a non-root uid dies with SIGSEGV
# (installd logs "status=0x000b"). Pre-dexopting /system as root works
# around boot, but installs go through installd's
# fork -> setgid(uid)/setuid(uid) -> dexopt path and fail.
#
# The compiled installd used by the CM7 image is identified by size, SHA-256
# and the two instruction sites.  In the dexopt child branch:
#
#     a9f2: ldr r0, [sp, #8]     ; uid
#     a9f4: blx setgid
#     ...
#     aa0e: ldr r0, [sp, #8]     ; uid
#     aa10: blx setuid
#
# Both loads become `movs r0, #0`, so the child calls setgid(0)/setuid(0) and
# stays root.  Everything else is unchanged.  Using 0 instead of skipping the
# calls keeps the existing error branches (and their log lines) intact.
#
# CM6 (Froyo) has the same block compiled for Thumb: `adds r0, r7, #0` before
# each call at a4d2/a4ee, replaced by the same `movs r0, #0`.
#
# When the patch is in place the script also writes
# /system/etc/cyano3ds-installd-dexopt-root.  With that marker and a
# persistent ext4 /data the boot init skips its root pre-dexopt and lets
# PackageManager/installd optimize only the apps that changed (see
# mkinitramfs.sh).  A from-source CM7 gets the marker from the device tree.
#
# Usage: fix-installd.sh <image> [<image> ...]
#   <image> may be a /system image (installd at /bin/installd) or an ext4
#   image with the full layout (at /system/bin/installd), e.g. the ext4
#   partition of a 0.3.0 card.
#
# Running it twice is harmless.  Unknown binaries are refused.

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
SCRATCH="${FIX_INSTALLD_SCRATCH:-$REPO/.scratch}"
if [ "$#" -lt 1 ]; then
	echo "usage: $(basename "$0") <image> [<image> ...]" >&2
	exit 2
fi
mkdir -p "$SCRATCH"
TMP="$(mktemp -d "$SCRATCH/fix-installd.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

python3 - "$TMP" "$@" <<'PY'
import hashlib
import os
import re
import subprocess
import sys
from pathlib import Path

TMP = Path(sys.argv[1])
IMAGES = sys.argv[2:]

# The CM7.2 binary (built with the ARM compiler) loads the uid with
# `ldr r0, [sp, #8]` before each call.  The debugfs file offsets are
# virtual-address - 0x8000 (.text at 0x9020/file 0x1020).
SITES = (0xA9F2, 0xAA0E)
VADDR_BIAS = 0x8000
OLD = b"\x02\x98"
NEW = b"\x00\x20"                 # movs r0, #0

SIZE = 22416
SHA_OLD = "f2b04e22d3656fdc68c42355c9fbca7af1b95d0e56b4479f42b068a56392880a"
SHA_NEW = "909b2a7b9dfafd6f00712bffe2793195a85bbce4ed23812dfa9e82e5b40312a1"

# CM6 (Froyo) is compiled with -mthumb: the uid is in r7 and the setup is
# `adds r0, r7, #0` (1c 38), replaced by the same `movs r0, #0` (00 20).
# Same two sites: the loads before setgid and setuid in the dexopt child.
CM6_SIZE = 18196
CM6_SHA_OLD = "a7ace1f9b4461274435db667f760bc486e8db544da3b115821864fa623b22130"
CM6_SHA_NEW = "27e05e3f3b7b6f7c371fdd74026702167f406a5e59bc70768ede29f4a3f940c9"
# Same binary after this script's own in-place patch (the source patch also
# removes the LOGE arguments, so it is not byte-identical to CM6_SHA_NEW).
CM6_SHA_NEW_OFFLINE = "da87cefdf6c6670e5d251a64be6139859496be56a8c9a6cf446bb12bed318bff"
# From-source CM6 build with fix-cm6-installd-dexopt-root.py + -mcpu=mpcore
# (the ARMv6K SMP build): `setgid(0)` reuses r0 == 0 from fork() so the
# binary is 4 bytes smaller and the second load/site shifts.  Already patched.
CM6_SIZE_SRC = 18192
CM6_SHA_NEW_SRC = "a87b7f65a9b69f36d234c4caa47317d5d1bca189aaf85b10631efaf9ee6f70e0"
CM6_SITES = (0xA4D2, 0xA4EE)
CM6_OLD = b"\x38\x1c"             # adds r0, r7, #0

# Written into the image once the patch is in place.  The boot init skips its
# root pre-dexopt (on ext4 /data) when this file exists, and lets
# PackageManager/installd dexopt only what changed.  The same file is shipped
# by the CM7 device tree for a from-source build.
MARKER = "/etc/cyano3ds-installd-dexopt-root"
MARKER_TEXT = (b"installd dexopt child runs as root (fix-installd.sh)\n"
               b"ext4 /data boots may skip the init root pre-dexopt\n")


def marker_path(installd_path):
    # A bare /system image has /bin/installd and /etc; an ext4 partition
    # with the full layout has /system/bin/installd and /system/etc.
    return ("/system" if installd_path.startswith("/system/") else "") + MARKER


def run(*args):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE).stdout


def debugfs(image, *cmds, write=False):
    for cmd in cmds:
        run("debugfs", *(["-w"] if write else []), image, "-R", cmd)


def find_path(image):
    for path in ("/bin/installd", "/system/bin/installd"):
        try:
            out = run("debugfs", image, "-R", "stat %s" % path)
        except subprocess.CalledProcessError:
            continue
        if b"Inode:" in out:
            return path
    raise RuntimeError("no /bin/installd or /system/bin/installd")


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


def identify(data):
    """Return (needs_patch, sites, old_bytes) for a recognised installd."""
    if len(data) == SIZE:
        sha = hashlib.sha256(data).hexdigest()
        if sha == SHA_OLD:
            for va in SITES:
                off = va - VADDR_BIAS
                if data[off:off + 2] != OLD:
                    raise RuntimeError("instruction at %#x is %r, expected %r" %
                                       (va, data[off:off + 2], OLD))
            return True, SITES, OLD
        if sha == SHA_NEW:
            return False, SITES, OLD
    elif len(data) == CM6_SIZE:
        sha = hashlib.sha256(data).hexdigest()
        if sha == CM6_SHA_OLD:
            for va in CM6_SITES:
                off = va - VADDR_BIAS
                if data[off:off + 2] != CM6_OLD:
                    raise RuntimeError("instruction at %#x is %r, expected %r" %
                                       (va, data[off:off + 2], CM6_OLD))
            return True, CM6_SITES, CM6_OLD
        if sha == CM6_SHA_NEW or sha == CM6_SHA_NEW_OFFLINE:
            return False, CM6_SITES, CM6_OLD
    elif len(data) == CM6_SIZE_SRC:
        sha = hashlib.sha256(data).hexdigest()
        if sha == CM6_SHA_NEW_SRC:
            return False, (), b""
    raise RuntimeError("unrecognised installd (size %d, sha256 %s); refusing" %
                       (len(data), hashlib.sha256(data).hexdigest()))


def marker_present(image, marker):
    try:
        out = run("debugfs", image, "-R", "stat %s" % marker)
    except subprocess.CalledProcessError:
        return False
    return b"Inode:" in out


def write_marker(image, src, marker):
    src.write_bytes(MARKER_TEXT)
    debugfs(image, "write %s %s" % (src, marker), write=True)
    debugfs(image, "sif %s mode 0100644" % marker,
            "sif %s uid 0" % marker, "sif %s gid 0" % marker,
            write=True)


failed = 0
for index, image in enumerate(IMAGES):
    try:
        if not os.path.isfile(image):
            raise RuntimeError("no such image")
        path = find_path(image)
        src = TMP / ("installd.%d" % index)
        dump(image, path, src)
        data = bytearray(src.read_bytes())
        need_patch, sites, old_bytes = identify(data)
        mode, uid, gid = stat(image, path)
        need_meta = (mode & 0o7777) != 0o775 or uid != 1001 or gid != 1001

        if need_patch:
            for va in sites:
                off = va - VADDR_BIAS
                data[off:off + 2] = NEW
            patched = TMP / ("installd.%d.new" % index)
            patched.write_bytes(data)
            # debugfs write creates a fresh inode; restore the original
            # ownership/mode afterwards (the CM7 image uses 0775 1001:1001).
            debugfs(image, "rm %s" % path, "write %s %s" % (patched, path),
                    write=True)
        if need_patch or need_meta:
            debugfs(image, "sif %s mode 0100775" % path,
                    "sif %s uid 1001" % path, "sif %s gid 1001" % path,
                    write=True)

        check = TMP / ("installd.%d.check" % index)
        dump(image, path, check)
        if check.read_bytes() != bytes(data):
            raise RuntimeError("verification failed: bytes differ")
        mode2, uid2, gid2 = stat(image, path)
        if (mode2 & 0o7777) != 0o775 or uid2 != 1001 or gid2 != 1001:
            raise RuntimeError("verification failed: bad metadata "
                               "(%04o %d:%d)" % (mode2 & 0o7777, uid2, gid2))

        # The binary is patched at this point (either above or already was).
        # Leave the boot init a marker so an ext4 /data boot can skip the
        # whole-system pre-dexopt.  Missing /etc or a read-only image only
        # costs the old (slow) path, so it is not fatal.
        marker = marker_path(path)
        if not marker_present(image, marker):
            try:
                write_marker(image, TMP / ("marker.%d" % index), marker)
                print("fix-installd: %s: wrote %s" % (image, marker),
                      flush=True)
            except Exception as exc:
                print("fix-installd: %s: WARNING: could not write %s: %s" %
                      (image, marker, exc), file=sys.stderr, flush=True)

        if need_patch and need_meta:
            what = "patched dexopt child to uid 0 (and repaired metadata)"
        elif need_patch:
            what = "patched dexopt child to uid 0"
        elif need_meta:
            what = "metadata only (already patched)"
        else:
            what = "already patched"
        print("fix-installd: %s: %s [%s]" % (image, what, path), flush=True)
    except Exception as exc:
        failed += 1
        print("fix-installd: %s: FAILED: %s" % (image, exc),
              file=sys.stderr, flush=True)

sys.exit(1 if failed else 0)
PY
