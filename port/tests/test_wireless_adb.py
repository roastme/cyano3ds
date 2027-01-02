#!/usr/bin/env python3
"""Wireless ADB (TCP adbd): fix-cm-adbd.py, the CM7 init.rc adbd block,
WirelessAdbSettings generation, and the scan-cm-source.py CM7 markers."""
import importlib.util
import pathlib
import re
import tempfile
import xml.etree.ElementTree as ET

from t3ds import *

ADBD = SCRIPTS / "fix-cm-adbd.py"
INITRC_FIXER = SCRIPTS / "fix-cm-init-rc.py"
SETTINGS_FIXER = SCRIPTS / "fix-cm7-settings.py"
SCANNER = SCRIPTS / "scan-cm-source.py"
ADB_REL = "system/core/adb/adb.c"
TL_REL = "system/core/adb/transport_local.c"
SETTINGS_REL = "packages/apps/Settings"
WIRELESS_JAVA_REL = SETTINGS_REL + "/src/com/android/settings/WirelessAdbSettings.java"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def snapshot(root):
    return {str(p.relative_to(root)): p.read_bytes()
            for p in sorted(root.rglob("*")) if p.is_file()}


def write(root, rel, text):
    p = root / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)
    return p


# --- fix-cm-adbd.py fixtures (realistic stock CM7 anchors) -------------------
adbd_mod = load("fix_cm_adbd", ADBD)

# Build adb.c from the module's exact anchors so the fixture cannot drift
# from the patcher (the surrounding text is realistic stock CM7).
ADB_STOCK = (
    '#include "adb.h"\n'
    "\n"
    "static void handle_packet()\n"
    "{\n"
    "    int secure = 0;\n"
    "    if (1) {\n"
    + adbd_mod.ADB_ROOT_OLD +
    "    }\n"
    "}\n"
    "\n"
    "int adb_main(int argc, char **argv)\n"
    "{\n"
    "    char value[256];\n"
    "    int port = 0;\n"
    "    if (argc > 1) {\n"
    + adbd_mod.ADB_LISTENER_OLD +
    adbd_mod.ADB_PORT_OLD +
    "}\n"
)

TL_STOCK = (
    "#include <stdio.h>\n"
    "#include <string.h>\n"
    + adbd_mod.TL_INCLUDE_OLD +
    "\n"
    "static void *server_socket_thread(void *arg)\n"
    "{\n"
    + adbd_mod.TL_DECL_OLD +
    "    int s = -1;\n"
    "    while (s < 0) {\n"
    "        s = server_socket(port);\n"
    + adbd_mod.TL_BIND_OLD +
    "    }\n"
    "    return NULL;\n"
    "}\n"
)


def make_adbd_tree(root, adb=ADB_STOCK, tl=TL_STOCK):
    write(root, ADB_REL, adb)
    write(root, TL_REL, tl)


def run_adbd(root):
    return run(["python3", str(ADBD), str(root)], timeout=30)


with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    make_adbd_tree(root)
    r1 = run_adbd(root)
    check(r1.returncode == 0,
          f"fix-cm-adbd.py failed on first run: {r1.stderr or r1.stdout}")
    adb = read(root / ADB_REL)
    tl = read(root / TL_REL)
    for marker in ("[3ds] N3DS_ADBD_TCP_FAIL_CLOSED", "[3ds] N3DS_ADBD_ROOT"):
        check(marker in adb, f"adb.c is missing {marker!r}")
    for marker in ("sys.adb.tcp.ready", 'property_set("sys.adb.tcp.ready", "0")',
                   "strtol(value, &end, 10)", "requested < 1",
                   "requested > 65535", "return 0;", "secure = 0;"):
        check(marker in adb, f"patched adb.c is missing {marker!r}")
    for gone in ('install_listener(local_name, "*smartsocket*"',
                 'access("/dev/android_adb"',
                 "local_init(DEFAULT_ADB_LOCAL_TRANSPORT_PORT)",
                 'sscanf(value, "%d"', "secure = 1;"):
        check(gone not in adb, f"patched adb.c still contains {gone!r}")
    for marker in ("[3ds] N3DS_ADBD_TCP_READY", "sys.adb.tcp.ready",
                   "N3DS_ADBD_TCP_LISTENING", "N3DS_ADBD_TCP_BIND_FAILED",
                   "#if !ADB_HOST", "n3ds_adbd_tcp_status(port, 0)",
                   "n3ds_adbd_tcp_status(port, bind_error)"):
        check(marker in tl, f"transport_local.c is missing {marker!r}")
    check(tl.count("n3ds_adbd_tcp_status(port, 0)") == 1,
          "transport_local.c readiness publish is not exactly once")
    after1 = snapshot(root)
    r2 = run_adbd(root)
    check(r2.returncode == 0,
          f"fix-cm-adbd.py failed on second run: {r2.stderr or r2.stdout}")
    check(snapshot(root) == after1,
          "fix-cm-adbd.py changed files on its second run")

