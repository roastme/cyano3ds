#!/usr/bin/env python3
# fix-cm-sleep.py - route the 3DS shell lid through Android's normal
#                   sleep/wake flow, and flush logs/data on power-menu shutdown
#                   (CM6 Froyo and CM7 Gingerbread source trees).
#
# The kernel reports EV_SW / SW_LID from the shell sensor.  Stock
# Gingerbread/Froyo PhoneWindowManager treats SW_LID as a laptop keyboard
# slider: on lid close it forces config_lidOpenRotation and hard-keyboard
# visibility, and its "awake" bookkeeping is not a normal screen-off.  On a
# 3DS the lid is just an open/closed sensor, so this patcher replaces that
# handling with:
#   * lid close  -> LocalPowerManager.goToSleep(now) -- the normal
#     PowerManagerService screen-off path, which calls the keyguard's
#     onScreenTurnedOff() (same flow as the power button / timeout);
#   * lid open   -> onWakeKeyWhenKeyguardShowingTq(KEYCODE_POWER) when the
#     keyguard is showing (stock lock screen), else userActivity() to wake;
#   * always update mLidOpen, but never call doLidChangeTq(), updateRotation()
#     from the lid event, or let SW_LID drive keyboard/rotation config.
#     readLidState() stops querying SW_LID; adjustConfigurationLw() and
#     updateRotation() keep the hard-keyboard state fixed.  This preserves the
#     state the 3DS had before it reported SW_LID (mLidOpen == false in config
#     paths) so lid motion cannot rotate the screen or toggle a keyboard.
#
# The Android power menu ends in ShutdownThread -> Power.shutdown(), the
# native reboot() syscall, which only syncs: it never flushes the /mnt/probe
# tmpfs logs or runs /bin/dataflush.  This patcher inserts a bounded
# Runtime.exec("/bin/pre-shutdown") on the non-reboot path only, before
# Power.shutdown().  /bin/pre-shutdown (initramfs) flushes the card logs,
# syncs /data, then poweroff -f; if it is missing, fails or hangs (10 s), the
# original Power.shutdown() still runs.  The ACTION_SHUTDOWN broadcast and
# radio/MountService waits already happened earlier in the same method, so
# they are not repeated, and the reboot path is left untouched.
#
# The physical POWER button belongs to Android.
# A switchable cyano3ds_power_mode setting ("legacy" | "android", default
# "legacy") controls both power key handling and keyguard suppression:
#   * In legacy mode (null or anything other than "android"),
#     PhoneWindowManager suppresses the keyguard (mKeyguardMediator.setKeyguardEnabled(false)
#     before onSystemReady() and onScreenTurnedOff(), plus enableKeyguard()
#     gated off) and keeps the power-key gate as a harmless fallback behind
#     /bin/powerkey's EVIOCGRAB.
#   * In android mode, the keyguard is left stock and cyano3ds_power_key
#     defaults to Android screen-off/power-menu unless explicitly set to
#     "shutdown".
#
# No extra power.c / autosleep patch: CM6/CM7 set_screen_state() writes
# mem/on to /sys/power/state and the kernel track handles 'on' cancel and
# wakelock retry, so stock power HAL behaviour is correct.
#
# Lid sleep is gated on the kernel/initramfs arming gate (input is not
# delivered until Android bootCompleted + 15 s); PhoneWindowManager has no
# boot-completed flag of its own, and goToSleep() during early boot is a
# harmless no-op, so no extra Android-side gate is added.
#
# Usage:
#   python3 port/scripts/fix-cm-sleep.py <CM6|CM7_DIR> <cm6|cm7>
#
# Idempotent ([3ds] markers); refuses unknown/missing anchors and writes
# nothing when any file or anchor does not match.

import pathlib
import sys

LID_SLEEP = "[3ds] lid sleep via PowerManager"
LID_CONFIG = "[3ds] lid does not drive keyboard/rotation"
SHUTDOWN = "[3ds] pre-shutdown via Runtime.exec"
POWER_KEY = "[3ds] legacy power button shutdown"
KEYGUARD = "[3ds] legacy keyguard suppression"

PWM_REL = {
    "cm7": ("frameworks/base/policy/src/com/android/internal/policy/impl/"
            "PhoneWindowManager.java"),
    "cm6": ("frameworks/policies/base/phone/com/android/internal/policy/impl/"
            "PhoneWindowManager.java"),
}
SHUTDOWN_REL = ("frameworks/base/core/java/com/android/internal/app/"
                "ShutdownThread.java")

