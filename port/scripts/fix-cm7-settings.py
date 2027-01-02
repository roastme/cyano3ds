#!/usr/bin/env python3
# fix-cm7-settings.py - add a Cyano3DS [3ds] settings screen to CM7's Settings app
#
# Exposes the card-flag / Settings.System knobs as a stock-looking PreferenceActivity
# (Octoblimp-style): a new Cyano3DS entry in the main Settings list opens a
# PreferenceActivity that reads and writes Settings.System keys.  The port's boot
# init reads those keys on the next restart; CYANO3DS/ card flags still win.
#
# The Cyano3DS screen also links to WirelessAdbSettings, an Octoblimp-style
# PreferenceActivity that toggles TCP adbd (port 5555) via the
# service.adb.tcp.port system property; init owns the daemon lifetime.
#
# Everything is a source patch applied by apply-cm7-device.sh before `make`;
# no post-build jar/APK/image patching.  Gingerbread / API 10 Java 6 only.
#
# Usage:
# CM7 tree: pass as arg 1, or set $CM7_DIR / $CM_DIR, or run from the tree root (CWD).
#   python3 port/scripts/fix-cm7-settings.py [CM7_DIR]   # or $CM7_DIR / $CM_DIR, or CWD
#
# Idempotent: safe to run repeatedly; refuses unknown/missing anchors and
# writes nothing when any check fails.

import os
import pathlib
import sys
import xml.etree.ElementTree as ET

def cm7_dir() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ('CM7_DIR', 'CM_DIR'):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()




CM7_DIR = cm7_dir()
SETTINGS = CM7_DIR / "packages" / "apps" / "Settings"
MARK = "[3ds] Cyano3DS settings"

JAVA_REL = "src/com/android/settings/Cyano3DS.java"
WIRELESS_JAVA_REL = "src/com/android/settings/WirelessAdbSettings.java"
WIRELESS_MARK = "[3ds] Wireless ADB"
XML_REL = "res/xml/cyano3ds_settings.xml"
STRINGS_REL = "res/values/cyano3ds_strings.xml"
SETTINGS_XML_REL = "res/xml/settings.xml"
MANIFEST_REL = "AndroidManifest.xml"

