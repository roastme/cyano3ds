package com.cyano3ds.installtest;

import java.io.File;
import java.io.FileOutputStream;

import android.util.Log;

/**
 * Card + logcat logger.  Package-private statics only: a private member
 * touched from another class makes javac emit an access$ bridge, and dexopt
 * on this port has crashed on exactly that shape before (2026-11-14d).
 */
final class CardLog {

    static final String TAG = "INSTALLTEST";

    private static final String[] PATHS = {
            "/sdcard/installtest.log", "/mnt/sdcard/installtest.log" };

    private static String path;
    private static boolean probed;

    static synchronized void log(String s) {
        try {
            Log.i(TAG, s);
        } catch (Throwable ignored) {
        }
        write(s + "\n");
    }

    static synchronized void write(String s) {
        byte[] b = s.getBytes();
        if (!probed) {
            probed = true;
            for (int i = 0; i < PATHS.length; i++) {
                try {
                    FileOutputStream f = new FileOutputStream(PATHS[i], false);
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

    static synchronized void reset() {
        path = null;
        probed = false;
    }

    static synchronized String path() {
        return path;
    }

    static boolean exists(String p) {
        try {
            return new File(p).exists();
        } catch (Throwable t) {
            return false;
        }
    }
}