# ---------------------------------------------------------------------------
# CM7 (Gingerbread) stock anchors -- exact text from the gb-release-7.2 tree.
# ---------------------------------------------------------------------------
CM7_NOTIFY = (
    "    public void notifyLidSwitchChanged(long whenNanos, boolean lidOpen) {\n"
    "        // lid changed state\n"
    "        mLidOpen = lidOpen;\n"
    "        boolean awakeNow = mKeyguardMediator.doLidChangeTq(mLidOpen);\n"
    "        updateRotation(Surface.FLAGS_ORIENTATION_ANIMATION_DISABLE);\n"
    "        if (awakeNow) {\n"
    "            // If the lid opening and we don't have to keep the\n"
    "            // keyguard up, then we can turn on the screen\n"
    "            // immediately.\n"
    "            mKeyguardMediator.pokeWakelock();\n"
    "        } else if (keyguardIsShowingTq()) {\n"
    "            if (mLidOpen) {\n"
    "                // If we are opening the lid and not hiding the\n"
    "                // keyguard, then we need to have it turn on the\n"
    "                // screen once it is shown.\n"
    "                mKeyguardMediator.onWakeKeyWhenKeyguardShowingTq(\n"
    "                        KeyEvent.KEYCODE_POWER);\n"
    "            }\n"
    "        } else {\n"
    "            // Light up the keyboard if we are sliding up.\n"
    "            if (mLidOpen) {\n"
    "                mPowerManager.userActivity(SystemClock.uptimeMillis(), false,\n"
    "                        LocalPowerManager.BUTTON_EVENT);\n"
    "            } else {\n"
    "                mPowerManager.userActivity(SystemClock.uptimeMillis(), false,\n"
    "                        LocalPowerManager.OTHER_EVENT);\n"
    "            }\n"
    "        }\n"
    "    }\n"
)
CM7_NOTIFY_NEW = (
    "    public void notifyLidSwitchChanged(long whenNanos, boolean lidOpen) {\n"
    "        // [3ds] lid sleep via PowerManager: the shell reports EV_SW/\n"
    "        // SW_LID now.  It is a sleep sensor, not a keyboard slider, so\n"
    "        // use the stock screen-off/keyguard flow and skip the slider's\n"
    "        // doLidChangeTq() / updateRotation() / keyboard side effects.\n"
    "        mLidOpen = lidOpen;\n"
    "        if (!lidOpen) {\n"
    "            // Lid close -> normal sleep: screen off + keyguard.\n"
    "            mPowerManager.goToSleep(SystemClock.uptimeMillis());\n"
    "        } else if (keyguardIsShowingTq()) {\n"
    "            // Lid open -> wake to the stock lock screen.\n"
    "            mKeyguardMediator.onWakeKeyWhenKeyguardShowingTq(\n"
    "                    KeyEvent.KEYCODE_POWER);\n"
    "        } else {\n"
    "            mPowerManager.userActivity(SystemClock.uptimeMillis(), false,\n"
    "                    LocalPowerManager.BUTTON_EVENT);\n"
    "        }\n"
    "    }\n"
)