# Fail-closed: unknown anchors refuse without writing either file.
for label, kw in (
        ("mutated adb.c listener anchor",
         {"adb": ADB_STOCK.replace('install_listener(local_name, "*smartsocket*"',
                                   'install_listener(local_name, "*other*"')}),
        ("mutated transport_local.c bind anchor",
         {"tl": TL_STOCK.replace("close_on_exec(serverfd);",
                                 "close_on_exec(otherfd);")}),
        ("partially patched adb.c",
         {"adb": ADB_STOCK.replace(adbd_mod.ADB_ROOT_OLD,
                                   adbd_mod.ADB_ROOT_NEW)})):
    with tempfile.TemporaryDirectory() as td:
        root = pathlib.Path(td)
        make_adbd_tree(root, **kw)
        before = snapshot(root)
        r = run_adbd(root)
        check(r.returncode != 0,
              f"fix-cm-adbd.py accepted {label}")
        check(snapshot(root) == before,
              f"fix-cm-adbd.py wrote files when refusing {label}")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    r = run_adbd(root)
    check(r.returncode != 0, "fix-cm-adbd.py accepted a tree with no adb sources")

check("fix-cm-adbd.py" in read(SCRIPTS / "apply-cm7-device.sh"),
      "apply-cm7-device.sh does not call fix-cm-adbd.py")

# --- fix-cm-init-rc.py (cm7): exactly one TCP-only adbd service -------------
CM7_INITRC = (
    "on early-init\n"
    "    start ueventd\n"
    "\n"
    "on init\n"
    "    export ANDROID_CACHE /cache\n"
    "    mount yaffs2 mtd@system /system\n"
    "    mount ext4 /dev/block/mmcblk0p2 /system ro\n"
    "    write /proc/sys/kernel/panic_on_oops 1\n"
    "\n"
    "service ueventd /sbin/ueventd\n"
    "    critical\n"
    "\n"
    "service servicemanager /system/bin/servicemanager\n"
    "    user system\n"
    "    critical\n"
    "\n"
    "service media /system/bin/mediaserver\n"
    "    user media\n"
    "\n"
    "service dbus /system/bin/dbus-daemon --system --nofork\n"
    "    user bluetooth\n"
    "\n"
    "service adbd /sbin/adbd\n"
    "    disabled\n"
    "\n"
    "on property:ro.kernel.qemu=1\n"
    "    start adbd\n"
    "\n"
    "on property:persist.service.adb.enable=1\n"
    "    start adbd\n"
    "\n"
    "on property:persist.service.adb.enable=0\n"
    "    stop adbd\n"
    "\n"
    "on property:service.adb.tcp.port=5555\n"
    "    restart adbd\n"
    "\n"
    "on property:service.adb.tcp.port=-1\n"
    "    restart adbd\n"
    "\n"
    "on boot\n"
    "    start dbus\n")


def active_lines(text):
    return [ln for ln in text.splitlines()
            if ln.strip() and not ln.strip().startswith("#")]


def block_after(lines, header):
    i = lines.index(header)
    out = []
    for ln in lines[i + 1:]:
        if ln and not ln[0].isspace():
            break
        out.append(ln.strip())
    return out