JAVA = '''/*
 * [3ds] Cyano3DS settings
 *
 * Copyright (C) 2026 Cyano3DS port
 * Licensed under the Apache License, Version 2.0.
 *
 * [3ds] Cyano3DS settings screen: read/write the Settings.System keys that
 * the boot init consumes on the next restart.  CYANO3DS/ card flags keep
 * precedence as bring-up/rescue overrides.  Java 6 / API 10 only.
 */
package com.android.settings;

import android.content.ContentResolver;
import android.os.Bundle;
import android.preference.CheckBoxPreference;
import android.preference.EditTextPreference;
import android.preference.ListPreference;
import android.preference.Preference;
import android.preference.PreferenceActivity;
import android.provider.Settings;
import android.widget.Toast;

public class Cyano3DS extends PreferenceActivity
        implements Preference.OnPreferenceChangeListener,
                   Preference.OnPreferenceClickListener {

    // [3ds] Cyano3DS settings: keys shared with port/initramfs/init.sh.in
    public static final String KEY_BRIGHTNESS = "cyano3ds_brightness";
    public static final String KEY_BRIGHTNESS_TOP = "cyano3ds_brightness_top";
    public static final String KEY_SCREEN_TIMEOUT = "cyano3ds_screen_timeout";
    public static final String KEY_ANIMATION_SCALE = "cyano3ds_animation_scale";
    public static final String KEY_JIT = "cyano3ds_jit";
    public static final String KEY_CONSOLE_LOG = "cyano3ds_console_log";
    public static final String KEY_DIAG = "cyano3ds_diag";
    public static final String KEY_SELFTEST = "cyano3ds_selftest";
    public static final String KEY_LID_SLEEP = "cyano3ds_lid_sleep";
    public static final String KEY_LID_SLEEP_LEGACY = "cyano3ds_lid_sleep_legacy";
    public static final String KEY_LID_SLEEP_ANDROID = "cyano3ds_lid_sleep_android";
    public static final String KEY_SUSPEND_MODE = "cyano3ds_suspend_mode";
    public static final String KEY_POWER_MODE = "cyano3ds_power_mode";
    public static final String KEY_POWER_KEY = "cyano3ds_power_key";
    public static final String KEY_CALIBRATE = "cyano3ds_calibrate";
    public static final String KEY_INPUTTEST = "cyano3ds_inputtest";

    private static final String DEFAULT_BRIGHTNESS = "";
    private static final String DEFAULT_SCREEN_TIMEOUT = "-1";
    private static final String DEFAULT_ANIMATION_SCALE = "0";
    private static final String DEFAULT_JIT = "on";
    private static final String DEFAULT_CONSOLE_LOG = "W";
    private static final String DEFAULT_DIAG = "0";
    private static final String DEFAULT_SELFTEST = "1";
    private static final String DEFAULT_LID_SLEEP = "0";
    private static final String DEFAULT_LID_SLEEP_LEGACY = "1";
    private static final String DEFAULT_LID_SLEEP_ANDROID = "0";
    private static final String DEFAULT_SUSPEND_MODE = "light";
    private static final String DEFAULT_POWER_MODE = "legacy";
    private static final String DEFAULT_POWER_KEY = "android";

    private EditTextPreference mBrightness;
    private EditTextPreference mBrightnessTop;
    private ListPreference mScreenTimeout;
    private ListPreference mAnimationScale;
    private ListPreference mPowerMode;
    private CheckBoxPreference mLidSleep;
    private ListPreference mSuspendMode;
    private ListPreference mPowerKey;
    private CheckBoxPreference mJit;
    private ListPreference mConsoleLog;
    private CheckBoxPreference mDiag;
    private CheckBoxPreference mSelftest;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        addPreferencesFromResource(R.xml.cyano3ds_settings);

        ContentResolver cr = getContentResolver();

        mBrightness = (EditTextPreference) findPreference(KEY_BRIGHTNESS);
        initBrightness(mBrightness, cr);
        mBrightnessTop = (EditTextPreference) findPreference(KEY_BRIGHTNESS_TOP);
        initBrightness(mBrightnessTop, cr);

        mScreenTimeout = (ListPreference) findPreference(KEY_SCREEN_TIMEOUT);
        initList(mScreenTimeout, cr, DEFAULT_SCREEN_TIMEOUT, true);

        mAnimationScale = (ListPreference) findPreference(KEY_ANIMATION_SCALE);
        initList(mAnimationScale, cr, DEFAULT_ANIMATION_SCALE, true);

        mPowerMode = (ListPreference) findPreference(KEY_POWER_MODE);
        initList(mPowerMode, cr, DEFAULT_POWER_MODE, false);

        mLidSleep = (CheckBoxPreference) findPreference(KEY_LID_SLEEP_LEGACY);
        mLidSleep.setOnPreferenceChangeListener(this);

        mSuspendMode = (ListPreference) findPreference(KEY_SUSPEND_MODE);
        initList(mSuspendMode, cr, DEFAULT_SUSPEND_MODE, false);

        mPowerKey = (ListPreference) findPreference(KEY_POWER_KEY);
        initList(mPowerKey, cr, DEFAULT_POWER_KEY, true);

        updatePowerModeUi(cr, getStringOr(cr, KEY_POWER_MODE, DEFAULT_POWER_MODE));

        mJit = (CheckBoxPreference) findPreference(KEY_JIT);
        String jit = getStringOr(cr, KEY_JIT, DEFAULT_JIT);
        mJit.setChecked(!"off".equalsIgnoreCase(jit));
        mJit.setSummary(jitSummary(mJit.isChecked()));

        mConsoleLog = (ListPreference) findPreference(KEY_CONSOLE_LOG);
        initList(mConsoleLog, cr, DEFAULT_CONSOLE_LOG, true);

        mDiag = (CheckBoxPreference) findPreference(KEY_DIAG);
        initToggle(mDiag, cr, DEFAULT_DIAG);

        mSelftest = (CheckBoxPreference) findPreference(KEY_SELFTEST);
        initToggle(mSelftest, cr, DEFAULT_SELFTEST);

        // [3ds] Cyano3DS settings: one-shot boot actions
        Preference calibrate = findPreference(KEY_CALIBRATE);
        calibrate.setOnPreferenceClickListener(this);
        Preference inputtest = findPreference(KEY_INPUTTEST);
        inputtest.setOnPreferenceClickListener(this);
    }

    private String getStringOr(ContentResolver cr, String key, String def) {
        String value = Settings.System.getString(cr, key);
        return value == null ? def : value;
    }

    private String activeLidSleepKey(String mode) {
        return "android".equals(mode) ? KEY_LID_SLEEP_ANDROID : KEY_LID_SLEEP_LEGACY;
    }

    private String activeLidSleepDefault(String mode) {
        return "android".equals(mode) ? DEFAULT_LID_SLEEP_ANDROID : DEFAULT_LID_SLEEP_LEGACY;
    }

    private void initBrightness(EditTextPreference pref, ContentResolver cr) {
        String value = getStringOr(cr, pref.getKey(), DEFAULT_BRIGHTNESS).trim();
        pref.setText(value);
        pref.setSummary(brightnessSummary(value));
        pref.setOnPreferenceChangeListener(this);
    }

    private String brightnessSummary(String value) {
        if (value.length() == 0) {
            return getString(R.string.cyano3ds_brightness_summary);
        }
        return getString(R.string.cyano3ds_brightness_current) + value + " / 255";
    }

    private void initList(ListPreference pref, ContentResolver cr,
            String def, boolean showEntrySummary) {
        String value = getStringOr(cr, pref.getKey(), def);
        pref.setValue(value);
        if (showEntrySummary) {
            pref.setSummary(entryForValue(pref, value));
        }
        pref.setOnPreferenceChangeListener(this);
    }

    private String entryForValue(ListPreference pref, String value) {
        int idx = pref.findIndexOfValue(value);
        CharSequence[] entries = pref.getEntries();
        if (idx >= 0 && entries != null && idx < entries.length) {
            return entries[idx].toString();
        }
        return value;
    }

    private void initToggle(CheckBoxPreference pref, ContentResolver cr, String def) {
        pref.setChecked("1".equals(getStringOr(cr, pref.getKey(), def)));
        pref.setSummary(toggleSummary(pref.isChecked()));
        pref.setOnPreferenceChangeListener(this);
    }

    private String toggleSummary(boolean on) {
        return getString(on ? R.string.cyano3ds_enabled : R.string.cyano3ds_disabled);
    }

    private String jitSummary(boolean on) {
        return getString(on ? R.string.cyano3ds_jit_on : R.string.cyano3ds_jit_off);
    }

    private void updatePowerModeUi(ContentResolver cr, String mode) {
        boolean isAndroid = "android".equals(mode);
        mPowerMode.setSummary(getString(isAndroid
                ? R.string.cyano3ds_power_mode_android_summary
                : R.string.cyano3ds_power_mode_legacy_summary));
        mPowerKey.setEnabled(isAndroid);
        String lidDefault = activeLidSleepDefault(mode);
        String lidRaw = Settings.System.getString(cr, activeLidSleepKey(mode));
        if (lidRaw == null) {
            // Fall back to the original shared key if the mode-specific key is unset.
            lidRaw = Settings.System.getString(cr, KEY_LID_SLEEP);
        }
        boolean lidOn = "1".equals(lidRaw == null ? lidDefault : lidRaw);
        mLidSleep.setKey(activeLidSleepKey(mode));
        mLidSleep.setChecked(lidOn);
        mLidSleep.setSummary(getString(isAndroid
                ? (lidOn ? R.string.cyano3ds_lid_sleep_android_on
                         : R.string.cyano3ds_lid_sleep_android_off)
                : (lidOn ? R.string.cyano3ds_lid_sleep_legacy_on
                         : R.string.cyano3ds_lid_sleep_legacy_off)));
    }

    @Override
    public boolean onPreferenceChange(Preference preference, Object newValue) {
        ContentResolver cr = getContentResolver();
        String key = preference.getKey();
        String value = newValue == null ? "" : String.valueOf(newValue);

        // Brightness: 0..255 or empty to clear.
        if (preference == mBrightness || preference == mBrightnessTop) {
            String trimmed = value.trim();
            if (trimmed.length() == 0) {
                Settings.System.putString(cr, key, "");
                preference.setSummary(brightnessSummary(""));
                return true;
            }
            int level;
            try {
                level = Integer.parseInt(trimmed);
            } catch (NumberFormatException e) {
                level = -1;
            }
            if (level < 0 || level > 255) {
                Toast.makeText(this, R.string.cyano3ds_brightness_invalid,
                        Toast.LENGTH_SHORT).show();
                return false;
            }
            Settings.System.putString(cr, key, String.valueOf(level));
            preference.setSummary(brightnessSummary(String.valueOf(level)));
            return true;
        }

        // Screen timeout: also update Android's own SCREEN_OFF_TIMEOUT.
        if (preference == mScreenTimeout) {
            int ms;
            try {
                ms = Integer.parseInt(value);
            } catch (NumberFormatException e) {
                ms = -1;
            }
            Settings.System.putString(cr, KEY_SCREEN_TIMEOUT, String.valueOf(ms));
            Settings.System.putInt(cr, Settings.System.SCREEN_OFF_TIMEOUT, ms);
            preference.setSummary(entryForValue(mScreenTimeout, String.valueOf(ms)));
            return true;
        }

        if (preference == mJit) {
            boolean on = Boolean.TRUE.equals(newValue);
            Settings.System.putString(cr, KEY_JIT, on ? "on" : "off");
            preference.setSummary(jitSummary(on));
            return true;
        }

        if (preference == mPowerMode) {
            Settings.System.putString(cr, KEY_POWER_MODE, value);
            updatePowerModeUi(cr, value);
            return true;
        }

        if (preference == mLidSleep) {
            boolean on = Boolean.TRUE.equals(newValue);
            String mode = getStringOr(cr, KEY_POWER_MODE, DEFAULT_POWER_MODE);
            String activeKey = activeLidSleepKey(mode);
            Settings.System.putString(cr, activeKey, on ? "1" : "0");
            updatePowerModeUi(cr, mode);
            return true;
        }

        if (preference == mDiag || preference == mSelftest) {
            boolean on = Boolean.TRUE.equals(newValue);
            Settings.System.putString(cr, key, on ? "1" : "0");
            preference.setSummary(toggleSummary(on));
            return true;
        }

        if (preference == mAnimationScale || preference == mConsoleLog
                || preference == mPowerKey) {
            Settings.System.putString(cr, key, value);
            preference.setSummary(entryForValue((ListPreference) preference, value));
            return true;
        }

        if (preference == mSuspendMode) {
            // Only the safe light entry is offered; keep the explanatory summary.
            Settings.System.putString(cr, KEY_SUSPEND_MODE, value);
            return true;
        }

        return false;
    }

    @Override
    public boolean onPreferenceClick(Preference preference) {
        String key = preference.getKey();
        if (KEY_CALIBRATE.equals(key) || KEY_INPUTTEST.equals(key)) {
            Settings.System.putInt(getContentResolver(), key, 1);
            Toast.makeText(this, "Will run on next restart",
                    Toast.LENGTH_SHORT).show();
            return true;
        }
        return false;
    }
}
'''

