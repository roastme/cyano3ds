package com.cyano3ds.systest;

import java.io.File;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

/**
 * Boot hook so the app can start itself on a card-driven boot.
 *
 * The CM6 (old 3DS) image has no /bin/glwatch in its initramfs, its console
 * shell is on tty0 (unreachable from 3Beans' UART console), and the
 * touchscreen needs a 5-tap calibration before a tap lands where you aimed -
 * so "start the app and read its log" needs no human at all: create
 * /sdcard/systest.auto on the card (card root, i.e. what the guest sees as
 * /sdcard), boot, and this receiver starts the activity in AUTO mode, which
 * then walks all ten pages into /sdcard/systest.log.
 *
 * Without that file this receiver does nothing at all.
 */
public class AutoStart extends BroadcastReceiver {

    public void onReceive(Context c, Intent i) {
        try {
            if (i == null || !Intent.ACTION_BOOT_COMPLETED.equals(i.getAction())) return;
            if (!autoFlag()) return;
            Report.log("AutoStart: systest.auto present, starting SysTest");
            Intent s = new Intent();
            s.setClassName("com.cyano3ds.systest", "com.cyano3ds.systest.SysTest");
            s.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            c.startActivity(s);
        } catch (Throwable t) {
            Report.log("AutoStart: failed " + t);
        }
    }

    static boolean autoFlag() {
        return new File("/sdcard/systest.auto").exists()
                || new File("/mnt/sdcard/systest.auto").exists();
    }
}