with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    rc = write(root, "system/core/rootdir/init.rc", CM7_INITRC)
    r1 = run(["python3", str(INITRC_FIXER), str(root), "cm7"], timeout=30)
    check(r1.returncode == 0,
          f"fix-cm-init-rc.py cm7 failed on first run: {r1.stderr or r1.stdout}")
    s = read(rc)
    active = active_lines(s)
    svc = [ln for ln in active if ln.startswith("service adbd")]
    check(svc == ["service adbd /sbin/adbd"],
          f"active adbd services differ: {svc}")
    if svc:
        opts = block_after(active, svc[0])
        check("disabled" in opts, "adbd service is not disabled by default")
        check("user root" in opts, "adbd service does not run as root")
        groups = [o for o in opts if o.startswith("group ")]
        check(len(groups) == 1 and len(groups[0].split()[1:]) <= 6,
              f"adbd group line is missing or has >6 groups: {groups}")
    check(block_after(active, "on property:service.adb.tcp.port=5555")
          == ["start adbd"],
          "service.adb.tcp.port=5555 does not start adbd exactly once")
    check(block_after(active, "on property:service.adb.tcp.port=0")
          == ["stop adbd"],
          "service.adb.tcp.port=0 does not stop adbd exactly once")
    check(block_after(active, "on property:service.adb.tcp.port=-1")
          == ["stop adbd"],
          "service.adb.tcp.port=-1 does not stop adbd exactly once")
    check(not any("restart adbd" in ln for ln in active),
          "an active trigger still restarts adbd")
    check(not any("persist.service.adb.enable=1" in ln for ln in active),
          "an active persist.service.adb.enable=1 trigger remains")
    check(not any("ro.kernel.qemu=1" in ln for ln in active),
          "an active ro.kernel.qemu=1 trigger remains")
    check("# [3ds] service adbd /sbin/adbd" in s,
          "stock adbd service was not commented out")
    check("# [3ds] on property:persist.service.adb.enable=1" in s
          and "# [3ds] on property:ro.kernel.qemu=1" in s,
          "stock adb auto-start triggers were not commented out")

    r2 = run(["python3", str(INITRC_FIXER), str(root), "cm7"], timeout=30)
    check(r2.returncode == 0,
          f"fix-cm-init-rc.py cm7 failed on second run: {r2.stderr or r2.stdout}")
    check(read(rc) == s, "fix-cm-init-rc.py cm7 changed init.rc on second run")

# --- fix-cm7-settings.py: WirelessAdbSettings generation --------------------
STOCK_SETTINGS_XML = '''<?xml version="1.0" encoding="utf-8"?>
<PreferenceScreen
    xmlns:android="http://schemas.android.com/apk/res/android"
    xmlns:settings="http://schemas.android.com/apk/res/com.android.settings">
</PreferenceScreen>
'''
STOCK_MANIFEST = '''<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="com.android.settings">
    <application android:label="@string/settings_label">
        <activity android:name="Settings" />
    </application>
</manifest>
'''


def make_settings_tree(root):
    sdir = root / SETTINGS_REL
    (sdir / "src/com/android/settings").mkdir(parents=True)
    (sdir / "res/xml").mkdir(parents=True)
    (sdir / "res/values").mkdir(parents=True)
    (sdir / "res/xml/settings.xml").write_text(STOCK_SETTINGS_XML)
    (sdir / "AndroidManifest.xml").write_text(STOCK_MANIFEST)
    return sdir


with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    sdir = make_settings_tree(root)
    r1 = run(["python3", str(SETTINGS_FIXER), str(root)], timeout=30)
    check(r1.returncode == 0,
          f"fix-cm7-settings.py failed on first run: {r1.stderr or r1.stdout}")
    wireless = sdir / "src/com/android/settings/WirelessAdbSettings.java"
    check(wireless.is_file(), "WirelessAdbSettings.java was not generated")
    wjava = read(wireless) if wireless.is_file() else ""
    for marker in ("[3ds] Wireless ADB", "sys.adb.tcp.ready",
                   "service.adb.tcp.port", "5555", "WirelessAdbSettings"):
        check(marker in wjava,
              f"WirelessAdbSettings.java is missing {marker!r}")
    man = read(sdir / "AndroidManifest.xml")
    check(man.count('android:name="WirelessAdbSettings"') == 1
          and "<!-- [3ds] Wireless ADB activity -->" in man
          and man.count("</application>") == 1,
          "AndroidManifest.xml WirelessAdbSettings activity is missing/duplicated")
    cyano_xml = read(sdir / "res/xml/cyano3ds_settings.xml")
    check(cyano_xml.count(
        'android:targetClass="com.android.settings.WirelessAdbSettings"') == 1,
        "cyano3ds_settings.xml does not link WirelessAdbSettings exactly once")
    strings = read(sdir / "res/values/cyano3ds_strings.xml")
    check('name="cyano3ds_wireless_adb_title"' in strings,
          "wireless ADB strings are missing")
    for rel in ("AndroidManifest.xml", "res/xml/cyano3ds_settings.xml",
                "res/xml/settings.xml", "res/values/cyano3ds_strings.xml"):
        try:
            ET.fromstring(read(sdir / rel))
        except ET.ParseError as e:
            check(False, f"{rel} is not well-formed XML: {e}")
    after1 = snapshot(root)
    r2 = run(["python3", str(SETTINGS_FIXER), str(root)], timeout=30)
    check(r2.returncode == 0,
          f"fix-cm7-settings.py failed on second run: {r2.stderr or r2.stdout}")
    check(snapshot(root) == after1,
          "fix-cm7-settings.py changed files on its second run")