JAVA_WIRELESS = '''/*
 * [3ds] Wireless ADB
 *
 * Copyright (C) 2026 Cyano3DS port
 * Licensed under the Apache License, Version 2.0.
 *
 * [3ds] Wireless ADB: manual, disabled-by-default wireless (TCP) ADB for a
 * device with no USB.  Settings only publishes the requested TCP port via
 * the service.adb.tcp.port system property; init owns the adbd lifetime
 * (start on 5555, stop on 0) and adbd stays root while enabled, so anyone
 * who can reach TCP 5555 on the same Wi-Fi network gets a root shell.
 * Java 6 / API 10 only.
 */
package com.android.settings;

import android.net.wifi.WifiInfo;
import android.net.wifi.WifiManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.SystemProperties;
import android.preference.CheckBoxPreference;
import android.preference.Preference;
import android.preference.PreferenceActivity;
import android.preference.PreferenceScreen;

/** [3ds] Wireless ADB: enable/disable TCP adbd (port 5555) on demand. */
public final class WirelessAdbSettings extends PreferenceActivity implements
        Preference.OnPreferenceChangeListener {

    // [3ds] Wireless ADB: TCP port published in service.adb.tcp.port.
    private static final int ADB_PORT = 5555;

    private CheckBoxPreference mEnabled;
    private Preference mAddress;
    private Preference mInstructions;

    private final Handler mHandler = new Handler();
    private final Runnable mRefresh = new Runnable() {
        public void run() {
            // [3ds] Wireless ADB: poll once a second while visible so the
            // verified listener state and Wi-Fi address stay current.
            refreshState();
            mHandler.postDelayed(this, 1000);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setTitle("Wireless ADB");

        PreferenceScreen screen = getPreferenceManager().createPreferenceScreen(this);
        setPreferenceScreen(screen);

        // [3ds] Wireless ADB: enabling this grants a root shell to anyone
        // who can reach the device on the same Wi-Fi network.
        Preference warning = new Preference(this);
        warning.setTitle("Security warning");
        warning.setSummary("Anyone on the same Wi-Fi network can obtain a root shell "
                + "while wireless ADB is enabled. Enable it only on a trusted "
                + "network and turn it off when finished.");
        warning.setSelectable(false);
        screen.addPreference(warning);

        mEnabled = new CheckBoxPreference(this);
        mEnabled.setKey("n3ds_wireless_adb_enabled");
        mEnabled.setPersistent(false);
        mEnabled.setTitle("Enable wireless ADB");
        mEnabled.setOnPreferenceChangeListener(this);
        screen.addPreference(mEnabled);

        mAddress = new Preference(this);
        mAddress.setKey("n3ds_wireless_adb_address");
        mAddress.setTitle("Connection address");
        mAddress.setSelectable(false);
        mAddress.setPersistent(false);
        screen.addPreference(mAddress);

        mInstructions = new Preference(this);
        mInstructions.setKey("n3ds_wireless_adb_instructions");
        mInstructions.setTitle("How to connect");
        mInstructions.setSelectable(false);
        mInstructions.setPersistent(false);
        screen.addPreference(mInstructions);
    }

    @Override
    protected void onResume() {
        super.onResume();
        mHandler.removeCallbacks(mRefresh);
        mHandler.post(mRefresh);
    }

    @Override
    protected void onPause() {
        mHandler.removeCallbacks(mRefresh);
        super.onPause();
    }

    public boolean onPreferenceChange(Preference preference, Object newValue) {
        if (preference != mEnabled) {
            return false;
        }
        boolean enabled = Boolean.TRUE.equals(newValue);
        // [3ds] Wireless ADB: init owns the adbd lifetime; Settings only
        // publishes the requested TCP port (5555 = on, anything else = off).
        SystemProperties.set("service.adb.tcp.port", enabled ? "5555" : "0");
        refreshState();
        return true;
    }

    private void refreshState() {
        boolean enabled = "5555".equals(
                SystemProperties.get("service.adb.tcp.port", "0"));
        // [3ds] Wireless ADB: a request is not a listener.  init reports
        // the daemon lifetime; adbd reports readiness only after its TCP
        // listener is actually bound and listening.
        boolean running = "running".equals(
                SystemProperties.get("init.svc.adbd", ""));
        boolean ready = running && "5555".equals(
                SystemProperties.get("sys.adb.tcp.ready", ""));
        String ip = getWifiAddress();
        mEnabled.setChecked(enabled);
        if (!enabled) {
            mEnabled.setSummary("Off (recommended when not actively debugging)");
        } else if (ready) {
            mEnabled.setSummary("Listening on TCP port 5555");
        } else if (running) {
            mEnabled.setSummary("Starting; waiting for TCP listener");
        } else {
            mEnabled.setSummary("Requested, but daemon is not running; check logs");
        }
        mAddress.setSummary(ip == null
                ? "Connect to Wi-Fi to obtain an IP address"
                : ip + ":" + ADB_PORT);
        String target = ip == null ? "<3ds-ip>" : ip;
        String nl = String.valueOf((char) 10);
        mInstructions.setSummary(
                "adb connect " + target + ":" + ADB_PORT + nl
                + "adb devices" + nl
                + "adb shell" + nl
                + "adb disconnect " + target + ":" + ADB_PORT);
    }

    private String getWifiAddress() {
        try {
            WifiManager wifi = (WifiManager) getSystemService(WIFI_SERVICE);
            WifiInfo info = wifi == null ? null : wifi.getConnectionInfo();
            int address = info == null ? 0 : info.getIpAddress();
            if (address == 0) {
                return null;
            }
            // WifiInfo reports the IPv4 address little-endian.
            return (address & 0xff) + "." + ((address >> 8) & 0xff) + "."
                    + ((address >> 16) & 0xff) + "." + ((address >> 24) & 0xff);
        } catch (RuntimeException e) {
            return null;
        }
    }
}
'''