# ---------------------------------------------------------------------------
# CM6 (Froyo) stock anchors -- Froyo handles SW_LID inline in
# preprocessInputEventTq() using RawInputEvent.SW_LID (no
# notifyLidSwitchChanged method).
# ---------------------------------------------------------------------------
CM6_LID = (
    "                if (event.keycode == RawInputEvent.SW_LID) {\n"
    "                    // lid changed state\n"
    "                    mLidOpen = event.value == 0;\n"
    "                    boolean awakeNow = mKeyguardMediator.doLidChangeTq(mLidOpen);\n"
    "                    updateRotation(Surface.FLAGS_ORIENTATION_ANIMATION_DISABLE);\n"
    "                    if (awakeNow) {\n"
    "                        // If the lid opening and we don't have to keep the\n"
    "                        // keyguard up, then we can turn on the screen\n"
    "                        // immediately.\n"
    "                        mKeyguardMediator.pokeWakelock();\n"
    "                    } else if (keyguardIsShowingTq()) {\n"
    "                        if (mLidOpen) {\n"
    "                            // If we are opening the lid and not hiding the\n"
    "                            // keyguard, then we need to have it turn on the\n"
    "                            // screen once it is shown.\n"
    "                            mKeyguardMediator.onWakeKeyWhenKeyguardShowingTq(\n"
    "                                    KeyEvent.KEYCODE_POWER);\n"
    "                        }\n"
    "                    } else {\n"
    "                        // Light up the keyboard if we are sliding up.\n"
    "                        if (mLidOpen) {\n"
    "                            mPowerManager.userActivity(SystemClock.uptimeMillis(), false,\n"
    "                                    LocalPowerManager.BUTTON_EVENT);\n"
    "                        } else {\n"
    "                            mPowerManager.userActivity(SystemClock.uptimeMillis(), false,\n"
    "                                    LocalPowerManager.OTHER_EVENT);\n"
    "                        }\n"
    "                    }\n"
    "                }\n"
)
CM6_LID_NEW = (
    "                if (event.keycode == RawInputEvent.SW_LID) {\n"
    "                    // [3ds] lid sleep via PowerManager: the shell reports\n"
    "                    // EV_SW/SW_LID now.  It is a sleep sensor, not a\n"
    "                    // keyboard slider, so use the stock screen-off /\n"
    "                    // keyguard flow instead of the slider side effects.\n"
    "                    mLidOpen = event.value == 0;\n"
    "                    if (!mLidOpen) {\n"
    "                        // Lid close -> normal sleep: screen off + keyguard.\n"
    "                        mPowerManager.goToSleep(SystemClock.uptimeMillis());\n"
    "                    } else if (keyguardIsShowingTq()) {\n"
    "                        // Lid open -> wake to the stock lock screen.\n"
    "                        mKeyguardMediator.onWakeKeyWhenKeyguardShowingTq(\n"
    "                                KeyEvent.KEYCODE_POWER);\n"
    "                    } else {\n"
    "                        mPowerManager.userActivity(SystemClock.uptimeMillis(),\n"
    "                                false, LocalPowerManager.BUTTON_EVENT);\n"
    "                    }\n"
    "                }\n"
)

# readLidState(): both flavors query SW_LID through slightly different names.
CM7_READLID = (
    "    void readLidState() {\n"
    "        try {\n"
    "            int sw = mWindowManager.getSwitchState(SW_LID);\n"
    "            if (sw >= 0) {\n"
    "                mLidOpen = sw == 0;\n"
    "            }\n"
    "        } catch (RemoteException e) {\n"
    "            // Ignore\n"
    "        }\n"
    "    }\n"
)
CM6_READLID = (
    "    void readLidState() {\n"
    "        try {\n"
    "            int sw = mWindowManager.getSwitchState(RawInputEvent.SW_LID);\n"
    "            if (sw >= 0) {\n"
    "                mLidOpen = sw == 0;\n"
    "            }\n"
    "        } catch (RemoteException e) {\n"
    "            // Ignore\n"
    "        }\n"
    "    }\n"
)
READLID_NEW = (
    "    void readLidState() {\n"
    "        // [3ds] lid does not drive keyboard/rotation: never query SW_LID\n"
    "        // here.  The 3DS shell lid is a sleep sensor; mLidOpen is updated\n"
    "        // by the lid event path, not used to flip config state.\n"
    "    }\n"
)

# adjustConfigurationLw() (identical stock text in both flavors).
ADJUST_STOCK = (
    "    public void adjustConfigurationLw(Configuration config) {\n"
    "        readLidState();\n"
    "        final boolean lidOpen = !KEYBOARD_ALWAYS_HIDDEN && mLidOpen;\n"
    "        mPowerManager.setKeyboardVisibility(lidOpen);\n"
)
ADJUST_NEW = (
    "    public void adjustConfigurationLw(Configuration config) {\n"
    "        // [3ds] lid does not drive keyboard/rotation: keep the hard\n"
    "        // keyboard state fixed (SW_LID used to flip it and the rotation).\n"
    "        final boolean lidOpen = false;\n"
    "        mPowerManager.setKeyboardVisibility(lidOpen);\n"
)

