#!/bin/bash
# fix-su.sh - make /xbin/su setuid root and force the Gingerbread sdk parcel
#
# Usage: fix-su.sh <system.img> [<system.img> ...]
#
# Cyano3DS keeps Android's legacy property area, so a process that did not
# come from zygote reads an empty ro.build.version.sdk.  system/extras/su
# then builds the com.noshufou.android.su.REQUEST Intent with the Cupcake
# layout; Gingerbread's ActivityManager misparses it, the Superuser prompt
# never appears, and su prints "request rejected" / "Permission denied".
#
# The compiled su used by this port has a `blx atoi` immediately after
# property_get("ro.build.version.sdk").  Replacing it with `movs r0,#10; nop`
# forces the sdk to 10 for every caller.  The source fix lives in
# cm6/src/system/extras/su/activity.cpp (same for CM7).
#
# Both known binaries are recognised by exact size, the bytes at the call
# site and their SHA-256; anything else is refused without touching the
# image.  Mode/owner are repaired even when the sdk patch is already there.
# Running this twice is harmless.  Output is one line per image.

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
SCRATCH="${FIX_SU_SCRATCH:-$REPO/.scratch}"
if [ "$#" -lt 1 ]; then
	echo "usage: $(basename "$0") <system.img> [<system.img> ...]" >&2
	exit 2
fi
mkdir -p "$SCRATCH"
TMP="$(mktemp -d "$SCRATCH/fix-su.XXXXXX")"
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
SU = "/xbin/su"
NEW = bytes.fromhex("0a2000bf")       # movs r0, #10 ; nop

# (size, file offset of the blx atoi, original bytes, context before/after,
#  sha256 of the original file, sha256 of the patched file).  The context is
#  `blx property_get ; movs r0,r5` before and the following instructions.
VARIANTS = {
    "CM7": dict(size=22236, off=0x12EA, old=bytes.fromhex("fff764ee"),
                before=bytes.fromhex("7844fff760ee281c"),
                after=bytes.fromhex("31ad049033a8fff7"),
                sha_old="5dd0414935cd7429fc08f35b00779bc03f8ab45c3a6cefbc014f495332e89707",
                sha_new="6f62cc8a2ee6499aea652f59468baeb1a47909edec8e26368d5066a9f710496d"),
    # CM7 built with -mcpu=mpcore (ARMv6K SMP): the same blx atoi at 0x12ea,
    # but the compiler's scheduling moved the following instructions.
    "CM7-smp": dict(size=22236, off=0x12EA, old=bytes.fromhex("fff764ee"),
                before=bytes.fromhex("7844fff760ee281c"),
                after=bytes.fromhex("049033a8fff766ee"),
                sha_old="79ab5aad9af50dd12788dcf53b1338b79ff96542781ae6a6c9f3dace4585098b",
                sha_new="3325951f8a303dac3ef2f922b80be5f0e95b9949d59b7a3142bd439bcb97a6df"),
    "CM6": dict(size=26276, off=0x1288, old=bytes.fromhex("fff79eef"),
                before=bytes.fromhex("3019fff706ef281c"),
                after=bytes.fromhex("2dad03902fa8fff7"),
                sha_old="cf57d8eb0f2c70973b6fb3677b43de9ee059f8fca3ba4fdf8bbd0ffca2b41629",
                sha_new="ada23dbbcd9115fa0130a1705424ab0defae03a2351dd33f9476d75f5816faff"),
    # CM6 built with -mcpu=mpcore (ARMv6K SMP): same blx atoi at 0x1288,
    # compiler scheduling again shifts the following instructions.
    "CM6-smp": dict(size=26272, off=0x1288, old=bytes.fromhex("fff79eef"),
                before=bytes.fromhex("3019fff706ef281c"),
                after=bytes.fromhex("03902fa8fff7a4ee"),
                sha_old="73f63122ddceea35d0ae54801b9a08a4e3186dac8726a02f02a279d40a1bab72",
                sha_new="df3a7002a39a984ba1b5be027d26701d20d13b90e4682935a1ab1ca5205351a3"),
}

