#!/usr/bin/env python3
"""fix-cm-sleep.py: lid sleep/wake, legacy power key, clean shutdown (CM6/CM7).

Builds minimal fake CM6 (Froyo) and CM7 (Gingerbread) trees holding the stock
PhoneWindowManager / ShutdownThread anchors, runs fix-cm-sleep.py twice to
prove idempotence (byte-identical output), checks the [3ds] markers landed in
both files, checks missing/unknown anchors are refused without any writes, and
checks scan-cm-source.py accepts a patched fake tree with the new markers.
"""
from t3ds import *

import importlib.util
import pathlib
import sys
import tempfile

FIX = SCRIPTS / "fix-cm-sleep.py"
SCAN = SCRIPTS / "scan-cm-source.py"


def load(filename, name):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / filename)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


fix = load("fix-cm-sleep.py", "fix_cm_sleep")
scan = load("scan-cm-source.py", "scan_cm_source")

check(FIX.is_file(), "fix-cm-sleep.py is missing")
check(SCAN.is_file(), "scan-cm-source.py is missing")
if not (FIX.is_file() and SCAN.is_file()):
    done()

# Stock anchors, copied independently of the patcher (so anchor drift fails
# this test).  CM6 keeps PhoneWindowManager at the Froyo path and handles
# SW_LID inline; CM7 has a notifyLidSwitchChanged() method.
STOCK_SHUTDOWN = (
    "        // Shutdown power\n"
    "        Log.i(TAG, \"Performing low-level shutdown...\");\n"
    "        Power.shutdown();\n"
)
STOCK_ADJUST = (
    "    public void adjustConfigurationLw(Configuration config) {\n"
    "        readLidState();\n"
    "        final boolean lidOpen = !KEYBOARD_ALWAYS_HIDDEN && mLidOpen;\n"
    "        mPowerManager.setKeyboardVisibility(lidOpen);\n"
)
STOCK_UPDATE = (
    "    void updateRotation(int animFlags) {\n"
    "        mPowerManager.setKeyboardVisibility(mLidOpen);\n"
    "        int rotation = Surface.ROTATION_0;\n"
)
STOCK_CM7_LID = (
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
STOCK_CM7_READLID = (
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
STOCK_CM6_LID = (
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
STOCK_CM6_READLID = STOCK_CM7_READLID.replace(
    "getSwitchState(SW_LID)", "getSwitchState(RawInputEvent.SW_LID)")

# Stock power-key entry points and the keyguardActive anchor used by the
# legacy power button gate (verbatim from the CM7 / CM6 trees).
STOCK_CM7_INTERCEPT_START = (
    "    /** {@inheritDoc} */\n"
    "    @Override\n"
    "    public int interceptKeyBeforeQueueing(long whenNanos, int action, int flags,\n"
    "            int keyCode, int scanCode, int policyFlags, boolean isScreenOn) {\n"
)
STOCK_CM7_KEYGUARD = (
    "        // This will prevent any keys other than the power button from waking the screen\n"
    "        // when the keyguard is hidden by another activity.\n"
    "        final boolean keyguardActive = (isScreenOn ?\n"
    "                                        mKeyguardMediator.isShowingAndNotHidden() :\n"
    "                                        mKeyguardMediator.isShowing());\n"
)
STOCK_CM6_INTERCEPT_START = (
    "    /** {@inheritDoc} */\n"
    "    public int interceptKeyTq(RawInputEvent event, boolean screenIsOn) {\n"
)
STOCK_CM6_KEYGUARD = (
    "        // This will prevent any keys other than the power button from waking the screen\n"
    "        // when the keyguard is hidden by another activity.\n"
    "        final boolean keyguardActive = (screenIsOn ?\n"
    "                                        mKeyguardMediator.isShowingAndNotHidden() :\n"
    "                                        mKeyguardMediator.isShowing());\n"
)
# Small marker lines from the untouched stock Android power key handling;
# they must survive the legacy gate so "android" mode still works.
STOCK_CM7_POWER = "                    interceptPowerKeyDown(!isScreenOn || hungUp);\n"
STOCK_CM6_POWER = "                        mShouldTurnOffOnKeyUp = true;\n"
STOCK_SYSTEM_READY = (
    "    public void systemReady() {\n"
    "        // tell the keyguard\n"
    "        mKeyguardMediator.onSystemReady();\n"
    "        mSettingsObserver.observe();\n"
    "    }\n"
)
STOCK_ENABLE_KEYGUARD = (
    "    public void enableKeyguard(boolean enabled) {\n"
    "        mKeyguardMediator.setKeyguardEnabled(enabled);\n"
    "    }\n"
)
STOCK_SCREEN_OFF = (
    "    public void screenTurnedOff(int why) {\n"
    "        EventLog.writeEvent(70000, 0);\n"
    "        mKeyguardMediator.onScreenTurnedOff(why);\n"
)

STOCK_PWM = {
    "cm7": (STOCK_CM7_LID + "\n" + STOCK_CM7_READLID + "\n"
            + STOCK_ADJUST + "\n" + STOCK_UPDATE + "\n"
            + STOCK_CM7_INTERCEPT_START + STOCK_CM7_KEYGUARD + "\n"
            + STOCK_CM7_POWER + "\n"
            + STOCK_SYSTEM_READY + "\n" + STOCK_ENABLE_KEYGUARD + "\n"
            + STOCK_SCREEN_OFF),
    "cm6": (STOCK_CM6_LID + "\n" + STOCK_CM6_READLID + "\n"
            + STOCK_ADJUST + "\n" + STOCK_UPDATE + "\n"
            + STOCK_CM6_INTERCEPT_START + STOCK_CM6_KEYGUARD + "\n"
            + STOCK_CM6_POWER + "\n"
            + STOCK_SYSTEM_READY + "\n" + STOCK_ENABLE_KEYGUARD + "\n"
            + STOCK_SCREEN_OFF),
}


def write_stock_tree(root, flavor):
    root = pathlib.Path(root)
    pwm = root / fix.PWM_REL[flavor]
    st = root / fix.SHUTDOWN_REL
    pwm.parent.mkdir(parents=True, exist_ok=True)
    st.parent.mkdir(parents=True, exist_ok=True)
    pwm.write_text(STOCK_PWM[flavor])
    st.write_text(STOCK_SHUTDOWN)
    return pwm, st


def run_fix(root, flavor):
    return run([sys.executable, str(FIX), str(root), flavor])


def run_scan(root, flavor):
    return run([sys.executable, str(SCAN), str(root), flavor])


for flavor in ("cm6", "cm7"):
    with tempfile.TemporaryDirectory(prefix="cm-sleep-%s-" % flavor) as td:
        pwm, st = write_stock_tree(td, flavor)

        # 1. first application: both files patched, markers present.
        r1 = run_fix(td, flavor)
        check(r1.returncode == 0,
              "%s: fix-cm-sleep.py failed on stock tree: %s %s"
              % (flavor, r1.stdout, r1.stderr))
        pwm1, st1 = pwm.read_bytes(), st.read_bytes()
        for marker in (fix.LID_SLEEP, fix.LID_CONFIG, fix.POWER_KEY,
                       fix.KEYGUARD):
            check(marker in pwm.read_text(),
                  "%s: PhoneWindowManager lacks marker %s" % (flavor, marker))
        check(fix.SHUTDOWN in st.read_text(),
              "%s: ShutdownThread lacks marker %s" % (flavor, fix.SHUTDOWN))
        pwm_text = pwm.read_text()
        check("mPowerManager.goToSleep(SystemClock.uptimeMillis())" in pwm_text,
              "%s: lid close does not call goToSleep" % flavor)
        check("mKeyguardMediator.doLidChangeTq(" not in pwm_text,
              "%s: lid handler still calls doLidChangeTq" % flavor)

        # Power mode + power key: cached volatile fields refreshed by a
        # ContentObserver registered in systemReady(), fail-closed to legacy.
        check('private volatile boolean mCyano3dsLegacyPowerMode = true;' in pwm_text
              and 'private volatile boolean mCyano3dsLegacyPowerKey = true;' in pwm_text,
              "%s: power mode/key are not volatile cached fields" % flavor)
        check('Settings.System.getUriFor("cyano3ds_power_mode")' in pwm_text
              and 'Settings.System.getUriFor("cyano3ds_power_key")' in pwm_text
              and pwm_text.count('registerContentObserver(') == 2,
              "%s: systemReady() does not register both power observers" % flavor)
        check('!"android".equals(mode)' in pwm_text
              and '"shutdown".equals(key)' in pwm_text,
              "%s: power mode/key settings are not read" % flavor)
        check('if (changed && mKeyguardMediator != null)' in pwm_text
              and 'mKeyguardMediator.setKeyguardEnabled(!legacyMode);' in pwm_text,
              "%s: runtime power mode switch does not update keyguard" % flavor)
        ready = pwm_text[pwm_text.index("    public void systemReady() {"):]
        ready = ready[:ready.index("    public void enableKeyguard(")]
        check(ready.count("{") == ready.count("}"),
              "%s: systemReady() has unbalanced braces" % flavor)
        check(ready.index("cyano3dsRefreshPowerSettings()")
              < ready.index("if (cyano3dsLegacyPowerMode())"),
              "%s: power settings are not refreshed before legacy keyguard check"
              % flavor)
        check(ready.index('registerContentObserver(')
              < ready.index("if (cyano3dsLegacyPowerMode())"),
              "%s: observers are not registered before legacy keyguard check"
              % flavor)
        check(ready.index("mKeyguardMediator.onSystemReady();")
              < ready.index("mSettingsObserver.observe();"),
              "%s: systemReady() closed prematurely before trailing statement"
              % flavor)
        check('mKeyguardMediator.setKeyguardEnabled(false);' in pwm_text
              and 'mKeyguardMediator.setKeyguardEnabled(enabled && !cyano3dsLegacyPowerMode());'
              in pwm_text,
              "%s: PhoneWindowManager does not suppress keyguard in legacy mode"
              % flavor)
        check('if (rc != 0)' in pwm_text
              and 'mCyano3dsPowerShutdownStarted = false;' in pwm_text,
              "%s: non-zero pre-shutdown does not reset the latch" % flavor)
        check('&& cyano3dsLegacyPowerKey()' in pwm_text
              and 'return 0;' in pwm_text
              and ('mPowerKeyHandled = true;' if flavor == "cm7"
                   else 'mShouldTurnOffOnKeyUp = false;') in pwm_text,
              "%s: legacy power key does not bypass Android power handling"
              % flavor)
        check('mCyano3dsPowerShutdownStarted' in pwm_text
              and 'new Thread(new Runnable()' in pwm_text
              and 'java.lang.Process p = Runtime.getRuntime().exec("/bin/pre-shutdown")'
              in pwm_text,
              "%s: legacy power key does not launch pre-shutdown once in a "
              "background thread" % flavor)
        check(pwm_text.count("Process p =")
              == pwm_text.count("java.lang.Process p ="),
              "%s: PhoneWindowManager's android.os.Process import shadows "
              "java.lang.Process" % flavor)
        intercept_decl = pwm_text.index(
            "public int interceptKeyBeforeQueueing" if flavor == "cm7"
            else "public int interceptKeyTq")
        helper_decl = pwm_text.index(
            "private boolean cyano3dsLegacyPowerKey()")
        check(helper_decl < intercept_decl,
              "%s: power key helper methods are nested inside "
              "interceptKey* (invalid Java)" % flavor)
        check(pwm_text.count("private boolean cyano3dsLegacyPowerKey()") == 1
              and pwm_text.count("private void cyano3dsStartPowerShutdown()") == 1,
              "%s: power key helper methods duplicated" % flavor)
        stock_power = (STOCK_CM7_POWER if flavor == "cm7" else STOCK_CM6_POWER)
        check(stock_power in pwm_text,
              "%s: stock Android power key handling was removed" % flavor)
        gate_line = ("keyCode == KeyEvent.KEYCODE_POWER && "
                     "cyano3dsLegacyPowerKey()" if flavor == "cm7"
                     else "event.keycode == KeyEvent.KEYCODE_POWER")
        check(gate_line in pwm_text,
              "%s: legacy power key gate does not match %s" % (flavor, gate_line))
        st_text = st.read_text()
        check("Runtime.getRuntime().exec(\"/bin/pre-shutdown\")" in st_text,
              "%s: no pre-shutdown exec in ShutdownThread" % flavor)
        check(st_text.count("Power.shutdown();") == 1,
              "%s: Power.shutdown() duplicated or removed" % flavor)
        reboot_var = "reboot" if flavor == "cm7" else "mReboot"
        check("if (!%s)" % reboot_var in st_text,
              "%s: pre-shutdown not gated to the non-reboot path" % flavor)

        # 2. second application: byte-identical (idempotent).
        r2 = run_fix(td, flavor)
        check(r2.returncode == 0,
              "%s: second fix-cm-sleep.py run failed: %s" % (flavor, r2.stderr))
        check(pwm.read_bytes() == pwm1,
              "%s: PhoneWindowManager changed on second run" % flavor)
        check(st.read_bytes() == st1,
              "%s: ShutdownThread changed on second run" % flavor)

        # 3. scan-cm-source.py: fails before patching (new markers missing),
        #    passes once the sleep markers landed.  Build a full fake tree
        #    from scan's own check list for all the other [3ds] markers.
        with tempfile.TemporaryDirectory(prefix="cm-scan-%s-" % flavor) as sd:
            for rel, all_of, any_of in scan.CHECKS[flavor]:
                f = pathlib.Path(sd) / rel
                f.parent.mkdir(parents=True, exist_ok=True)
                parts = list(all_of)
                if any_of:
                    parts.append(any_of[0])
                f.write_text("\n".join(parts) + "\n")
            spwm = pathlib.Path(sd) / fix.PWM_REL[flavor]
            sst = pathlib.Path(sd) / fix.SHUTDOWN_REL
            spwm.write_text(STOCK_PWM[flavor])
            sst.write_text(STOCK_SHUTDOWN)
            before = run_scan(sd, flavor)
            check(before.returncode != 0,
                  "%s: scan accepted an unpatched sleep tree" % flavor)
            check(fix.LID_SLEEP in before.stdout
                  or fix.POWER_KEY in before.stdout
                  or fix.SHUTDOWN in before.stdout,
                  "%s: scan did not report the new sleep markers: %s"
                  % (flavor, before.stdout))
            patched = run_fix(sd, flavor)
            check(patched.returncode == 0,
                  "%s: fix failed on scan tree: %s" % (flavor, patched.stderr))
            after = run_scan(sd, flavor)
            check(after.returncode == 0,
                  "%s: scan rejected a patched tree: %s %s"
                  % (flavor, after.stdout, after.stderr))

        # 4. unknown / missing anchors are refused WITHOUT any writes.
        with tempfile.TemporaryDirectory(prefix="cm-bad-%s-" % flavor) as bd:
            bpwm, bst = write_stock_tree(bd, flavor)
            bpwm.write_text(bpwm.read_text().replace(
                "doLidChangeTq(mLidOpen)", "doLidChangeTq(mLidOpenX)"))
            b1 = bpwm.read_bytes()
            b2 = bst.read_bytes()
            bad = run_fix(bd, flavor)
            check(bad.returncode != 0,
                  "%s: fix accepted an unknown lid anchor" % flavor)
            check(bpwm.read_bytes() == b1 and bst.read_bytes() == b2,
                  "%s: unknown anchor still wrote files" % flavor)
        with tempfile.TemporaryDirectory(prefix="cm-badpower-%s-" % flavor) as bd:
            bpwm, bst = write_stock_tree(bd, flavor)
            bpwm.write_text(bpwm.read_text().replace(
                "final boolean keyguardActive", "final boolean keyguardInactive"))
            b1, b2 = bpwm.read_bytes(), bst.read_bytes()
            bad = run_fix(bd, flavor)
            check(bad.returncode != 0,
                  "%s: fix accepted an unknown power key anchor" % flavor)
            check(bpwm.read_bytes() == b1 and bst.read_bytes() == b2,
                  "%s: unknown power key anchor still wrote files" % flavor)
        with tempfile.TemporaryDirectory(prefix="cm-missing-%s-" % flavor) as md:
            missing = run_fix(md, flavor)
            check(missing.returncode != 0,
                  "%s: fix accepted a tree with no source files" % flavor)
            check(not any(pathlib.Path(md).rglob("*.*")),
                  "%s: fix created files in an empty tree" % flavor)

done()
