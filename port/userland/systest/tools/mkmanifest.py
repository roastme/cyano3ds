#!/usr/bin/env python3
"""Compile AndroidManifest.xml (text) into the binary AXML that an APK needs.

There is no aapt on this host, so this maps the handful of attributes the test
app uses to typed Res_value entries and packs them with axml.Writer.  Anything
that is not in axml.ATTR_IDS (i.e. has no framework resource ID) is rejected
rather than silently emitted as a string - a wrong-typed attribute makes
PackageManager throw a misleading error much later.

Value typing:
  * integer attributes (versionCode, minSdkVersion, targetSdkVersion) -> INT_DEC
  * glEsVersion -> INT_HEX (it is written as 0x... in the manifest)
  * screenOrientation -> INT_DEC from a name table
  * configChanges    -> INT_HEX from the flag table
  * booleans         -> INT_BOOLEAN (0xffffffff / 0)
  * everything else  -> TYPE_STRING
"""
import os
import sys
import xml.etree.ElementTree as ET

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import axml

INT_ATTRS = {"versionCode", "minSdkVersion", "targetSdkVersion"}
HEX_ATTRS = {"glEsVersion", "configChanges"}
BOOL_ATTRS = {"exported", "debuggable", "hasCode", "allowClearUserData"}

SCREEN_ORIENTATION = {
    "landscape": 0, "portrait": 1, "user": 2, "behind": 3,
    "sensor": 4, "nosensor": 5, "unspecified": -1,
}

CONFIG_CHANGES = {
    "mcc": 0x0001, "mnc": 0x0002, "locale": 0x0004, "touchscreen": 0x0008,
    "keyboard": 0x0010, "keyboardHidden": 0x0020, "navigation": 0x0040,
    "orientation": 0x0080, "screenLayout": 0x0100, "uiMode": 0x0200,
    "screenSize": 0x0400, "smallestScreenSize": 0x0800,
}

NS = "{http://schemas.android.com/apk/res/android}"


def value_of(name, text):
    if name in BOOL_ATTRS:
        return (0xFFFFFFFF if text == "true" else 0, axml.TYPE_INT_BOOLEAN)
    if name in HEX_ATTRS:
        if name == "configChanges":
            v = 0
            for part in text.split("|"):
                if part not in CONFIG_CHANGES:
                    raise SystemExit("unknown configChanges flag %r" % part)
                v |= CONFIG_CHANGES[part]
            return (v, axml.TYPE_INT_HEX)
        return (int(text, 0), axml.TYPE_INT_HEX)
    if name == "screenOrientation":
        if text not in SCREEN_ORIENTATION:
            raise SystemExit("unknown screenOrientation %r" % text)
        return (SCREEN_ORIENTATION[text], axml.TYPE_INT_DEC)
    if name in INT_ATTRS:
        return (int(text, 0), axml.TYPE_INT_DEC)
    return (text, axml.TYPE_STRING)


def build_node(elem):
    """ElementTree element -> (ns, name, attrs, children), recursively.

    Nesting matters: 2026-11-13d found that a flat chunk stream installs but
    leaves <application>/<activity> as siblings of <manifest>, so PMS parses no
    components at all.  Keep this recursive.
    """
    if elem.tag.startswith("{"):
        raise SystemExit("namespaced element %r unsupported" % elem.tag)
    attrs = []
    if elem.tag == "manifest":
        for k, v in elem.attrib.items():
            if k.startswith("{"):
                continue
            attrs.append((k, v, axml.TYPE_STRING))     # package
    for k, v in elem.attrib.items():
        if not k.startswith(NS):
            continue
        name = k[len(NS):]
        if name not in axml.ATTR_IDS:
            raise SystemExit("attribute android:%s has no known resource ID "
                             "(add it to axml.ATTR_IDS first)" % name)
        val, dt = value_of(name, v)
        attrs.append((name, val, dt))
    return (None, elem.tag, attrs, [build_node(ch) for ch in elem])


def main():
    src, dst = sys.argv[1], sys.argv[2]
    root = ET.parse(src).getroot()
    w = axml.Writer()
    nodes = [build_node(root)]

    buf = w.build(nodes, attr_ids=axml.ATTR_IDS)
    with open(dst, "wb") as f:
        f.write(buf)

    # Round-trip check: parse what we just wrote with the independent reader
    # above so a structural mistake fails here, not on the device.  The flat
    # reader cannot see nesting, so use the tree reader and assert the shape
    # PackageManager depends on.
    strings, parsed = axml.parse(buf)
    for _ns, name, attrs in parsed:
        if not name:
            raise SystemExit("round-trip: element with no name")
    tree = axml.parse_tree(buf)
    if len(tree) != 1 or tree[0]["name"] != "manifest":
        raise SystemExit("round-trip: manifest is not the single root")
    kids = [c["name"] for c in tree[0]["children"]]
    if kids.count("application") != 1:
        raise SystemExit("round-trip: <application> not a child of <manifest> "
                         "(children: %s)" % kids)
    app = [c for c in tree[0]["children"] if c["name"] == "application"][0]
    acts = [c for c in app["children"] if c["name"] == "activity"]
    if not acts:
        raise SystemExit("round-trip: no <activity> inside <application>")
    if not any(c["name"] == "intent-filter" for c in acts[0]["children"]):
        raise SystemExit("round-trip: no <intent-filter> inside the activity")
    depth = max(_depth(c) for c in tree[0]["children"]) + 1
    print("%s: %d bytes, %d strings, %d elements, depth %d"
          % (dst, len(buf), len(strings), len(parsed), depth))


def _depth(node):
    return 1 + max([_depth(c) for c in node["children"]] or [0])


if __name__ == "__main__":
    main()