XML = '''<?xml version="1.0" encoding="utf-8"?>
<!-- [3ds] Cyano3DS settings -->
<PreferenceScreen xmlns:android="http://schemas.android.com/apk/res/android"
    android:title="@string/cyano3ds_settings_title">

    <PreferenceCategory android:title="@string/cyano3ds_category_display">
        <EditTextPreference
            android:key="cyano3ds_brightness"
            android:title="@string/cyano3ds_brightness_title"
            android:summary="@string/cyano3ds_brightness_summary"
            android:dialogTitle="@string/cyano3ds_brightness_title"
            android:inputType="number"
            android:persistent="false" />
        <EditTextPreference
            android:key="cyano3ds_brightness_top"
            android:title="@string/cyano3ds_brightness_top_title"
            android:summary="@string/cyano3ds_brightness_top_summary"
            android:dialogTitle="@string/cyano3ds_brightness_top_title"
            android:inputType="number"
            android:persistent="false" />
        <ListPreference
            android:key="cyano3ds_screen_timeout"
            android:title="@string/cyano3ds_screen_timeout_title"
            android:summary="@string/cyano3ds_screen_timeout_summary"
            android:dialogTitle="@string/cyano3ds_screen_timeout_title"
            android:entries="@array/cyano3ds_screen_timeout_entries"
            android:entryValues="@array/cyano3ds_screen_timeout_values"
            android:defaultValue="-1"
            android:persistent="false" />
        <ListPreference
            android:key="cyano3ds_animation_scale"
            android:title="@string/cyano3ds_animation_scale_title"
            android:summary="@string/cyano3ds_animation_scale_summary"
            android:dialogTitle="@string/cyano3ds_animation_scale_title"
            android:entries="@array/cyano3ds_animation_scale_entries"
            android:entryValues="@array/cyano3ds_animation_scale_values"
            android:defaultValue="0"
            android:persistent="false" />
        <Preference
            android:key="cyano3ds_auto_brightness_info"
            android:title="@string/cyano3ds_auto_brightness_title"
            android:summary="@string/cyano3ds_auto_brightness_summary"
            android:enabled="false"
            android:selectable="false"
            android:persistent="false" />
        <Preference
            android:key="cyano3ds_restart_note"
            android:title="@string/cyano3ds_restart_note_title"
            android:summary="@string/cyano3ds_restart_note_summary"
            android:selectable="false"
            android:persistent="false" />
    </PreferenceCategory>

    <PreferenceCategory android:title="@string/cyano3ds_category_power">
        <ListPreference
            android:key="cyano3ds_power_mode"
            android:title="@string/cyano3ds_power_mode_title"
            android:summary="@string/cyano3ds_power_mode_legacy_summary"
            android:dialogTitle="@string/cyano3ds_power_mode_title"
            android:entries="@array/cyano3ds_power_mode_entries"
            android:entryValues="@array/cyano3ds_power_mode_values"
            android:defaultValue="legacy"
            android:persistent="false" />
        <CheckBoxPreference
            android:key="cyano3ds_lid_sleep_legacy"
            android:title="@string/cyano3ds_lid_sleep_title"
            android:summary="@string/cyano3ds_lid_sleep_summary"
            android:defaultValue="true"
            android:persistent="false" />
        <ListPreference
            android:key="cyano3ds_suspend_mode"
            android:title="@string/cyano3ds_suspend_mode_title"
            android:summary="@string/cyano3ds_suspend_mode_summary"
            android:dialogTitle="@string/cyano3ds_suspend_mode_title"
            android:entries="@array/cyano3ds_suspend_mode_entries"
            android:entryValues="@array/cyano3ds_suspend_mode_values"
            android:defaultValue="light"
            android:persistent="false" />
        <Preference
            android:key="cyano3ds_deep_pdn_note"
            android:title="@string/cyano3ds_deep_pdn_note_title"
            android:summary="@string/cyano3ds_deep_pdn_note_summary"
            android:enabled="false"
            android:selectable="false"
            android:persistent="false" />
        <ListPreference
            android:key="cyano3ds_power_key"
            android:title="@string/cyano3ds_power_key_title"
            android:summary="@string/cyano3ds_power_key_summary"
            android:dialogTitle="@string/cyano3ds_power_key_title"
            android:entries="@array/cyano3ds_power_key_entries"
            android:entryValues="@array/cyano3ds_power_key_values"
            android:defaultValue="android"
            android:persistent="false" />
    </PreferenceCategory>

    <PreferenceCategory android:title="@string/cyano3ds_category_system">
        <CheckBoxPreference
            android:key="cyano3ds_jit"
            android:title="@string/cyano3ds_jit_title"
            android:summary="@string/cyano3ds_jit_summary"
            android:defaultValue="true"
            android:persistent="false" />
        <ListPreference
            android:key="cyano3ds_console_log"
            android:title="@string/cyano3ds_console_log_title"
            android:summary="@string/cyano3ds_console_log_summary"
            android:dialogTitle="@string/cyano3ds_console_log_title"
            android:entries="@array/cyano3ds_console_log_entries"
            android:entryValues="@array/cyano3ds_console_log_values"
            android:defaultValue="W"
            android:persistent="false" />
        <CheckBoxPreference
            android:key="cyano3ds_diag"
            android:title="@string/cyano3ds_diag_title"
            android:summary="@string/cyano3ds_diag_summary"
            android:defaultValue="false"
            android:persistent="false" />
        <CheckBoxPreference
            android:key="cyano3ds_selftest"
            android:title="@string/cyano3ds_selftest_title"
            android:summary="@string/cyano3ds_selftest_summary"
            android:defaultValue="true"
            android:persistent="false" />
        <!-- [3ds] Wireless ADB -->
        <PreferenceScreen
            android:title="@string/cyano3ds_wireless_adb_title"
            android:summary="@string/cyano3ds_wireless_adb_summary">
            <intent
                android:action="android.intent.action.MAIN"
                android:targetPackage="com.android.settings"
                android:targetClass="com.android.settings.WirelessAdbSettings" />
        </PreferenceScreen>
    </PreferenceCategory>

    <PreferenceCategory android:title="@string/cyano3ds_category_actions">
        <Preference
            android:key="cyano3ds_calibrate"
            android:title="@string/cyano3ds_calibrate_title"
            android:summary="@string/cyano3ds_calibrate_summary"
            android:persistent="false" />
        <Preference
            android:key="cyano3ds_inputtest"
            android:title="@string/cyano3ds_inputtest_title"
            android:summary="@string/cyano3ds_inputtest_summary"
            android:persistent="false" />
    </PreferenceCategory>
</PreferenceScreen>
'''

