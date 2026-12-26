#!/usr/bin/env python3
"""fix-cm7-settings.py: [3ds] settings screen idempotence, anchors and scan checks."""
import importlib.util
import pathlib
import re
import tempfile
import xml.etree.ElementTree as ET
from t3ds import *

PATCHER = SCRIPTS / "fix-cm7-settings.py"
SCANNER = SCRIPTS / "scan-cm-source.py"

# Small fragments of stock CM7.2 packages/apps/Settings files (anchors only).
STOCK_SETTINGS_XML = '''<?xml version="1.0" encoding="utf-8"?>
<PreferenceScreen
    xmlns:android="http://schemas.android.com/apk/res/android"
    xmlns:settings="http://schemas.android.com/apk/res/com.android.settings"
    android:title="@string/settings_label"
    android:key="parent">

        <com.android.settings.IconPreferenceScreen
            settings:icon="@drawable/ic_settings_display"
            android:title="@string/display_settings">
            <intent
                android:action="android.intent.action.MAIN"
                android:targetPackage="com.android.settings"
                android:targetClass="com.android.settings.DisplaySettings" />
        </com.android.settings.IconPreferenceScreen>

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

STOCK_STRINGS = '''<?xml version="1.0" encoding="utf-8"?>
<resources>
    <string name="settings_label">Settings</string>
