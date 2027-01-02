#!/usr/bin/env python3
"""Build a minimal valid resources.arsc for GLTest.

There is no aapt on this host, and the app shipped no resources at all.  On
CyanogenMod 7 every package is "themeable" by default and the TMobile theme
engine reworked AssetManager so that the asset-cookie numbering (number of
asset paths added) and the ResTable block numbering (number of apks that
actually contain a resources.arsc) can diverge.  A coded APK without
resources.arsc allocates a cookie but contributes no ResTable header, which is
how com.cyano3ds.gltest ended up crashing in AssetManager.getPooledString
(ArrayIndexOutOfBoundsException on mStringBlocks[cookie-1]) at launch.

The fix: give the APK a tiny but structurally valid resources.arsc (one
package 0x7f, no types, string pools with a single entry each) so cookie and
block sequences stay in lockstep.

Layout (all little-endian):
  ResTable_header  (0x0002, headerSize=12, packageCount=1)
  ResStringPool    (0x0001, 1 string)            <- table "values" pool
  ResTable_package (0x0200, headerSize=284)
    ResStringPool  (0x0001, 1 string)            <- typeStrings
    ResStringPool  (0x0001, 1 string)            <- keyStrings
  (no ResTable_type chunks: zero resources, but the header/cookie exist)

Two bugs fixed 2026-11-13 (g14), both found by re-parsing with the real
Gingerbread frameworks/base sources (libs/utils/ResourceTypes.cpp, checked
out from the cm7-src tree the guest was built from):
  1. string entries were written WITHOUT the leading uint16 character-length
     that DECODE_LENGTH() reads first, so every string decoded as garbage
     ("probe" -> length 0x0070 = 112 units, past the pool).
  2. the package header packed (type_off, key_off, 0, 0) into
     (typeStrings, lastPublicType, keyStrings, lastPublicKey): key_off landed
     in lastPublicType and keyStrings stayed 0, so parsePackage() ran
     ResStringPool::set() on the package header itself (size 380, stringCount
     = pkg id 0x7f = 127 -> 284 + 127*4 = 792 > 380) and logged
     "Bad string block: entry of 792 items extends past data size 380",
     failing the whole ResTable (no 0x7f package group).
"""
import struct
import sys