# updateRotation() keyboard-visibility line (identical stock text in both).
UPDATE_STOCK = (
    "    void updateRotation(int animFlags) {\n"
    "        mPowerManager.setKeyboardVisibility(mLidOpen);\n"
    "        int rotation = Surface.ROTATION_0;\n"
)
UPDATE_NEW = (
    "    void updateRotation(int animFlags) {\n"
    "        // [3ds] lid does not drive keyboard/rotation: hard-keyboard\n"
    "        // visibility stays constant instead of following mLidOpen.\n"
    "        mPowerManager.setKeyboardVisibility(false);\n"
    "        int rotation = Surface.ROTATION_0;\n"
)

# ShutdownThread trailing block (identical stock text in both flavors); only
# the "reboot" variable name differs.
SHUT_STOCK = (
    "        // Shutdown power\n"
    "        Log.i(TAG, \"Performing low-level shutdown...\");\n"
    "        Power.shutdown();\n"
)

# ---------------------------------------------------------------------------
# Legacy power button gate.  Anchors taken verbatim from the stock CM6 Froyo
# and CM7 Gingerbread PhoneWindowManager interceptKeyTq /
# interceptKeyBeforeQueueing methods.  Both flavors have mContext (Context),
# Settings, Handler, Log, and the same keyguardActive comment block; only the
# screen-state variable name (screenIsOn vs isScreenOn) differs.
# ---------------------------------------------------------------------------
CM7_INTERCEPT_START = (
    "    /** {@inheritDoc} */\n"
    "    @Override\n"
    "    public int interceptKeyBeforeQueueing(long whenNanos, int action, int flags,\n"
    "            int keyCode, int scanCode, int policyFlags, boolean isScreenOn) {\n"
)
CM6_INTERCEPT_START = (
    "    /** {@inheritDoc} */\n"
    "    public int interceptKeyTq(RawInputEvent event, boolean screenIsOn) {\n"
)

CM7_KEYGUARD = (
    "        // This will prevent any keys other than the power button from waking the screen\n"
    "        // when the keyguard is hidden by another activity.\n"
    "        final boolean keyguardActive = (isScreenOn ?\n"
    "                                        mKeyguardMediator.isShowingAndNotHidden() :\n"
    "                                        mKeyguardMediator.isShowing());\n"
)
CM6_KEYGUARD = (
    "        // This will prevent any keys other than the power button from waking the screen\n"
    "        // when the keyguard is hidden by another activity.\n"
    "        final boolean keyguardActive = (screenIsOn ?\n"
    "                                        mKeyguardMediator.isShowingAndNotHidden() :\n"
    "                                        mKeyguardMediator.isShowing());\n"
)

