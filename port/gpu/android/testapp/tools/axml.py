#!/usr/bin/env python3
"""Minimal Android binary-XML (AXML) reader/writer.

Only what a hand-built APK needs: no aapt on this host, so the manifest is
assembled here.  `dump` mode parses an existing AndroidManifest.xml out of an
APK so the android:* attribute resource IDs used by the writer can be checked
against a real manifest produced by aapt.

Layout (AOSP frameworks/base/libs/androidfw/include/androidfw/ResourceTypes.h):

  file      u16 type=0x0003 u16 headerSize=8 u32 size
  strings   u16 0x0001 u16 28 u32 size u32 stringCount u32 styleCount u32 flags
            u32 stringsStart u32 stylesStart  u32[count] offsets  <data>
  resmap    u16 0x0180 u16 8 u32 size  u32[]   (indexed by string pool index)
  0x0100 start namespace  (lineNumber, comment, prefix, uri)
  0x0102 start element    (lineNumber, comment, ns, name, attrStart=0x14,
                           attrSize=0x14, attrCount, id/class/style idx)
             attribute: u32 ns, u32 name, u32 rawValue, u16 size=8, u8 res0,
                        u8 dataType, u32 data
  0x0103 end element      (lineNumber, comment, ns, name)
  0x0101 end namespace    (lineNumber, comment, prefix, uri)
"""
import struct
import sys
import zipfile

RES_STRING_POOL = 0x0001
RES_XML = 0x0003
RES_XML_FIRST_CHUNK = 0x0100
RES_XML_START_NS = 0x0100
RES_XML_END_NS = 0x0101
RES_XML_START_ELEMENT = 0x0102
RES_XML_END_ELEMENT = 0x0103
RES_XML_RESOURCE_MAP = 0x0180

TYPE_REFERENCE = 0x01
TYPE_STRING = 0x03
TYPE_INT_DEC = 0x10
TYPE_INT_HEX = 0x11
TYPE_INT_BOOLEAN = 0x12

ANDROID_NS = "http://schemas.android.com/apk/res/android"

# android:* attribute resource IDs (frameworks/base/core/res/res/values/public.xml).
# Cross-checked against real manifests with `axml.py dump`.
ATTR_IDS = {
    "theme": 0x01010000,
    "label": 0x01010001,
    "icon": 0x01010002,
    "name": 0x01010003,
    "permission": 0x01010006,
    "hasCode": 0x0101000C,
    "debuggable": 0x0101000F,
    "exported": 0x01010010,
    "launchMode": 0x0101001D,
    "screenOrientation": 0x0101001E,
    "configChanges": 0x0101001F,
    "glEsVersion": 0x01010281,
    "versionCode": 0x0101021B,
    "versionName": 0x0101021C,
    "minSdkVersion": 0x0101020C,
    "targetSdkVersion": 0x01010270,
}


# ---------------------------------------------------------------- reading ---
class Pool:
    def __init__(self, buf, off):
        (_t, hdr, size, count, stylecount, flags,
         strings_start, _styles_start) = struct.unpack_from("<HHIIIIII", buf, off)
        self.utf8 = bool(flags & 0x100)
        self.strings = []
        base = off + strings_start
        for i in range(count):
            (soff,) = struct.unpack_from("<I", buf, off + hdr + 4 * i)
            self.strings.append(self._read(buf, base + soff))

    def _read(self, buf, p):
        if self.utf8:
            n16 = buf[p]; p += 1
            if n16 & 0x80:
                n16 = ((n16 & 0x7F) << 8) | buf[p]; p += 1
            n8 = buf[p]; p += 1
            if n8 & 0x80:
                n8 = ((n8 & 0x7F) << 8) | buf[p]; p += 1
            return buf[p:p + n8].decode("utf-8", "replace")
        (n,) = struct.unpack_from("<H", buf, p); p += 2
        if n & 0x8000:
            (n2,) = struct.unpack_from("<H", buf, p); p += 2
            n = ((n & 0x7FFF) << 16) | n2
        return buf[p:p + 2 * n].decode("utf-16-le", "replace")