STRINGS = '''<?xml version="1.0" encoding="utf-8"?>
<!-- [3ds] Cyano3DS settings -->
<resources>
    <string name="cyano3ds_settings_title">Cyano3DS settings</string>

    <string name="cyano3ds_category_display">Display</string>
    <string name="cyano3ds_category_power">Power / sleep</string>
    <string name="cyano3ds_category_system">System</string>
    <string name="cyano3ds_category_actions">Actions</string>

    <string name="cyano3ds_brightness_title">Bottom screen brightness</string>
    <string name="cyano3ds_brightness_summary">0-255, empty to use default</string>
    <string name="cyano3ds_brightness_top_title">Top screen brightness</string>
    <string name="cyano3ds_brightness_top_summary">0-255, empty to use default</string>
    <string name="cyano3ds_brightness_current">Current: </string>
    <string name="cyano3ds_brightness_invalid">Enter a value between 0 and 255</string>

    <string name="cyano3ds_screen_timeout_title">Screen timeout</string>
    <string name="cyano3ds_screen_timeout_summary">Automatic screen-off and sleep (default never)</string>
    <string name="cyano3ds_animation_scale_title">Animation scale</string>
    <string name="cyano3ds_animation_scale_summary">Window and transition animation speed</string>
    <string name="cyano3ds_auto_brightness_title">Auto brightness</string>
    <string name="cyano3ds_auto_brightness_summary">Disabled in this build (config_automatic_brightness_available=false)</string>
    <string name="cyano3ds_restart_note_title">Changes are applied on next restart</string>
    <string name="cyano3ds_restart_note_summary">Applied on next restart. CYANO3DS card flags still override these settings.</string>

    <string name="cyano3ds_power_mode_title">Power &amp; sleep mode</string>
    <string name="cyano3ds_power_mode_legacy_summary">Legacy 3DS: short-press power off, kernel lid sleep, no lock screen, screen stays on</string>
    <string name="cyano3ds_power_mode_android_summary">Android: screen timeout, lock screen, power menu, Android lid sleep</string>
    <string name="cyano3ds_lid_sleep_title">Sleep when lid closes</string>
    <string name="cyano3ds_lid_sleep_summary">On by default in Legacy mode; off by default in Android mode</string>
    <string name="cyano3ds_lid_sleep_legacy_on">Enabled (default in Legacy mode: kernel lid sleep, no lock screen)</string>
    <string name="cyano3ds_lid_sleep_legacy_off">Disabled (Legacy mode kernel lid sleep turned off)</string>
    <string name="cyano3ds_lid_sleep_android_on">Enabled (Android mode: SW_LID sleep + lock screen)</string>
    <string name="cyano3ds_lid_sleep_android_off">Disabled (default in Android mode)</string>
    <string name="cyano3ds_suspend_mode_title">Suspend mode</string>
    <string name="cyano3ds_suspend_mode_summary">Light screen-off sleep only; deep PDN is disabled until FCRAM self-refresh exists</string>
    <string name="cyano3ds_deep_pdn_note_title">Deep PDN</string>
    <string name="cyano3ds_deep_pdn_note_summary">Deep PDN sleep is disabled until FCRAM self-refresh is supported</string>
    <string name="cyano3ds_power_key_title">Power button behavior (Android mode)</string>
    <string name="cyano3ds_power_key_summary">Only used in Android mode. Default: Android screen off / power menu</string>

    <string name="cyano3ds_jit_title">Enable Dalvik JIT</string>
    <string name="cyano3ds_jit_summary">On by default (off = nojit)</string>
    <string name="cyano3ds_jit_on">On (default)</string>
    <string name="cyano3ds_jit_off">Off (nojit)</string>
    <string name="cyano3ds_console_log_title">Console log level</string>
    <string name="cyano3ds_console_log_summary">Kernel console log level (default W)</string>
    <string name="cyano3ds_diag_title">Boot diagnostics</string>
    <string name="cyano3ds_diag_summary">Run extra boot probes</string>
    <string name="cyano3ds_selftest_title">Run self-test at boot</string>
    <string name="cyano3ds_selftest_summary">Write CYANO3DS/selftest.txt after boot</string>

    <string name="cyano3ds_wireless_adb_title">Wireless ADB</string>
    <string name="cyano3ds_wireless_adb_summary">Root shell over Wi-Fi (TCP port 5555) for debugging</string>
    <string name="cyano3ds_wireless_adb_warning_title">Security warning</string>
    <string name="cyano3ds_wireless_adb_warning_summary">Anyone on the same Wi-Fi network gets a root shell while this is on</string>
    <string name="cyano3ds_wireless_adb_enable_title">Enable wireless ADB</string>
    <string name="cyano3ds_wireless_adb_off">Off (recommended when not actively debugging)</string>
    <string name="cyano3ds_wireless_adb_listening">Listening on TCP port 5555</string>
    <string name="cyano3ds_wireless_adb_starting">Starting; waiting for TCP listener</string>
    <string name="cyano3ds_wireless_adb_not_running">Requested, but daemon is not running; check logs</string>
    <string name="cyano3ds_wireless_adb_address_title">Connection address</string>
    <string name="cyano3ds_wireless_adb_no_ip">Connect to Wi-Fi to obtain an IP address</string>
    <string name="cyano3ds_wireless_adb_how_title">How to connect</string>

    <string name="cyano3ds_calibrate_title">Calibrate touch screen</string>
    <string name="cyano3ds_calibrate_summary">Run touch calibration on next restart</string>
    <string name="cyano3ds_inputtest_title">Touch input test</string>
    <string name="cyano3ds_inputtest_summary">Run touch input test on next restart</string>
    <string name="cyano3ds_enabled">Enabled</string>
    <string name="cyano3ds_disabled">Disabled</string>

    <string-array name="cyano3ds_screen_timeout_entries">
        <item>Never (keep screen on)</item>
        <item>15 seconds</item>
        <item>30 seconds</item>
        <item>1 minute</item>
        <item>2 minutes</item>
        <item>5 minutes</item>
        <item>10 minutes</item>
        <item>30 minutes</item>
    </string-array>
    <string-array name="cyano3ds_screen_timeout_values">
        <item>-1</item>
        <item>15000</item>
        <item>30000</item>
        <item>60000</item>
        <item>120000</item>
        <item>300000</item>
        <item>600000</item>
        <item>1800000</item>
    </string-array>

    <string-array name="cyano3ds_animation_scale_entries">
        <item>Off</item>
        <item>0.5x</item>
        <item>1x</item>
        <item>1.5x</item>
        <item>2x</item>
        <item>5x</item>
        <item>10x</item>
    </string-array>
    <string-array name="cyano3ds_animation_scale_values">
        <item>0</item>
        <item>0.5</item>
        <item>1</item>
        <item>1.5</item>
        <item>2</item>
        <item>5</item>
        <item>10</item>
    </string-array>

    <string-array name="cyano3ds_console_log_entries">
        <item>Off</item>
        <item>Verbose (V)</item>
        <item>Debug (D)</item>
        <item>Info (I)</item>
        <item>Warning (W)</item>
        <item>Error (E)</item>
        <item>Fatal (F)</item>
    </string-array>
    <string-array name="cyano3ds_console_log_values">
        <item>off</item>
        <item>V</item>
        <item>D</item>
        <item>I</item>
        <item>W</item>
        <item>E</item>
        <item>F</item>
    </string-array>

    <string-array name="cyano3ds_suspend_mode_entries">
        <item>Light screen-off sleep (default, safe)</item>
    </string-array>
    <string-array name="cyano3ds_suspend_mode_values">
        <item>light</item>
    </string-array>

    <string-array name="cyano3ds_power_mode_entries">
        <item>Legacy 3DS (default)</item>
        <item>Android (phone-like)</item>
    </string-array>
    <string-array name="cyano3ds_power_mode_values">
        <item>legacy</item>
        <item>android</item>
    </string-array>

    <string-array name="cyano3ds_power_key_entries">
        <item>Android (screen off / power menu)</item>
        <item>Power off (shutdown)</item>
    </string-array>
    <string-array name="cyano3ds_power_key_values">
        <item>android</item>
        <item>shutdown</item>
    </string-array>
</resources>
'''

