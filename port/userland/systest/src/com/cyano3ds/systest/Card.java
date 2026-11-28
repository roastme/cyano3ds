package com.cyano3ds.systest;

import java.io.File;
import java.io.FileOutputStream;
import java.io.FileInputStream;

/** Minimal append-only result log: the card, with /data/local/tmp as fallback. */
final class Card {

    private static FileOutputStream out;
    private static String path;

    static synchronized void open() {
        if (out != null) return;
        String[] cands = {
            "/sdcard/systest.log", "/mnt/sdcard/systest.log",
            "/data/local/tmp/systest.log", "/data/systest.log",
        };
        for (int i = 0; i < cands.length; i++) {
            try {
                // truncate on open: each launch is a fresh report
                out = new FileOutputStream(cands[i], false);
                path = cands[i];
                return;
            } catch (Throwable t) {
                out = null;
            }
        }
    }

    static synchronized String path() {
        return path;
    }

    static synchronized void w(String s) {
        if (out == null) open();
        if (out == null) return;
        try {
            out.write(s.getBytes("UTF-8"));
            out.flush();
        } catch (Throwable t) {
            try {
                out.close();
            } catch (Throwable t2) {
            }
            out = null;
        }
    }
}