def parse(buf):
    """Returns (strings, [attribute (ns, name, res_id, raw, dataType, data)]).

    Flat list, in chunk order (that is what `dump` prints).  Use parse_tree()
    to see the actual nesting.)"""
    (_t, _h, _size) = struct.unpack_from("<HHI", buf, 0)
    pool = None
    resmap = []
    attrs = []
    off = 8
    while off < len(buf):
        ctype, hdr, size = struct.unpack_from("<HHI", buf, off)
        if size == 0:
            break
        if ctype == RES_STRING_POOL:
            pool = Pool(buf, off)
        elif ctype == RES_XML_RESOURCE_MAP:
            n = (size - hdr) // 4
            resmap = list(struct.unpack_from("<%dI" % n, buf, off + hdr))
        elif ctype == RES_XML_START_ELEMENT:
            line, _comment, ns, name = struct.unpack_from("<IIII", buf, off + 8)
            (astart, asize, acount, _id, _cls, _sty) = struct.unpack_from(
                "<HHHHHH", buf, off + 24)
            elems = []
            for i in range(acount):
                a = off + hdr + astart + i * asize
                ans, aname, raw = struct.unpack_from("<III", buf, a)
                vsize, _res0, dtype, data = struct.unpack_from("<HBBI", buf, a + 12)
                def s(idx):
                    return None if idx == 0xFFFFFFFF else pool.strings[idx]
                rid = resmap[aname] if aname < len(resmap) else 0
                elems.append((s(ans), s(aname), rid, s(raw), dtype, data))
            attrs.append((s(ns), s(name), elems))
        off += size
    return (pool.strings if pool else []), attrs


def parse_tree(buf):
    """Returns the nested element tree: [{"name", "ns", "attrs", "children"}].

    2026-11-13d: this exists because the flat `parse()` output cannot tell
    whether the writer emitted real nesting -- and it did not (every
    END_ELEMENT followed its own START_ELEMENT, so <application> was a sibling
    of <manifest> and PackageManager found no components).
    """
    strings, flat = parse(buf)
    resmap = _resmap(buf)
    root = []
    stack = []
    off = 8
    while off < len(buf):
        ctype, _hdr, size = struct.unpack_from("<HHI", buf, off)
        if size == 0:
            break
        if ctype == RES_XML_START_ELEMENT:
            _line, _cm, ns, name = struct.unpack_from("<IIII", buf, off + 8)
            (astart, asize, acount, _id, _cls, _sty) = struct.unpack_from(
                "<HHHHHH", buf, off + 24)
            attrs = []
            for i in range(acount):
                a = off + 16 + astart + i * asize
                ans, aname, raw = struct.unpack_from("<III", buf, a)
                vsize, _res0, dtype, data = struct.unpack_from("<HBBI", buf, a + 12)
                def s(idx):
                    return None if idx == 0xFFFFFFFF else strings[idx]
                attrs.append((s(ans), s(aname),
                              resmap[aname] if aname < len(resmap) else 0,
                              s(raw), dtype, data))
            node = {"name": s(name), "ns": s(ns), "attrs": attrs, "children": []}
            (stack[-1]["children"] if stack else root).append(node)
            stack.append(node)
        elif ctype == RES_XML_END_ELEMENT:
            if stack:
                stack.pop()
        off += size
    return root


def _resmap(buf):
    off = 8
    while off < len(buf):
        ctype, hdr, size = struct.unpack_from("<HHI", buf, off)
        if size == 0:
            break
        if ctype == RES_XML_RESOURCE_MAP:
            n = (size - hdr) // 4
            return list(struct.unpack_from("<%dI" % n, buf, off + hdr))
        off += size
    return []