SETTINGS_ENTRY = '''        <!-- [3ds] Cyano3DS settings -->
        <com.android.settings.IconPreferenceScreen
            android:title="@string/cyano3ds_settings_title"
            settings:icon="@drawable/ic_settings_display">
            <intent
                android:action="android.intent.action.MAIN"
                android:targetPackage="com.android.settings"
                android:targetClass="com.android.settings.Cyano3DS" />
        </com.android.settings.IconPreferenceScreen>
'''

MANIFEST_ENTRY = '''        <!-- [3ds] Cyano3DS settings activity -->
        <activity android:name="Cyano3DS"
                android:label="@string/cyano3ds_settings_title" />
'''

WIRELESS_MANIFEST_ENTRY = '''        <!-- [3ds] Wireless ADB activity -->
        <activity android:name="WirelessAdbSettings"
                android:label="@string/cyano3ds_wireless_adb_title" />
'''


def fail(message):
    raise SystemExit("fix-cm7-settings: %s" % message)


def insert_before_sole_tag(text, tag, block, rel):
    """Insert block before the single line containing tag; refuse otherwise."""
    lines = text.splitlines(keepends=True)
    hits = [i for i, line in enumerate(lines) if line.strip() == tag]
    if len(hits) != 1:
        fail("%s: expected exactly one %s, found %d - refusing to guess"
             % (rel, tag, len(hits)))
    idx = hits[0]
    indent = lines[idx][:len(lines[idx]) - len(lines[idx].lstrip())]
    # Match the file's own line ending.
    nl = "\r\n" if lines[idx].endswith("\r\n") else "\n"
    body = block.replace("\n", nl)
    lines.insert(idx, body if body.endswith(nl) else body + nl)
    return "".join(lines)