POWER_KEY_HELPERS = (
    "    // [3ds] legacy power button shutdown: switchable via Settings.System\n"
    "    // \"cyano3ds_power_mode\" (\"legacy\" | \"android\", default \"legacy\").\n"
    "    // In legacy mode, /bin/powerkey normally owns KEY_POWER via EVIOCGRAB;\n"
    "    // this gate stays as a harmless fallback and suppresses the keyguard.\n"
    "    // In android mode, \"cyano3ds_power_key\" defaults to Android power\n"
    "    // behavior unless explicitly set to \"shutdown\".\n"
    "    // Both keys are cached in volatile fields and refreshed by a\n"
    "    // ContentObserver registered in systemReady() so the input thread\n"
    "    // does zero Binder IPC.\n"
    "    private static boolean mCyano3dsPowerShutdownStarted = false;\n"
    "    private volatile boolean mCyano3dsLegacyPowerMode = true;\n"
    "    private volatile boolean mCyano3dsLegacyPowerKey = true;\n"
    "\n"
    "    private boolean cyano3dsLegacyPowerMode() {\n"
    "        return mCyano3dsLegacyPowerMode;\n"
    "    }\n"
    "\n"
    "    private boolean cyano3dsLegacyPowerKey() {\n"
    "        return mCyano3dsLegacyPowerKey;\n"
    "    }\n"
    "\n"
    "    private void cyano3dsRefreshPowerSettings() {\n"
    "        boolean legacyMode = true;\n"
    "        boolean legacyKey = true;\n"
    "        if (mContext != null) {\n"
    "            try {\n"
    "                String mode = Settings.System.getString(\n"
    "                        mContext.getContentResolver(), \"cyano3ds_power_mode\");\n"
    "                legacyMode = !\"android\".equals(mode);\n"
    "                if (legacyMode) {\n"
    "                    legacyKey = true;\n"
    "                } else {\n"
    "                    String key = Settings.System.getString(\n"
    "                            mContext.getContentResolver(), \"cyano3ds_power_key\");\n"
    "                    legacyKey = \"shutdown\".equals(key);\n"
    "                }\n"
    "            } catch (Throwable t) {\n"
    "                Log.w(TAG, \"[3ds] power settings read failed\", t);\n"
    "            }\n"
    "        }\n"
    "        boolean changed = legacyMode != mCyano3dsLegacyPowerMode;\n"
    "        mCyano3dsLegacyPowerMode = legacyMode;\n"
    "        mCyano3dsLegacyPowerKey = legacyKey;\n"
    "        // Runtime power-mode switches must update the keyguard immediately\n"
    "        // (legacy -> android re-enables, android -> legacy suppresses).\n"
    "        if (changed && mKeyguardMediator != null) {\n"
    "            try {\n"
    "                mKeyguardMediator.setKeyguardEnabled(!legacyMode);\n"
    "            } catch (Throwable t) {\n"
    "                Log.w(TAG, \"[3ds] could not update keyguard\", t);\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "\n"
    "    private final android.database.ContentObserver mCyano3dsPowerSettingsObserver =\n"
    "            new android.database.ContentObserver(null) {\n"
    "                @Override\n"
    "                public void onChange(boolean selfChange) {\n"
    "                    cyano3dsRefreshPowerSettings();\n"
    "                }\n"
    "            };\n"
    "\n"
    "    private void cyano3dsStartPowerShutdown() {\n"
    "        synchronized (PhoneWindowManager.class) {\n"
    "            if (mCyano3dsPowerShutdownStarted) {\n"
    "                return;\n"
    "            }\n"
    "            mCyano3dsPowerShutdownStarted = true;\n"
    "        }\n"
    "        // Do not block system_server's input thread: /bin/pre-shutdown\n"
    "        // syncs /data and runs poweroff -f.\n"
    "        new Thread(new Runnable() {\n"
    "            public void run() {\n"
    "                try {\n"
    "                    java.lang.Process p = Runtime.getRuntime().exec(\"/bin/pre-shutdown\");\n"
    "                    int rc = p.waitFor();\n"
    "                    if (rc != 0) {\n"
    "                        Log.w(TAG, \"[3ds] legacy power shutdown exited \" + rc);\n"
    "                        synchronized (PhoneWindowManager.class) {\n"
    "                            mCyano3dsPowerShutdownStarted = false;\n"
    "                        }\n"
    "                    }\n"
    "                } catch (Throwable t) {\n"
    "                    Log.w(TAG, \"[3ds] legacy power shutdown failed\", t);\n"
    "                    synchronized (PhoneWindowManager.class) {\n"
    "                        mCyano3dsPowerShutdownStarted = false;\n"
    "                    }\n"
    "                }\n"
    "            }\n"
    "        }, \"cyano3ds-power-shutdown\").start();\n"
    "    }\n"
    "\n"
)

CM7_POWER_KEY_GATE = CM7_KEYGUARD + (
    "\n"
    "        // [3ds] legacy power button shutdown: suppress Android's power key\n"
    "        // screen-off/wake/long-press handling and run /bin/pre-shutdown once.\n"
    "        // Return 0 before `int result` is declared: no POKE_USER_ACTIVITY,\n"
    "        // no GO_TO_SLEEP, no PASS_TO_USER.\n"
    "        if (keyCode == KeyEvent.KEYCODE_POWER && cyano3dsLegacyPowerKey()) {\n"
    "            mPowerKeyHandled = true;\n"
    "            if (down) {\n"
    "                cyano3dsStartPowerShutdown();\n"
    "            }\n"
    "            return 0;\n"
    "        }\n"
)
CM6_POWER_KEY_GATE = CM6_KEYGUARD + (
    "\n"
    "        // [3ds] legacy power button shutdown: suppress Android's power key\n"
    "        // screen-off/wake/long-press handling and run /bin/pre-shutdown once.\n"
    "        // Return 0: no POKE_USER_ACTIVITY, no GO_TO_SLEEP, no PASS_TO_USER.\n"
    "        if (event.type == RawInputEvent.EV_KEY\n"
    "                && event.keycode == KeyEvent.KEYCODE_POWER\n"
    "                && cyano3dsLegacyPowerKey()) {\n"
    "            mShouldTurnOffOnKeyUp = false;\n"
    "            if (event.value != 0) {\n"
    "                cyano3dsStartPowerShutdown();\n"
    "            }\n"
    "            return 0;\n"
    "        }\n"
)

