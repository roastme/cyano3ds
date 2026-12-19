package com.cyano3ds.installtest;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.view.KeyEvent;
import android.view.View;

/**
 * Draws the test status and the two keys (A = install again, B = launch the
 * installed Hello app).  Drawing directly keeps the app free of layouts,
 * themes and resources, which is the only reliable way to start an activity
 * on this CM7 image (see port/userland/systest/README.md).
 */
final class StatusView extends View {

    static final String[] LINES = new String[8];

    private final Paint paint = new Paint();

    StatusView(Context c) {
        super(c);
        setFocusable(true);
        setFocusableInTouchMode(true);
        setKeepScreenOn(true);
        paint.setAntiAlias(true);
        paint.setTextSize(13f);
    }

    protected void onDraw(Canvas canvas) {
        canvas.drawColor(0xff101020);
        paint.setColor(0xffffffff);
        int y = 20;
        for (int i = 0; i < LINES.length; i++) {
            if (LINES[i] != null) {
                canvas.drawText(LINES[i], 8f, y, paint);
            }
            y += 18;
        }
    }

    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_A) {
            InstallTest.runInstall("key A");
            return true;
        }
        if (keyCode == KeyEvent.KEYCODE_B) {
            InstallTest.launchHello("key B");
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    static void set(int i, String text) {
        if (i >= 0 && i < LINES.length) LINES[i] = text;
    }
}