# A from-source CM6 build compiles the source fix in activity.cpp
# (`if (sdk_version < 7) sdk_version = 10;`), so the `blx atoi` at 0x1288 is
# still there but the instructions after it differ and the bytes must NOT be
# patched again.  Recognised so only the mode/owner is repaired.
SRCFIX = {
    "CM6-srcfix": dict(size=26276,
                       before=bytes.fromhex("3019fff706ef281c"),
                       after=bytes.fromhex("2da8fff7a6ee2d9c"),
                       sha="2835c8ccf230835f1de172a75c6351c69c573034225a243112be51eb432514d7"),
}


def run(*args):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE).stdout


def debugfs(image, *cmds, write=False):
    for cmd in cmds:
        run("debugfs", *(["-w"] if write else []), image, "-R", cmd)


def dump(image, dest):
    debugfs(image, "dump %s %s" % (SU, dest))
    if not os.path.isfile(dest):
        raise RuntimeError("debugfs did not dump %s" % SU)


def stat(image):
    text = run("debugfs", image, "-R", "stat %s" % SU).decode("utf-8", "replace")
    def field(name):
        m = re.search(r"%s:\s+(\d+)" % name, text)
        if not m:
            raise RuntimeError("cannot read %s of %s from debugfs" % (name, SU))
        return int(m.group(1), 8)
    return field("Mode"), field("User"), field("Group")


def identify(data):
    for name, v in SRCFIX.items():
        if len(data) != v["size"]:
            continue
        off = 0x1288
        if data[off - 8:off] != v["before"] or data[off + 4:off + 12] != v["after"]:
            continue
        if hashlib.sha256(data).hexdigest() == v["sha"]:
            return name, v, False
    for name, v in VARIANTS.items():
        if len(data) != v["size"]:
            continue
        off = v["off"]
        words = data[off:off + 4]
        if data[off - 8:off] != v["before"] or data[off + 4:off + 12] != v["after"]:
            continue
        sha = hashlib.sha256(data).hexdigest()
        if words == v["old"] and sha == v["sha_old"]:
            return name, v, True
        if words == NEW and sha == v["sha_new"]:
            return name, v, False
    return None, None, None


failed = 0
for index, image in enumerate(IMAGES):
    try:
        if not os.path.isfile(image):
            raise RuntimeError("no such image")
        src = TMP / ("su.%d" % index)
        dump(image, src)
        data = bytearray(src.read_bytes())
        name, v, need_patch = identify(data)
        if v is None:
            raise RuntimeError("unrecognised /xbin/su (%d bytes); "
                               "refusing to modify this image" % len(data))
        mode, uid, gid = stat(image)
        need_meta = (mode & 0o7777) != 0o4755 or uid != 0 or gid != 0

        if need_patch:
            data[v["off"]:v["off"] + 4] = NEW
            patched = TMP / ("su.%d.new" % index)
            patched.write_bytes(data)
            # debugfs write creates a fresh inode (0664, current uid/gid),
            # so always restore the su metadata after replacing the bytes.
            debugfs(image, "rm %s" % SU, "write %s %s" % (patched, SU), write=True)
        if need_patch or need_meta:
            debugfs(image, "sif %s mode 0104755" % SU,
                    "sif %s uid 0" % SU, "sif %s gid 0" % SU, write=True)

        # Verify the result from the image itself, not from our scratch copy.
        check = TMP / ("su.%d.check" % index)
        dump(image, check)
        if check.read_bytes() != bytes(data):
            raise RuntimeError("verification failed: /xbin/su bytes differ")
        mode2, uid2, gid2 = stat(image)
        if (mode2 & 0o7777) != 0o4755 or uid2 != 0 or gid2 != 0:
            raise RuntimeError("verification failed: bad su metadata "
                               "(%04o %d:%d)" % (mode2 & 0o7777, uid2, gid2))

        if need_patch and need_meta:
            what = "patched sdk=10 (was 0775/wrong owner)"
        elif need_patch:
            what = "patched sdk=10"
        elif need_meta:
            what = "mode only (sdk patch already present)"
        else:
            what = "already patched"
        print("fix-su: %s: %s [%s su 04755 0:0]" % (image, what, name), flush=True)
    except Exception as exc:
        failed += 1
        print("fix-su: %s: FAILED: %s" % (image, exc), file=sys.stderr, flush=True)

sys.exit(1 if failed else 0)
PY
