package com.cyano3ds.systest;

import android.app.Activity;
import android.os.Bundle;

/**
 * SysTest - a Droid-Info-style probe that runs on Froyo (CM6) as well as
 * Gingerbread (CM7), because droidinfo.apk needs minSdk 9 and CM6 is API 8.
 *
 * Ten text pages, Left/Right to switch (or tap the top/bottom strip), Up/Down
 * to scroll, A/Enter to beep + reload, Y to restart the gyro test.  Every page
 * goes to logcat tag SYSTEST and to /sdcard/systest.log as it is first shown.
 *
 * Built without aapt: no resources, no layouts, no theme - the activity only
 * creates one View, which is also why it cannot hit the framework's
 * AssetManager/decor-layout crash that GLTest had to work around.
 */
public class SysTest extends Activity {

    private SysView view;

    protected void onCreate(Bundle b) {
        super.onCreate(b);
        Report.reset();
        Report.log("SysTest 1.0 starting (pid "
                + android.os.Process.myPid() + ")");
        view = new SysView(this);
        /* Over the keyguard: a boot-started test must be visible even if
         * nobody touched the lock screen (Froyo flags, API 5+). */
        try {
            getWindow().addFlags(
                    android.view.WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED
                    | android.view.WindowManager.LayoutParams.FLAG_DISMISS_KEYGUARD
                    | android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        } catch (Throwable t) {
            Report.log("SysTest: window flags failed " + t);
        }
        /* Card-driven self test: create /sdcard/systest.auto and one boot
         * writes every page to /sdcard/systest.log. */
        if (AutoStart.autoFlag()) {
            view.auto = true;
            Report.log("SysTest: AUTO mode (systest.auto present)");
            /* ASEC "Move to SD" end-to-end probe (installs Hello, moves it
             * out and back); result lands in this same log as ASEC: lines. */
            AsecProbe.start(this);
        }
        setContentView(view);
        setTitle("SysTest");
        view.setKeepScreenOn(true);
        Report.log("SysTest: content set");
    }

    protected void onResume() {
        super.onResume();
        if (view != null) view.postInvalidate();
    }

    protected void onPause() {
        super.onPause();
        Report.log("SysTest: paused");
    }
}