# ---------------------------------------------------------------------------
# Legacy keyguard suppression: keep the lock screen disabled in legacy mode.
# Identical anchors in stock CM6 Froyo and CM7 Gingerbread PhoneWindowManager.
# ---------------------------------------------------------------------------
SYSTEM_READY_STOCK = (
    "    public void systemReady() {\n"
    "        // tell the keyguard\n"
    "        mKeyguardMediator.onSystemReady();\n"
)
SYSTEM_READY_NEW = (
    "    public void systemReady() {\n"
    "        // [3ds] legacy keyguard suppression: keep the cached power mode/key\n"
    "        // fresh and observe Settings.System changes before deciding on the\n"
    "        // keyguard, so booting in android mode never falsely disables it.\n"
    "        cyano3dsRefreshPowerSettings();\n"
    "        if (mContext != null && mContext.getContentResolver() != null) {\n"
    "            mContext.getContentResolver().registerContentObserver(\n"
    "                    Settings.System.getUriFor(\"cyano3ds_power_mode\"),\n"
    "                    false, mCyano3dsPowerSettingsObserver);\n"
    "            mContext.getContentResolver().registerContentObserver(\n"
    "                    Settings.System.getUriFor(\"cyano3ds_power_key\"),\n"
    "                    false, mCyano3dsPowerSettingsObserver);\n"
    "        }\n"
    "        // [3ds] legacy keyguard suppression: disable keyguard before\n"
    "        // onSystemReady() runs doKeyguard() in legacy power mode.\n"
    "        if (cyano3dsLegacyPowerMode()) {\n"
    "            mKeyguardMediator.setKeyguardEnabled(false);\n"
    "        }\n"
    "        // tell the keyguard\n"
    "        mKeyguardMediator.onSystemReady();\n"
)
ENABLE_KEYGUARD_STOCK = (
    "    public void enableKeyguard(boolean enabled) {\n"
    "        mKeyguardMediator.setKeyguardEnabled(enabled);\n"
    "    }\n"
)
ENABLE_KEYGUARD_NEW = (
    "    public void enableKeyguard(boolean enabled) {\n"
    "        // [3ds] legacy keyguard suppression: ignore enableKeyguard(true)\n"
    "        // while cyano3ds_power_mode is legacy.\n"
    "        mKeyguardMediator.setKeyguardEnabled(enabled && !cyano3dsLegacyPowerMode());\n"
    "    }\n"
)
SCREEN_OFF_STOCK = (
    "    public void screenTurnedOff(int why) {\n"
    "        EventLog.writeEvent(70000, 0);\n"
    "        mKeyguardMediator.onScreenTurnedOff(why);\n"
)
SCREEN_OFF_NEW = (
    "    public void screenTurnedOff(int why) {\n"
    "        EventLog.writeEvent(70000, 0);\n"
    "        // [3ds] legacy keyguard suppression: ensure keyguard stays off\n"
    "        // on screen-off/wake in legacy power mode.\n"
    "        if (cyano3dsLegacyPowerMode()) {\n"
    "            mKeyguardMediator.setKeyguardEnabled(false);\n"
    "        }\n"
    "        mKeyguardMediator.onScreenTurnedOff(why);\n"
)


def shutdown_new(reboot_var):
    return (
        "        // [3ds] pre-shutdown via Runtime.exec: flush the card logs and\n"
        "        // /data before the native reboot() (which only syncs).  The\n"
        "        // ACTION_SHUTDOWN broadcast and radio/MountService waits above\n"
        "        // already ran -- do not repeat them.  /bin/pre-shutdown ends\n"
        "        // in `poweroff -f`; if it is missing, fails or hangs (10 s),\n"
        "        // the original Power.shutdown() below is the fallback.\n"
        "        if (!" + reboot_var + ") {\n"
        "            try {\n"
        "                Process p = Runtime.getRuntime().exec(\"/bin/pre-shutdown\");\n"
        "                boolean finished = false;\n"
        "                for (int i = 0; i < 100; i++) {  // 10 s at 100 ms\n"
        "                    try {\n"
        "                        p.exitValue();\n"
        "                        finished = true;\n"
        "                        break;\n"
        "                    } catch (IllegalThreadStateException stillRunning) {\n"
        "                        Thread.sleep(100);\n"
        "                    }\n"
        "                }\n"
        "                if (!finished) {\n"
        "                    Log.w(TAG, \"pre-shutdown timed out; falling back\");\n"
        "                    p.destroy();\n"
        "                }\n"
        "            } catch (Exception e) {\n"
        "                Log.w(TAG, \"pre-shutdown failed; falling back\", e);\n"
        "            }\n"
        "        }\n"
        "\n"
    ) + SHUT_STOCK