</resources>
'''

SETTINGS_REL = "packages/apps/Settings"
MARK = "[3ds] Cyano3DS settings"
NEW_FILES = (
    "src/com/android/settings/Cyano3DS.java",
    "res/xml/cyano3ds_settings.xml",
    "res/values/cyano3ds_strings.xml",
)


def make_tree(root, settings_xml=STOCK_SETTINGS_XML,
              manifest=STOCK_MANIFEST):
    s = root / SETTINGS_REL
    (s / "src/com/android/settings").mkdir(parents=True)
    (s / "res/xml").mkdir(parents=True)
    (s / "res/values").mkdir(parents=True)
    (s / "res/drawable-mdpi").mkdir(parents=True)
    (s / "res/drawable-mdpi/ic_settings_display.png").write_bytes(b"PNG")
    (s / "res/xml/settings.xml").write_text(settings_xml)
    (s / "AndroidManifest.xml").write_text(manifest)
    (s / "res/values/strings.xml").write_text(STOCK_STRINGS)
    return s


def snapshot(root):
    return {str(p.relative_to(root)): p.read_bytes()
            for p in sorted(root.rglob("*")) if p.is_file()}


def run_patcher(root):
    return run(["python3", str(PATCHER), str(root)], timeout=30)


# --- main idempotence / content contract ------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    s = make_tree(root)
    before = snapshot(root)

    r1 = run_patcher(root)
    check(r1.returncode == 0,
          f"fix-cm7-settings.py failed on first run: {r1.stderr or r1.stdout}")
    after1 = snapshot(root)
    check(after1 != before, "fix-cm7-settings.py did not change the tree")

    java = read(s / NEW_FILES[0])
    xml = read(s / NEW_FILES[1])
    strings = read(s / NEW_FILES[2])
    sx = read(s / "res/xml/settings.xml")
    man = read(s / "AndroidManifest.xml")

    for rel in NEW_FILES:
        check(MARK in read(s / rel), f"{rel} is missing the {MARK!r} marker")
    check(MARK in sx and "com.android.settings.Cyano3DS" in sx
          and 'settings:icon="@drawable/ic_settings_display"' in sx
          and sx.count("</PreferenceScreen>") == 1,
          "settings.xml entry is missing or duplicated")
    check("<!-- [3ds] Cyano3DS settings activity -->" in man
          and 'android:name="Cyano3DS"' in man
          and man.count("</application>") == 1,
          "AndroidManifest.xml activity is missing or duplicated")

    java_keys = ("cyano3ds_brightness", "cyano3ds_brightness_top",
                 "cyano3ds_screen_timeout", "cyano3ds_animation_scale",
                 "cyano3ds_jit", "cyano3ds_console_log", "cyano3ds_diag",
                 "cyano3ds_selftest", "cyano3ds_power_mode",
                 "cyano3ds_lid_sleep", "cyano3ds_lid_sleep_legacy",
                 "cyano3ds_lid_sleep_android", "cyano3ds_suspend_mode",
                 "cyano3ds_power_key", "cyano3ds_calibrate",
                 "cyano3ds_inputtest")
    for key in java_keys:
        check(key in java, f"key {key} is missing from generated Java")
    # Check actual android:key values: a substring test for cyano3ds_lid_sleep
    # would pass on cyano3ds_lid_sleep_legacy (the XML preference key).
    xml_keys = set(re.findall(r'android:key="([^"]+)"', xml))
    expected_xml_keys = {
        "cyano3ds_brightness", "cyano3ds_brightness_top",
        "cyano3ds_screen_timeout", "cyano3ds_animation_scale",
        "cyano3ds_auto_brightness_info", "cyano3ds_restart_note",
        "cyano3ds_power_mode", "cyano3ds_lid_sleep_legacy",
        "cyano3ds_suspend_mode", "cyano3ds_deep_pdn_note",
        "cyano3ds_power_key", "cyano3ds_jit", "cyano3ds_console_log",
        "cyano3ds_diag", "cyano3ds_selftest", "cyano3ds_calibrate",
        "cyano3ds_inputtest",
    }
    check(xml_keys == expected_xml_keys,
          f"preference XML android:key values differ: "
          f"got {sorted(xml_keys)}, want {sorted(expected_xml_keys)}")

    for text in ("Settings.System.putString", "Settings.System.putInt",
                 "Settings.System.SCREEN_OFF_TIMEOUT",
                 "OnPreferenceChangeListener", "OnPreferenceClickListener",
                 "Will run on next restart", "0..255",
                 "addPreferencesFromResource(R.xml.cyano3ds_settings)"):
        check(text in java, f"Cyano3DS.java is missing {text!r}")
    for bad in ("->", "switch (", "var ", "lambda"):
        check(bad not in java, f"Cyano3DS.java uses non-Java-6 syntax {bad!r}")

    for text in ("Applied on next restart",
                 "config_automatic_brightness_available=false",
                 "deep PDN", 'name="cyano3ds_screen_timeout_entries"',
                 'name="cyano3ds_animation_scale_entries"',
                 'name="cyano3ds_console_log_entries"',
                 'name="cyano3ds_suspend_mode_entries"',
                 'name="cyano3ds_power_mode_entries"',
                 '<item>Legacy 3DS (default)</item>',
                 '<item>Android (phone-like)</item>',
                 'name="cyano3ds_power_key_entries"',
                 '<item>Android (screen off / power menu)</item>',
                 '<item>Power off (shutdown)</item>'):
        check(text in strings, f"cyano3ds_strings.xml is missing {text!r}")
    check('<string-array name="cyano3ds_power_mode_values">\n'
          '        <item>legacy</item>\n'
          '        <item>android</item>\n'
          '    </string-array>' in strings,
          "cyano3ds_power_mode values are missing or in the wrong order")
    check('<string-array name="cyano3ds_power_key_values">\n'
          '        <item>android</item>\n'
          '        <item>shutdown</item>\n'
          '    </string-array>' in strings,
          "cyano3ds_power_key values are missing or in the wrong order")
    check('android:key="cyano3ds_power_mode"' in xml
          and 'android:defaultValue="legacy"' in xml
          and '@array/cyano3ds_power_mode_entries' in xml
          and '@array/cyano3ds_power_mode_values' in xml,
          "preference XML does not define the legacy-default power mode list")
    check('android:key="cyano3ds_power_key"' in xml
          and 'android:defaultValue="android"' in xml
          and '@array/cyano3ds_power_key_entries' in xml
          and '@array/cyano3ds_power_key_values' in xml,
          "preference XML does not define the android-default power key list")
    check('KEY_LID_SLEEP = "cyano3ds_lid_sleep"' in java
          and 'KEY_LID_SLEEP_LEGACY = "cyano3ds_lid_sleep_legacy"' in java
          and 'KEY_LID_SLEEP_ANDROID = "cyano3ds_lid_sleep_android"' in java
          and 'DEFAULT_LID_SLEEP_LEGACY = "1"' in java
          and 'DEFAULT_LID_SLEEP_ANDROID = "0"' in java
          and 'activeLidSleepKey' in java
          and 'Settings.System.getString(cr, KEY_LID_SLEEP)' in java
          and 'mLidSleep.setKey(activeLidSleepKey(mode));' in java,
          "Java does not wire mode-specific lid sleep keys with KEY_LID_SLEEP fallback")
    check('android:key="cyano3ds_lid_sleep_legacy"' in xml
          and 'android:defaultValue="true"' in xml
          and 'name="cyano3ds_lid_sleep_legacy_on"' in strings
          and 'name="cyano3ds_lid_sleep_android_on"' in strings
          and 'name="cyano3ds_lid_sleep_android_off"' in strings,
          "preference XML/strings do not default lid sleep to legacy mode")
    check('DEFAULT_POWER_MODE = "legacy"' in java
          and 'KEY_POWER_MODE = "cyano3ds_power_mode"' in java
          and 'DEFAULT_POWER_KEY = "android"' in java
          and 'KEY_POWER_KEY = "cyano3ds_power_key"' in java
          and 'initList(mPowerKey, cr, DEFAULT_POWER_KEY, true)' in java
          and 'mPowerKey.setEnabled(isAndroid);' in java,
          "Cyano3DS.java does not wire cyano3ds_power_mode / cyano3ds_power_key defaults")
    check("android:persistent=\"false\"" in xml,
          "preference XML does not mark Settings.System-backed prefs persistent=false")
    check("android:selectable=\"false\"" in xml,
          "preference XML has no non-clickable note/info preference")

    for rel in ("res/xml/cyano3ds_settings.xml",
                "res/values/cyano3ds_strings.xml",
                "res/xml/settings.xml", "AndroidManifest.xml"):
        try:
            ET.fromstring(read(s / rel))
        except ET.ParseError as e:
            check(False, f"{rel} is not well-formed XML: {e}")

    # All @string / @array references in the generated XML must be defined.
    res_names = set(re.findall(r'<(?:string|string-array)\s+name="([^"]+)"',
                               strings))
    used = set(re.findall(r'@(?:string|array)/([A-Za-z0-9_]+)', xml + sx))
    missing = sorted(n for n in used if n.startswith("cyano3ds_")
                     and n not in res_names)
    check(not missing, f"undefined cyano3ds resources: {missing}")

    r2 = run_patcher(root)
    check(r2.returncode == 0,
          f"fix-cm7-settings.py failed on second run: {r2.stderr or r2.stdout}")
    check(snapshot(root) == after1,
          "fix-cm7-settings.py changed files on its second run")


# --- refusal: bad anchors and unmarked existing file -------------------------
for label, kw in (("settings.xml missing </PreferenceScreen>",
                   {"settings_xml": STOCK_SETTINGS_XML.replace(
                       "</PreferenceScreen>", "</prefscreen>")}),
                  ("AndroidManifest.xml missing </application>",
                   {"manifest": STOCK_MANIFEST.replace(
                       "</application>", "</app>")})):
    with tempfile.TemporaryDirectory() as td:
        root = pathlib.Path(td)
        s = make_tree(root, **kw)
        before = snapshot(root)
        r = run_patcher(root)
        check(r.returncode != 0,
              f"fix-cm7-settings.py accepted {label}")
        check(snapshot(root) == before,
              f"fix-cm7-settings.py wrote files when refusing {label}")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    s = make_tree(root)
    java = s / NEW_FILES[0]
    java.write_text("package com.android.settings;\n// foreign file\n")
    before = snapshot(root)
    r = run_patcher(root)
    check(r.returncode != 0,
          "fix-cm7-settings.py accepted an unmarked existing Cyano3DS.java")
    check(snapshot(root) == before,
          "fix-cm7-settings.py wrote files while refusing an unmarked Java file")


# --- wiring: apply-cm7-device.sh and scan-cm-source.py -----------------------
check("fix-cm7-settings.py" in read(SCRIPTS / "apply-cm7-device.sh"),
      "apply-cm7-device.sh does not call fix-cm7-settings.py")

spec = importlib.util.spec_from_file_location("scan_cm_source", str(SCANNER))
scan = importlib.util.module_from_spec(spec)
spec.loader.exec_module(scan)
cm7_checks = [c for c in scan.CHECKS["cm7"]
              if c[0].startswith(SETTINGS_REL + "/")]
check(len(cm7_checks) == 4,
      f"expected 4 new CM7 Settings scan checks, found {len(cm7_checks)}")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    for rel, all_of, any_of in scan.CHECKS["cm7"]:
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        body = "\n".join(all_of) + "\n"
        if any_of:
            body += any_of[0] + "\n"
        p.write_text(body)
    r = run(["python3", str(SCANNER), str(root), "cm7"], timeout=30)
    check(r.returncode == 0,
          f"scan-cm-source.py cm7 rejected a synthetic fully-patched tree: "
          f"{r.stdout or r.stderr}")

    # Drop one new settings check file and confirm failure.
    (root / cm7_checks[0][0]).unlink()
    r = run(["python3", str(SCANNER), str(root), "cm7"], timeout=30)
    check(r.returncode != 0 and cm7_checks[0][0] in r.stdout,
          "scan-cm-source.py cm7 accepted a tree missing Cyano3DS.java")

done()
