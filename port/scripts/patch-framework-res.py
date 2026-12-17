#!/usr/bin/env python3
"""patch-framework-res.py - enable or disable CM7 software auto-brightness in a
prebuilt framework-res.apk without rebuilding it.

The card image ships a framework-res.apk built from a CM7 tree that is not the
one in this repository (its drawable set differs), so replacing it with a fresh
build would renumber resources and break every app that links against it.
This script edits the existing resources.arsc in place instead:

  * android:bool/config_automatic_brightness_available   false <-> true
  * android:array/config_autoBrightnessLevels            [] -> the lux zones
  * android:array/config_autoBrightnessLcdBacklightValues[] -> the levels
  * android:array/config_autoBrightnessButtonBacklightValues[] -> zeros
  * android:array/config_autoBrightnessKeyboardBacklightValues[] -> zeros

Every resource ID, every string pool and every other resource stays byte for
byte the same; only these four entries are rewritten.  The array entries are
appended to the end of their ResTable_type chunk and the entry offsets are
redirected, so no existing entry moves.

`--disable` flips the bool back to false and leaves the arrays in place; CM7
then hides automatic brightness and never registers the sensors HAL's
time-of-day light policy, so the panel stays at the user's manual level.

Usage:
  python3 port/scripts/patch-framework-res.py IN.apk OUT.apk
  python3 port/scripts/patch-framework-res.py --disable IN.apk OUT.apk
  python3 port/scripts/patch-framework-res.py --no-sign IN.apk OUT.apk

The output is signed with build/target/product/security/{platform.x509.pem,
platform.pk8} from the CM7 tree (FRAMEWORK_RES_KEYS=dir overrides) using the
port's signapk_lite.py.  Signing is not needed for AssetManager to read the
framework resources, but PackageManager and tools expect a valid archive.

This only patches a prebuilt APK.  A full CM7 build gets the same values from
port/userland/device/nintendo3ds/overlay/frameworks/base/core/res/res/values/
config.xml (DEVICE_PACKAGE_OVERLAYS); see DISPLAY.md.
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

# Resource IDs, both internal (not in public.xml) and stable in this image.
BOOL_AUTO = 0x010D0005          # android:bool/config_automatic_brightness_available
ARRAY_LEVELS = 0x0107001A       # config_autoBrightnessLevels
ARRAY_LCD = 0x0107001B          # config_autoBrightnessLcdBacklightValues
ARRAY_BUTTON = 0x0107001C       # config_autoBrightnessButtonBacklightValues
ARRAY_KEYBOARD = 0x0107001D     # config_autoBrightnessKeyboardBacklightValues

TYPE_INT_DEC = 0x10
FLAG_COMPLEX = 0x0001
NO_ENTRY = 0xFFFFFFFF

# Must match the HAL's zone table (sensors_nintendo3ds.c) and the overlay.
LEVELS = [10, 50, 200, 1000]
LCD = [32, 56, 90, 150, 230]
BUTTON = [0, 0, 0, 0, 0]
KEYBOARD = [0, 0, 0, 0, 0]

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SIGNAPK = os.path.join(REPO, "port", "userland", "terminal", "signapk_lite.py")


def u16(buf, off):
    return struct.unpack_from("<H", buf, off)[0]


def u32(buf, off):
    return struct.unpack_from("<I", buf, off)[0]


def p16(buf, off, value):
    struct.pack_into("<H", buf, off, value)


def p32(buf, off, value):
    struct.pack_into("<I", buf, off, value)


def align4(value):
    return (value + 3) & ~3


def find_package(buf, package_id):
    """Return (start, end) of the ResTable_package chunk with this id."""
    total = u32(buf, 4)
    off = u16(buf, 2)                       # ResTable_header.headerSize
    while off + 8 <= total:
        ctype = u16(buf, off)
        csize = u32(buf, off + 4)
        if csize < 8 or off + csize > total:
            raise ValueError("bad chunk at 0x%x (type 0x%x size 0x%x)" %
                             (off, ctype, csize))
        if ctype == 0x0200 and u32(buf, off + 8) == package_id:
            return off, off + csize
        off += csize
    raise ValueError("no ResTable_package id=%d" % package_id)


def chunks(buf, start, end):
    """Yield (type, start, end) for the sub-chunks in [start, end)."""
    off = start
    while off + 8 <= end:
        ctype = u16(buf, off)
        csize = u32(buf, off + 4)
        if csize < 8 or off + csize > end:
            raise ValueError("bad sub-chunk at 0x%x (type 0x%x size 0x%x)" %
                             (off, ctype, csize))
        yield ctype, off, off + csize
        off += csize


def package_children(buf, pkg_start, pkg_end):
    return chunks(buf, pkg_start + u16(buf, pkg_start + 2), pkg_end)


def find_entry(buf, pkg_start, pkg_end, resid):
    """Return (type_start, entry_abs_offset, entry_key) for a resource."""
    want_type = (resid >> 16) & 0xFF
    want_entry = resid & 0xFFFF
    for ctype, cstart, cend in package_children(buf, pkg_start, pkg_end):
        if ctype != 0x0201:                 # ResTable_type
            continue
        if buf[cstart + 8] != want_type:    # id
            continue
        header_size = u16(buf, cstart + 2)
        entry_count = u32(buf, cstart + 12)
        entries_start = u32(buf, cstart + 16)
        if want_entry >= entry_count:
            continue
        rel = u32(buf, cstart + header_size + 4 * want_entry)
        if rel == NO_ENTRY:
            continue
        # Entry offsets are relative to entriesStart, not to the chunk
        # (ResTable.cpp: ((uint8_t*)type) + entriesStart + thisOffset).
        entry = cstart + entries_start + rel
        if entry < cstart + entries_start or entry + 8 > cend:
            raise ValueError("entry 0x%08x points outside its chunk" % resid)
        return cstart, entry, u32(buf, entry + 4)
    raise ValueError("resource 0x%08x not found" % resid)


def patch_bool(buf, resid, value):
    _, entry, _ = find_entry(buf, *find_package(buf, (resid >> 24) & 0xFF),
                             resid)
    entry_size = u16(buf, entry)
    if u16(buf, entry + 2) & FLAG_COMPLEX:
        raise ValueError("0x%08x is unexpectedly a bag" % resid)
    val = entry + entry_size
    if u16(buf, val) != 8 or buf[val + 3] != 0x12:
        raise ValueError("0x%08x is not a bool (size %d type 0x%02x)" %
                         (resid, u16(buf, val), buf[val + 3]))
    p32(buf, val + 4, value)


def array_entry(key, values):
    """A ResTable_map_entry with one ResTable_map per array item."""
    out = bytearray(struct.pack("<HHIII", 16, FLAG_COMPLEX, key, 0, len(values)))
    for i, value in enumerate(values):
        # ResTable_map: Res_MAKEARRAY(i) + Res_value (size, res0, type, data).
        out += struct.pack("<IHBBI", 0x02000000 | i, 8, 0, TYPE_INT_DEC, value)
    return bytes(out)


def patch_arrays(buf, specs):
    """specs: [(resid, values), ...].  Returns the total number of bytes added."""
    pkg_start, pkg_end = find_package(buf, 1)
    per_chunk = {}
    for resid, values in specs:
        type_start, entry, key = find_entry(buf, pkg_start, pkg_end, resid)
        per_chunk.setdefault(type_start, []).append(
            (resid, entry, key, values))

    insertions = []
    for type_start, items in per_chunk.items():
        chunk_end = None
        for ctype, cstart, cend in package_children(buf, pkg_start, pkg_end):
            if cstart == type_start:
                chunk_end = cend
                break
        header_size = u16(buf, type_start + 2)
        entries_start = u32(buf, type_start + 16)
        old_size = u32(buf, type_start + 4)
        if chunk_end != type_start + old_size:
            raise ValueError("type chunk size mismatch")

        new = bytearray(buf[type_start:chunk_end])
        for resid, entry, key, values in items:
            abs_off = align4(len(new))
            new += b"\0" * (abs_off - len(new))
            new += array_entry(key, values)
            entry_index = resid & 0xFFFF
            p32(new, header_size + 4 * entry_index, abs_off - entries_start)
        p32(new, 4, len(new))
        insertions.append((type_start, chunk_end, bytes(new)))

    added = sum(len(new) - (end - start) for start, end, new in insertions)
    # Apply from the end so earlier offsets stay valid.
    for start, end, new in sorted(insertions, reverse=True):
        buf[start:end] = new

    p32(buf, pkg_start + 4, u32(buf, pkg_start + 4) + added)
    p32(buf, 4, u32(buf, 4) + added)
    return added


def sign_apk(apk, out, keys):
    cert = os.path.join(keys, "platform.x509.pem")
    pk8 = os.path.join(keys, "platform.pk8")
    if not (os.path.isfile(cert) and os.path.isfile(pk8)):
        raise SystemExit("missing %s / %s" % (cert, pk8))
    with tempfile.TemporaryDirectory() as td:
        key = os.path.join(td, "platform.key.pem")
        subprocess.check_call(["openssl", "pkcs8", "-inform", "DER",
                               "-in", pk8, "-out", key, "-nocrypt"])
        subprocess.check_call([sys.executable, SIGNAPK, apk, out, cert, key])

    # signapk_lite deflates everything.  Keep resources.arsc stored, as the
    # platform build does: AssetManager can mmap it directly and it is the one
    # entry every process reads at startup.
    tmp = out + ".tmp"
    with zipfile.ZipFile(out) as zin, zipfile.ZipFile(tmp, "w") as zout:
        for info in zin.infolist():
            data = zin.read(info.filename)
            zi = zipfile.ZipInfo(info.filename, info.date_time)
            zi.compress_type = (zipfile.ZIP_STORED
                                if info.filename == "resources.arsc"
                                else info.compress_type)
            zi.external_attr = info.external_attr
            zi.internal_attr = info.internal_attr
            zi.create_system = info.create_system
            zout.writestr(zi, data)
    os.replace(tmp, out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("output")
    ap.add_argument("--disable", action="store_true",
                    help="turn automatic brightness off instead of on")
    ap.add_argument("--no-sign", action="store_true")
    ap.add_argument("--keys", default=os.environ.get("FRAMEWORK_RES_KEYS", ""))
    args = ap.parse_args()

    if not os.path.isfile(args.input):
        raise SystemExit("no such file: %s" % args.input)

    with tempfile.TemporaryDirectory() as td:
        # resources.arsc is compressed in some builds; rewrite the zip with the
        # patched one in the same position, leaving every other entry alone.
        payload = os.path.join(td, "framework-res.apk")
        with zipfile.ZipFile(args.input) as zin, \
                zipfile.ZipFile(payload, "w") as zout:
            for info in zin.infolist():
                data = zin.read(info.filename)
                if info.filename == "resources.arsc":
                    buf = bytearray(data)
                    if args.disable:
                        patch_bool(buf, BOOL_AUTO, 0)
                        print("patched resources.arsc: "
                              "config_automatic_brightness_available=false")
                    else:
                        patch_bool(buf, BOOL_AUTO, 1)
                        added = patch_arrays(buf, [
                            (ARRAY_LEVELS, LEVELS),
                            (ARRAY_LCD, LCD),
                            (ARRAY_BUTTON, BUTTON),
                            (ARRAY_KEYBOARD, KEYBOARD),
                        ])
                        print("patched resources.arsc: +%d bytes" % added)
                    data = bytes(buf)
                zi = zipfile.ZipInfo(info.filename, info.date_time)
                zi.compress_type = info.compress_type
                zi.external_attr = info.external_attr
                zi.internal_attr = info.internal_attr
                zi.create_system = info.create_system
                zout.writestr(zi, data)

        if args.no_sign:
            shutil.move(payload, args.output)
            return

        keys = args.keys
        if not keys:
            # The port's build tree, then the mounted CM7 tree.
            for cand in (
                    "/mnt/Movies/cc/cm7-mnt/cm7-src/build/target/product/security",
                    os.path.join(REPO, "..", "..", "..", "cyano3ds", "build",
                                 "target", "product", "security")):
                if os.path.isdir(cand):
                    keys = cand
                    break
        if not keys or not os.path.isdir(keys):
            raise SystemExit("cannot find platform keys; set FRAMEWORK_RES_KEYS")
        sign_apk(payload, args.output, keys)


if __name__ == "__main__":
    main()