# ---------------------------------------------------------------- writing ---
class Writer:
    def __init__(self):
        self.strings = []

    def s(self, text):
        if text not in self.strings:
            self.strings.append(text)
        return self.strings.index(text)

    def build(self, elements, attr_ids=None, namespace_prefix="android"):
        """elements: nested nodes, each (ns, name, attrs, children) or
        (ns, name, attrs).  attrs is a list of (name, value, dataType) with
        ns None for non-android attributes.

        Children are emitted between the parent's START_ELEMENT and its
        END_ELEMENT -- the nesting IS the manifest semantics (a flat stream of
        self-closed elements installs fine but yields a package with no
        components; see parse_tree's docstring).
        """
        nodes = [(e[0], e[1], e[2], e[3] if len(e) > 3 else []) for e in elements]

        # Intern every string first so the pool is complete before layout.
        self.s(namespace_prefix)
        self.s(ANDROID_NS)

        def intern(node):
            _ns, name, attrs, children = node
            self.s(name)
            for aname, avalue, _dt in attrs:
                self.s(aname)
                if isinstance(avalue, str):
                    self.s(avalue)
            for ch in children:
                intern(ch)

        for node in nodes:
            intern(node)

        # UTF-16 pool: (u16 len)+data+u16 0, padded to 4.
        data = b""
        offsets = []
        for text in self.strings:
            offsets.append(len(data))
            enc = text.encode("utf-16-le")
            data += struct.pack("<H", len(enc) // 2) + enc + b"\x00\x00"
        while len(data) % 4:
            data += b"\x00"
        pool_hdr = 28
        strings_start = pool_hdr + 4 * len(self.strings)
        pool_size = strings_start + len(data)
        pool = struct.pack("<HHIIIIII", RES_STRING_POOL, pool_hdr, pool_size,
                           len(self.strings), 0, 0, strings_start, 0)
        pool += b"".join(struct.pack("<I", o) for o in offsets)
        pool += data

        # Resource map: one entry per pooled string, ID for attribute names.
        ids = attr_ids or {}
        map_ids = []
        for text in self.strings:
            map_ids.append(ids.get(text, 0) if text in ids else 0)
        resmap = struct.pack("<HHI", RES_XML_RESOURCE_MAP, 8,
                             8 + 4 * len(map_ids))
        resmap += b"".join(struct.pack("<I", i) for i in map_ids)

        ns_uri = self.strings.index(ANDROID_NS)
        ns_prefix = self.strings.index(namespace_prefix)

        def node_start_ns(ctype):
            return struct.pack("<HHIIIII", ctype, 16, 24, 1, 0xFFFFFFFF,
                               ns_prefix, ns_uri)

        def emit(node):
            _ns, name, attrs, children = node
            abytes = b""
            for aname, avalue, dtype in attrs:
                amap = ids.get(aname, 0)
                ns_idx = ns_uri if amap else 0xFFFFFFFF
                if avalue is None:
                    raw, data_v, dt = 0xFFFFFFFF, 0, 0
                elif dtype == TYPE_STRING:
                    raw = self.strings.index(avalue)
                    data_v, dt = raw, TYPE_STRING
                else:
                    raw, data_v, dt = 0xFFFFFFFF, avalue, dtype
                abytes += struct.pack("<IIIHBBI", ns_idx, self.strings.index(aname),
                                      raw, 8, 0, dt, data_v)
            n = len(attrs)
            hdr = struct.pack("<HHIII", RES_XML_START_ELEMENT, 16,
                              16 + 20 + 20 * n, 1, 0xFFFFFFFF)
            # attrExt: ns, name, attrStart, attrSize, attrCount, id/class/style
            # index.  These are uint16; aapt writes 0 for all three (verified on
            # FlappyBird.ipa.apk's manifest), so keep 0 -- 0xFFFF does not fit.
            ext = struct.pack("<IIHHHHHH", 0xFFFFFFFF, self.strings.index(name),
                              0x14, 0x14, n, 0, 0, 0)
            chunk = hdr + ext + abytes
            for ch in children:
                chunk += emit(ch)
            # node header (16) + ns (4) + name (4) = 24 bytes
            chunk += struct.pack("<HHIIIII", RES_XML_END_ELEMENT, 16, 24, 1,
                                 0xFFFFFFFF, 0xFFFFFFFF,
                                 self.strings.index(name))
            return chunk

        out = node_start_ns(RES_XML_START_NS)
        for node in nodes:
            out += emit(node)
        out += node_start_ns(RES_XML_END_NS)

        file_size = 8 + len(pool) + len(resmap) + len(out)
        return struct.pack("<HHI", RES_XML, 8, file_size) + pool + resmap + out


# ------------------------------------------------------------------- main ---
def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    cmd = sys.argv[1]
    if cmd == "dump":
        z = zipfile.ZipFile(sys.argv[2])
        buf = z.read("AndroidManifest.xml")
        strings, elements = parse(buf)
        for ns, name, attrs in elements:
            print("<%s>" % name)
            for ans, aname, rid, raw, dt, data in attrs:
                print("   %-22s ns=%-8s id=0x%08X raw=%-28s type=0x%02X data=%s"
                      % (aname, "android" if ans else "-", rid, str(raw),
                         dt, hex(data) if dt != TYPE_STRING else
                         strings[data] if data < len(strings) else data))
        return 0
    print("unknown command", cmd)
    return 1


if __name__ == "__main__":
    sys.exit(main())