def main():
    for rel in (JAVA_REL, WIRELESS_JAVA_REL, XML_REL, STRINGS_REL,
                SETTINGS_XML_REL, MANIFEST_REL):
        if not (SETTINGS / rel).parent.is_dir():
            fail("missing directory %s (wrong CM7_DIR?)"
                 % (SETTINGS / rel).parent)

    # Real CM7 res/drawable* dirs must provide the icon we reference.  Minimal
    # test fixtures without drawable dirs skip this check.
    drawable_dirs = [p for p in SETTINGS.glob("res/drawable*") if p.is_dir()]
    if drawable_dirs and not any(p.name.startswith("ic_settings_display.")
                                 for d in drawable_dirs for p in d.iterdir()):
        fail("missing @drawable/ic_settings_display in %s/res/drawable*"
             % SETTINGS)

    for rel, content in ((JAVA_REL, JAVA), (XML_REL, XML),
                         (STRINGS_REL, STRINGS),
                         (WIRELESS_JAVA_REL, JAVA_WIRELESS)):
        target = SETTINGS / rel
        marker = WIRELESS_MARK if rel == WIRELESS_JAVA_REL else MARK
        if target.exists() and marker not in target.read_text(errors="replace"):
            fail("%s already exists without the %r marker - refusing to "
                 "overwrite" % (target, marker))
        if rel.endswith(".xml"):
            try:
                ET.fromstring(content)
            except ET.ParseError as e:
                fail("generated %s is not well-formed XML: %s" % (rel, e))

    settings_xml = SETTINGS / SETTINGS_XML_REL
    manifest = SETTINGS / MANIFEST_REL
    if not settings_xml.is_file():
        fail("missing %s" % settings_xml)
    if not manifest.is_file():
        fail("missing %s" % manifest)

    s_text = settings_xml.read_text(errors="replace")
    m_text = manifest.read_text(errors="replace")
    planned = {}

    if MARK in s_text:
        print("    Settings/res/xml/settings.xml: already patched")
    else:
        planned[settings_xml] = insert_before_sole_tag(
            s_text, "</PreferenceScreen>", SETTINGS_ENTRY, SETTINGS_XML_REL)

    manifest_planned = m_text
    if "<!-- [3ds] Cyano3DS settings activity -->" not in m_text:
        manifest_planned = insert_before_sole_tag(
            manifest_planned, "</application>", MANIFEST_ENTRY, MANIFEST_REL)
    if "<!-- [3ds] Wireless ADB activity -->" not in m_text:
        manifest_planned = insert_before_sole_tag(
            manifest_planned, "</application>", WIRELESS_MANIFEST_ENTRY,
            MANIFEST_REL)
    if manifest_planned != m_text:
        planned[manifest] = manifest_planned
    else:
        print("    Settings/AndroidManifest.xml: already patched")

    for rel, content in ((JAVA_REL, JAVA), (XML_REL, XML),
                         (STRINGS_REL, STRINGS),
                         (WIRELESS_JAVA_REL, JAVA_WIRELESS)):
        target = SETTINGS / rel
        if not target.exists() or target.read_text() != content:
            planned[target] = content

    # All checks passed: now write everything.
    for path, content in planned.items():
        path.write_text(content)
        print("    Settings/%s: wrote" % path.relative_to(SETTINGS))
    if not planned:
        print("    Settings: already patched")
    return 0


if __name__ == "__main__":
    sys.exit(main())