def utf16_pool(strings):
    """One ResStringPool chunk (UTF-16LE, no styles). headerSize=28.

    Each entry: uint16 charLen, charLen UTF-16 code units, uint16 0x0000
    terminator (ResourceTypes.cpp DECODE_LENGTH + stringAt). Offsets are
    byte offsets from stringsStart.
    """
    count = len(strings)
    strings_start = 28 + 4 * count
    body = b""
    offsets = []
    for s in strings:
        offsets.append(len(body))
        u = s.encode("utf-16-le")
        body += struct.pack("<H", len(u) // 2) + u + b"\x00\x00"
        while len(body) % 4:
            body += b"\x00"
    size = (strings_start + len(body) + 3) & ~3
    body += b"\x00" * (size - strings_start - len(body))
    hdr = struct.pack("<HHIIIIII",
                      0x0001,     # RES_STRING_POOL_TYPE
                      28,         # headerSize
                      size,
                      count,
                      0,          # styleCount
                      0,          # flags: UTF-16
                      strings_start,
                      0)          # stylesStart
    off = struct.pack("<%dI" % count, *offsets) if count else b""
    return hdr + off + body


PKG_HEADER_SIZE = 8 + 4 + 256 + 16        # 284


def build(package_name="probe"):
    pkg_name = package_name.encode("utf-16-le")[:256]
    pkg_name = pkg_name + b"\x00" * (256 - len(pkg_name))

    table_pool = utf16_pool(["probe"])
    type_pool = utf16_pool(["layout"])
    key_pool = utf16_pool([package_name])

    type_off = PKG_HEADER_SIZE
    key_off = PKG_HEADER_SIZE + len(type_pool)
    pkg_size = key_off + len(key_pool)
    # field order is (typeStrings, lastPublicType, keyStrings, lastPublicKey)
    pkg = (struct.pack("<HHI", 0x0200, PKG_HEADER_SIZE, pkg_size)
           + struct.pack("<I", 0x0000007f)
           + pkg_name
           + struct.pack("<IIII", type_off, 0, key_off, 0))
    pkg += type_pool + key_pool

    total = 12 + len(table_pool) + len(pkg)
    table = struct.pack("<HHII", 0x0002, 12, total, 1)
    return table + table_pool + pkg


def check_pool(buf, off, end):
    """Literal port of Gingerbread ResourceTypes.cpp ResStringPool::set()
    (lines 250-330) + stringAt()/DECODE_LENGTH (lines 443-470), the checks
    that produced 'Bad string block: entry of 792 items extends past data
    size 380' against the old build."""
    assert off + 28 <= end, "pool header past end at %d" % off
    ct, chs, csz = struct.unpack_from("<HHI", buf, off)
    assert ct == 0x0001, "chunk at %d is not a string pool (type 0x%04x)" % (off, ct)
    assert chs == 28 and chs <= csz, "bad pool header size at %d" % off
    assert off + csz <= end, "pool overruns data at %d" % off
    sc, stc, flags, sstart, ystart = struct.unpack_from("<IIIII", buf, off + 8)
    assert flags == 0, "only UTF-16 pools are built"
    # set(): headerSize + stringCount*4 must fit in the chunk (the 792/380 check)
    assert chs + sc * 4 <= csz, (
        "string block overrun: %d + %d*4 > %d" % (chs, sc, csz))
    assert sstart < csz - 2, "stringsStart %d past pool size %d" % (sstart, csz)
    assert stc == 0, "style pools are not built"
    psz = (csz - sstart) // 2                  # mStringPoolSize (char16 units)
    assert psz > 0, "stringCount>0 but pool size is 0"
    data = off + sstart
    assert struct.unpack_from("<H", buf, data + (psz - 1) * 2)[0] == 0, (
        "last string is not 0-terminated")
    for i in range(sc):
        eoff, = struct.unpack_from("<I", buf, off + chs + 4 * i)
        assert eoff % 2 == 0, "entry %d offset not char16-aligned" % i
        assert eoff // 2 < psz - 1, "entry %d at %d past end" % (i, eoff)
        p = data + eoff
        ln, = struct.unpack_from("<H", buf, p)  # DECODE_LENGTH, no high bit
        assert ln < 0x8000, "extended length not supported"
        p += 2
        # stringAt(): (str+len-strings) < mStringPoolSize
        assert (p - data) // 2 + ln < psz, (
            "entry %d of %d items extends past data size %d" %
            (i, ln, (psz - eoff // 2) * 2))
        s = buf[p:p + ln * 2].decode("utf-16-le")
        assert "\x00" not in s, "NUL inside string %d" % i
    return True


def verify(buf):
    """Sanity walk: chunk chain, every string pool, package header fields."""
    t, hs, size, pkgs = struct.unpack_from("<HHII", buf, 0)
    assert t == 0x0002 and hs == 12 and size == len(buf), "bad table header"
    off = hs
    seen_pkg = 0
    while off + 8 <= len(buf):
        ct, chs, csz = struct.unpack_from("<HHI", buf, off)
        assert chs >= 8 and csz >= chs, "bad chunk header at %d" % off
        assert off + csz <= len(buf), "chunk overruns table"
        if ct == 0x0001:                       # table "values" pool
            check_pool(buf, off, len(buf))
        elif ct == 0x0200:                     # package
            seen_pkg += 1
            pid, = struct.unpack_from("<I", buf, off + 8)
            assert 0 < pid < 256, "bad package id"
            # (typeStrings, lastPublicType, keyStrings, lastPublicKey)
            ts, lpt, ks, lpk = struct.unpack_from("<IIII", buf, off + 12 + 256)
            assert 0 < ts < csz and (ts & 3) == 0, "typeStrings bad"
            # keyStrings==0 would make parsePackage() treat the package header
            # itself as the key pool -> the 792/380 Bad string block
            assert PKG_HEADER_SIZE <= ks < csz and (ks & 3) == 0, "keyStrings bad"
            check_pool(buf, off + ts, off + csz)
            check_pool(buf, off + ks, off + csz)
        off += csz
    assert seen_pkg == pkgs, "package count mismatch"
    return True


def main():
    out = sys.argv[1]
    name = sys.argv[2] if len(sys.argv) > 2 else "probe"
    buf = build(name)
    verify(buf)
    with open(out, "wb") as f:
        f.write(buf)
    print("%s: %d bytes (package %s, no types)" % (out, len(buf), name))


if __name__ == "__main__":
    main()
