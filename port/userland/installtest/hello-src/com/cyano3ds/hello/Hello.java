package com.cyano3ds.hello;

import java.io.FileOutputStream;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.Bundle;
import android.util.Log;
import android.view.View;

/**
 * Hello - the payload installed by the InstallTest app through Android's own
 * PackageInstaller.  It proves two things at once: the APK reached /data/app,
 * and its classes.dex was dexopt'd by installd's non-root dexopt (otherwise
 * the framework cannot start the activity).
 *
 * Visible on the bottom screen; also appends to /sdcard/hello.log and logcat
 * tag HELLO.
 */
public class Hello extends Activity {

    static final String TAG = "HELLO";

    protected void onCreate(Bundle b) {
        super.onCreate(b);
        log("Hello.onCreate pid=" + android.os.Process.myPid()
                + " uid=" + android.os.Process.myUid());
        setContentView(new HelloView(this));
        setTitle("Hello");
        log("Hello content set");
    }

    static void log(String s) {
        try {
            Log.i(TAG, s);
        } catch (Throwable ignored) {
        }
        append("/sdcard/hello.log", s + "\n");
        append("/mnt/sdcard/hello.log", s + "\n");
    }

    static void append(String path, String s) {
        try {
            FileOutputStream f = new FileOutputStream(path, true);
            f.write(s.getBytes());
            f.close();
        } catch (Throwable ignored) {
        }
    }

    static final class HelloView extends View {
        private final Paint paint = new Paint();

        HelloView(Context c) {
            super(c);
            paint.setAntiAlias(true);
            paint.setTextSize(16f);
        }

        protected void onDraw(Canvas canvas) {
            canvas.drawColor(0xff003060);
            paint.setColor(0xffffffff);
            canvas.drawText("Hello from an installed APK!", 16f, 60f, paint);
            paint.setTextSize(11f);
            canvas.drawText("com.cyano3ds.hello", 16f, 90f, paint);
            canvas.drawText("PackageInstaller -> /data/app -> dexopt -> run",
                    16f, 110f, paint);
            canvas.drawText("/sdcard/hello.log", 16f, 130f, paint);
        }
    }
}