# --- scan-cm-source.py: CM7 wireless markers --------------------------------
scan = load("scan_cm_source", SCANNER)
EXPECTED_SCAN = {
    ADB_REL: ("N3DS_ADBD_TCP_FAIL_CLOSED", "N3DS_ADBD_ROOT"),
    TL_REL: ("N3DS_ADBD_TCP_READY", "sys.adb.tcp.ready"),
    "system/core/rootdir/init.rc": (
        "service adbd /sbin/adbd",
        "on property:service.adb.tcp.port=5555",
        "on property:service.adb.tcp.port=0"),
    WIRELESS_JAVA_REL: ("[3ds] Wireless ADB", "sys.adb.tcp.ready",
                       "service.adb.tcp.port"),
    SETTINGS_REL + "/AndroidManifest.xml": ("WirelessAdbSettings",),
    SETTINGS_REL + "/res/xml/cyano3ds_settings.xml": ("WirelessAdbSettings",),
}
scan_by_rel = {}
for rel, all_of, any_of in scan.CHECKS["cm7"]:
    scan_by_rel.setdefault(rel, []).append((all_of, any_of))
for rel, markers in EXPECTED_SCAN.items():
    check(rel in scan_by_rel, f"scan-cm-source.py cm7 lacks a check for {rel}")
    joined = "\n".join(m for all_of, _ in scan_by_rel.get(rel, [])
                       for m in all_of)
    for marker in markers:
        check(marker in joined,
              f"scan-cm-source.py cm7 check for {rel} lacks {marker!r}")


def make_scan_tree(root):
    bodies = {}
    for rel, all_of, any_of in scan.CHECKS["cm7"]:
        parts = bodies.setdefault(rel, [])
        for marker in all_of:
            if marker not in parts:
                parts.append(marker)
        if any_of and any_of[0] not in parts:
            parts.append(any_of[0])
    for rel, parts in bodies.items():
        write(root, rel, "\n".join(parts) + "\n")


def run_scan(root):
    return run(["python3", str(SCANNER), str(root), "cm7"], timeout=30)


with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    make_scan_tree(root)
    r = run_scan(root)
    check(r.returncode == 0,
          f"scan-cm-source.py cm7 rejected a fully-patched tree: "
          f"{r.stdout or r.stderr}")

for rel, needle in (
        (ADB_REL, "N3DS_ADBD_ROOT"),
        (TL_REL, "sys.adb.tcp.ready"),
        ("system/core/rootdir/init.rc", "on property:service.adb.tcp.port=0"),
        (WIRELESS_JAVA_REL, "sys.adb.tcp.ready"),
        (SETTINGS_REL + "/AndroidManifest.xml", "WirelessAdbSettings"),
        (SETTINGS_REL + "/res/xml/cyano3ds_settings.xml", "WirelessAdbSettings")):
    with tempfile.TemporaryDirectory() as td:
        root = pathlib.Path(td)
        make_scan_tree(root)
        target = root / rel
        target.write_text(target.read_text().replace(needle, "REMOVED_MARKER"))
        r = run_scan(root)
        check(r.returncode != 0 and rel in r.stdout,
              f"scan-cm-source.py cm7 accepted a tree missing {needle!r} "
              f"in {rel}: {r.stdout or r.stderr}")

done()