def patches_for(flavor):
    """Return (rel, marker, anchor, replacement, label) tuples for a flavor."""
    pwm = PWM_REL[flavor]
    lid_anchor, lid_new = (
        (CM7_NOTIFY, CM7_NOTIFY_NEW) if flavor == "cm7"
        else (CM6_LID, CM6_LID_NEW))
    read_anchor = CM7_READLID if flavor == "cm7" else CM6_READLID
    intercept_start = (CM7_INTERCEPT_START if flavor == "cm7"
                       else CM6_INTERCEPT_START)
    power_gate = (CM7_POWER_KEY_GATE if flavor == "cm7"
                  else CM6_POWER_KEY_GATE)
    reboot_var = "reboot" if flavor == "cm7" else "mReboot"
    return [
        (pwm, LID_SLEEP, lid_anchor, lid_new, "lid sleep/wake handler"),
        (pwm, LID_CONFIG, read_anchor, READLID_NEW, "readLidState()"),
        (pwm, LID_CONFIG, ADJUST_STOCK, ADJUST_NEW,
         "adjustConfigurationLw() lid use"),
        (pwm, LID_CONFIG, UPDATE_STOCK, UPDATE_NEW,
         "updateRotation() keyboard visibility"),
        (pwm, POWER_KEY, intercept_start,
         POWER_KEY_HELPERS + intercept_start, "legacy power key helpers"),
        (pwm, POWER_KEY, CM7_KEYGUARD if flavor == "cm7" else CM6_KEYGUARD,
         power_gate, "legacy power key gate"),
        (pwm, KEYGUARD, SYSTEM_READY_STOCK, SYSTEM_READY_NEW,
         "systemReady() keyguard suppression"),
        (pwm, KEYGUARD, ENABLE_KEYGUARD_STOCK, ENABLE_KEYGUARD_NEW,
         "enableKeyguard() keyguard suppression"),
        (pwm, KEYGUARD, SCREEN_OFF_STOCK, SCREEN_OFF_NEW,
         "screenTurnedOff() keyguard suppression"),
        (SHUTDOWN_REL, SHUTDOWN, SHUT_STOCK, shutdown_new(reboot_var),
         "ShutdownThread power-off path"),
    ]


def die(msg):
    print("fix-cm-sleep: error: %s" % msg, file=sys.stderr)
    raise SystemExit(1)


def main():
    if len(sys.argv) != 3 or sys.argv[2] not in ("cm6", "cm7"):
        print("usage: fix-cm-sleep.py <CM6|CM7_DIR> <cm6|cm7>",
              file=sys.stderr)
        return 2
    cm_dir = pathlib.Path(sys.argv[1])
    flavor = sys.argv[2]

    # Group patches per relative path, preserving order.
    by_rel = {}
    for rel, marker, anchor, new, label in patches_for(flavor):
        by_rel.setdefault(rel, []).append((marker, anchor, new, label))

    # Validate and transform every file in memory first: no writes until all
    # files exist and every un-patched anchor matches exactly once.
    edits = {}
    for rel, items in by_rel.items():
        path = cm_dir / rel
        if not path.is_file():
            die("no %s at %s (wrong CM_DIR / flavor?)" % (rel, path))
        original = path.read_text()
        text = original
        for marker, anchor, new, label in items:
            if marker in original:
                print("    %s: already patched (%s)" % (path.name, marker))
                continue
            count = text.count(anchor)
            if count != 1:
                die("expected exactly one %s anchor in %s, found %d - "
                    "refusing to guess" % (label, path, count))
            text = text.replace(anchor, new, 1)
        edits[path] = text

    for path, text in edits.items():
        path.write_text(text)
        print("    %s: lid sleep/wake + power key + shutdown patches applied"
              % path.name)
    return 0


if __name__ == "__main__":
    sys.exit(main())
