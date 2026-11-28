package com.cyano3ds.systest;

import java.io.FileOutputStream;

import android.util.Log;

/**
 * The two channels that actually work in this port: logcat tag SYSTEST and a
 * plain append to the FAT card.  logcat on hardware is lossy (see the port
 * notes: `logcat -d` returns one line), so every page also lands in
 * /sdcard/systest.log as it is first rendered.
 *
 * Package-private statics only: a *private* member of one class touched from a
 * nested/inner class makes javac emit `access$` bridges, and dexopt on this
 * port SIGSEGV'd on exactly that (2026-11-14).
 */
final class Report {

    static final String TAG = "SYSTEST";

    /* /sdcard is what the guest sees (FAT partition of the card); /mnt/sdcard
     * is the raw mount.  Try both, remember the one that worked. */
    private static final String[] PATHS = {
            "/sdcard/systest.log", "/mnt/sdcard/systest.log" };

    private static String path;
    private static boolean probed;
    private static boolean truncateNext;

    static synchronized void log(String s) {
        try {
            Log.i(TAG, s);
        } catch (Throwable ignored) {
        }
        write(s + "\n");
    }

    /** Card write only (for lines that are already in logcat). */
    static synchronized void write(String s) {
        byte[] b = s.getBytes();
        if (!probed) {
            probed = true;
            for (int i = 0; i < PATHS.length; i++) {
                try {
                    FileOutputStream f = new FileOutputStream(PATHS[i], !truncateNext);
                    f.write(b);
                    f.close();
                    path = PATHS[i];
                    Log.i(TAG, "log: writing to " + path);
                    return;
                } catch (Throwable t) {
                    /* try the next path */
                }
            }
            Log.i(TAG, "log: no writable path, logcat only");
            return;
        }
        if (path == null) return;
        try {
            FileOutputStream f = new FileOutputStream(path, true);
            f.write(b);
            f.close();
        } catch (Throwable t) {
            path = null;
        }
    }

    /** Start a fresh file on the next write (a new launch, not a re-render). */
    static synchronized void reset() {
        path = null;
        probed = false;
        truncateNext = true;
    }
}
