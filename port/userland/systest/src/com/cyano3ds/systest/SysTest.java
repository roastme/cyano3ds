package com.cyano3ds.systest;

import java.util.ArrayList;
import java.util.List;

import android.app.Activity;
import android.graphics.Typeface;
import android.media.ToneGenerator;
import android.os.Bundle;
import android.util.Log;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.widget.TextView;

/**
 * SysTest - a Droid-Info style probe for the Cyano3DS port.
 *
 * Why this exists: droidinfo.apk needs Android 2.3+, so it cannot be installed on
 * the CM6/Froyo image at all.  This app is built with minSdk 8 and uses only API
 * level 8 members (the handful of newer ones - Sensor.getMinDelay,
 * Camera.getNumberOfCameras, ToneGenerator tone ids - are reached reflectively),
 * so the SAME apk runs on CM6 and CM7 and reports the machine it is on.
 *
 * It is deliberately built like GLTest: no resources, no aapt, no JNI, and every
 * result goes to logcat (tag SYSTEST) *and* /sdcard/systest.log, because the only
 * channels that work on the console are the card and the log ring buffer.
 *
 * Keys/touch on the bottom screen:
 *   LEFT / RIGHT (or tap left/right third)   previous / next page
 *   UP / DOWN     (or tap middle)            scroll the page one screen
 *   A / SELECT                               page action (audio beep, camera probe)
 *   menu key definitions are the console's own; INPUT page shows what arrives.
 */
public class SysTest extends Activity {

    static final String TAG = "SYSTEST";

    /** Characters per line.  Monospace at textSize 8 on a 320 px panel. */
    static final int COLS = 46;
    /** Content lines per screen (320x240 landscape: 3 header/footer + 17 body). */
    static final int ROWS = 17;

    static final String[] PAGES = {
        "BUILD", "CPU", "MEM", "DISPLAY", "SENSORS", "SENSOR-RAW", "STORAGE",
        "POWER", "AUDIO", "INPUT", "EGL", "NET", "CAMERA", "MISC",
    };

    private TextView tv;
    private Probe probe;
    private Sensors sensors;
    private int page;
    private int offset;
    private String shown = "";
    private long pageEnteredAt;
    private long startedAt;

    /* INPUT page state (fed from onKeyDown / onTouchEvent) */
    private int lastKey = -1;
    private int keyCount;
    private long lastKeyAt;
    private final List<String> keysSeen = new ArrayList<String>();
    private String lastTouch = "-";
    private int touchCount;

    /* audio page state */
    private String beepResult = "not run (press A)";
    private long beepAt;

    /* camera page state */
    private String cameraResult = "not run (press A)";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        startedAt = System.currentTimeMillis();
        try {
            probe = new Probe(this);
        } catch (Throwable t) {
            Log.e(TAG, "probe ctor: " + t);
        }
        try {
            sensors = new Sensors(this);
        } catch (Throwable t) {
            Log.e(TAG, "sensors ctor: " + t);
        }

        tv = new TextView(this);
        tv.setTypeface(Typeface.MONOSPACE);
        tv.setTextSize(8f);
        tv.setTextColor(0xFFD8FFD8);
        tv.setBackgroundColor(0xFF000000);
        tv.setLineSpacing(0f, 1.0f);
        setContentView(tv);
        setTitle("SysTest");

        Card.open();
        Log.i(TAG, "boot: " + android.os.Build.VERSION.RELEASE
                + " sdk=" + android.os.Build.VERSION.SDK_INT);
        // One full dump of every static page into the log at launch: this is the
        // artifact the host can read even if nobody touches the console.
        try {
            dumpAll();
        } catch (Throwable t) {
            Log.e(TAG, "dumpAll: " + t);
            Card.w("dumpAll failed: " + t + "\n");
        }
        // At-rest sensor stats (needs the listeners running for a couple of
        // seconds).  Done automatically so an unattended boot still produces a
        // gyroscope verdict in the log.
        try {
            sensors.start();
        } catch (Throwable t) {
            Log.e(TAG, "sensors.start: " + t);
        }
        ticker.start();
        refresh(true);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (sensors != null) sensors.start();
    }

    @Override
    protected void onPause() {
        super.onPause();
        if (sensors != null) sensors.stop();
    }

    // ------------------------------------------------------------------ tick ---

    /** Cheap refresh loop: 4 Hz, and only for the pages that actually change. */
    private final Thread ticker = new Thread() {
        public void run() {
            long summaryAt = System.currentTimeMillis() + 3000;
            while (true) {
                try {
                    Thread.sleep(250);
                } catch (InterruptedException e) {
                    return;
                }
                boolean due = System.currentTimeMillis() >= summaryAt;
                if (due) {
                    summaryAt = Long.MAX_VALUE;
                    final String[] s = sensors == null ? new String[] { "no sensors" }
                            : sensors.summary();
                    Card.w("\n=== SENSORS at-rest (3 s) ===\n");
                    for (int i = 0; i < s.length; i++) Card.w(s[i] + "\n");
                }
                final boolean force = false;
                runOnUiThread(new Runnable() {
                    public void run() {
                        refresh(force);
                    }
                });
            }
        }
    };

    // --------------------------------------------------------------- refresh ---

    private static boolean live(int p) {
        String n = PAGES[p];
        return n.equals("SENSORS") || n.equals("SENSOR-RAW") || n.equals("INPUT")
                || n.equals("CPU") || n.equals("POWER") || n.equals("AUDIO");
    }

    private void refresh(boolean force) {
        String[] body = body(page);
        int maxOffset = body.length > ROWS ? body.length - ROWS : 0;
        if (offset > maxOffset) offset = maxOffset;
        if (offset < 0) offset = 0;

        StringBuilder sb = new StringBuilder(ROWS * (COLS + 1) + 128);
        sb.append(hdr(PAGES[page] + "  " + (page + 1) + "/" + PAGES.length
                + (body.length > ROWS ? "  " + (offset + 1) + "-"
                        + Math.min(body.length, offset + ROWS) + "/" + body.length : "")));
        for (int i = 0; i < ROWS; i++) {
            int n = offset + i;
            sb.append('\n').append(fit(n < body.length ? body[n] : ""));
        }
        sb.append('\n').append(hdr("</>=page  ^v=scroll  A=act  up=" + upMin()));
        String text = sb.toString();
        if (force || !text.equals(shown)) {
            shown = text;
            tv.setText(text);
        }
    }

    private String upMin() {
        long s = (System.currentTimeMillis() - startedAt) / 1000;
        return (s / 60) + "m" + (s % 60) + "s";
    }

    private static String hdr(String s) {
        return fit(s);
    }

    private static String fit(String s) {
        if (s == null) return "";
        if (s.length() <= COLS) return s;
        return s.substring(0, COLS - 1) + "~";
    }

    /** Body lines of page p, freshly rendered. */
    private String[] body(int p) {
        String n = PAGES[p];
        try {
            if (n.equals("BUILD")) return probe.build();
            if (n.equals("CPU")) return probe.cpu();
            if (n.equals("MEM")) return probe.mem();
            if (n.equals("DISPLAY")) return probe.display();
            if (n.equals("SENSORS")) return sensors.live();
            if (n.equals("SENSOR-RAW")) return sensors.raw();
            if (n.equals("STORAGE")) return probe.storage();
            if (n.equals("POWER")) return probe.power();
            if (n.equals("AUDIO")) return audioPage();
            if (n.equals("INPUT")) return inputPage();
            if (n.equals("EGL")) return probe.egl();
            if (n.equals("NET")) return probe.net();
            if (n.equals("CAMERA")) return cameraPage();
            if (n.equals("MISC")) return probe.misc();
        } catch (Throwable t) {
            Log.e(TAG, "page " + n + ": " + t);
            return new String[] { "page threw: " + t };
        }
        return new String[] { "?" };
    }

    private String[] audioPage() {
        String[] base = probe.audio();
        List<String> out = new ArrayList<String>();
        for (int i = 0; i < base.length; i++) out.add(base[i]);
        out.add("beep: " + beepResult);
        return out.toArray(new String[0]);
    }

    private String[] inputPage() {
        List<String> out = new ArrayList<String>();
        out.add("keys seen: " + keyCount + " events, " + keysSeen.size() + " distinct");
        out.add("last key: " + keyName(lastKey)
                + (lastKey < 0 ? "" : " (" + lastKey + ")")
                + (lastKeyAt > 0 ? "  " + ((System.currentTimeMillis() - lastKeyAt) / 1000)
                        + "s ago" : ""));
        out.add("distinct: " + join(keysSeen));
        out.add("touch: " + lastTouch + "  (" + touchCount + " events)");
        out.add("");
        out.add("-- /dev/input --");
        String[] dev = Probe.lines("/proc/bus/input/devices", 40);
        for (int i = 0; i < dev.length; i++) {
            if (dev[i].length() > 0) out.add(dev[i]);
        }
        return out.toArray(new String[0]);
    }

    private String[] cameraPage() {
        List<String> out = new ArrayList<String>();
        out.add("camera: " + cameraResult);
        String[] dev = Probe.lines("/sys/class/video4linux/video0/name", 3);
        for (int i = 0; i < dev.length; i++) out.add("video0: " + dev[i]);
        String[] d2 = Probe.glob("/dev", "video");
        out.add("/dev/video*: " + join(d2));
        out.add("");
        out.add("press A to open+query the camera");
        return out.toArray(new String[0]);
    }

    // ---------------------------------------------------------------- actions ---

    private void action() {
        String n = PAGES[page];
        if (n.equals("AUDIO")) {
            beepResult = "running";
            refresh(true);
            beep();
        } else if (n.equals("CAMERA")) {
            cameraResult = "opening...";
            refresh(true);
            cameraProbe();
        } else {
            dumpPage();
        }
    }

    /** 300 ms ToneGenerator beep on STREAM_MUSIC: the cheapest audio path test. */
    private void beep() {
        ToneGenerator tg = null;
        try {
            int tone = Refl.intConst("android.media.ToneGenerator", "TONE_PROP_BEEP", 25);
            tg = new ToneGenerator(android.media.AudioManager.STREAM_MUSIC, 80);
            boolean ok = tg.startTone(tone, 300);
            beepResult = "startTone(" + tone + ")=" + ok;
        } catch (Throwable t) {
            beepResult = "ToneGenerator failed: " + t;
        } finally {
            beepAt = System.currentTimeMillis();
            Card.w("audio: beep " + beepResult + "\n");
            Log.i(TAG, "audio: beep " + beepResult);
            // release a little later so the tone is not cut off
            final ToneGenerator ref = tg;
            new Thread() {
                public void run() {
                    try {
                        Thread.sleep(1200);
                    } catch (InterruptedException e) {
                    }
                    try {
                        if (ref != null) ref.release();
                    } catch (Throwable t) {
                    }
                }
            }.start();
        }
    }

    /**
     * Camera.open() is done on its own thread with a watchdog: on this port a
     * camera open that never returns must not take the UI (or the log) with it.
     */
    private void cameraProbe() {
        final Object[] result = new Object[1];
        Thread t = new Thread() {
            public void run() {
                StringBuilder sb = new StringBuilder();
                android.hardware.Camera c = null;
                try {
                    long t0 = System.currentTimeMillis();
                    c = android.hardware.Camera.open();
                    sb.append("open ok in ").append(System.currentTimeMillis() - t0)
                            .append("ms; ");
                    int n = Refl.staticInt("android.hardware.Camera",
                            "getNumberOfCameras", -1);
                    if (n >= 0) sb.append("count=").append(n).append("; ");
                    android.hardware.Camera.Parameters p = c.getParameters();
                    if (p != null) {
                        android.hardware.Camera.Size ps = p.getPreviewSize();
                        if (ps != null) sb.append("preview=").append(ps.width).append('x')
                                .append(ps.height).append("; ");
                        android.hardware.Camera.Size pi = p.getPictureSize();
                        if (pi != null) sb.append("picture=").append(pi.width).append('x')
                                .append(pi.height).append("; ");
                        sb.append("fmt=").append(p.getPreviewFormat())
                                .append('/').append(p.getPictureFormat())
                                .append("; jpeg=").append(p.getJpegQuality()).append("; ");
                        sb.append("focus=").append(p.getFocusMode())
                                .append(" flash=").append(p.getFlashMode()).append("; ");
                        List<android.hardware.Camera.Size> psizes = p.getSupportedPreviewSizes();
                        if (psizes != null) sb.append("nprev=").append(psizes.size()).append(';');
                    } else {
                        sb.append("getParameters=null; ");
                    }
                } catch (Throwable e) {
                    sb.append("FAILED ").append(e);
                } finally {
                    try {
                        if (c != null) c.release();
                    } catch (Throwable e2) {
                    }
                }
                synchronized (result) {
                    result[0] = sb.toString();
                    result.notifyAll();
                }
            }
        };
        t.setDaemon(true);
        t.start();
        synchronized (result) {
            try {
                result.wait(6000);
            } catch (InterruptedException e) {
            }
        }
        String s = result[0] == null ? "HUNG (6 s, no answer from Camera.open)"
                : (String) result[0];
        cameraResult = s;
        Card.w("camera: " + s + "\n");
        Log.i(TAG, "camera: " + s);
        refresh(true);
    }

    private void dumpPage() {
        String[] body = body(page);
        Card.w("\n=== PAGE " + PAGES[page] + " (dumped) ===\n");
        for (int i = 0; i < body.length; i++) Card.w(body[i] + "\n");
        Log.i(TAG, "dumped page " + PAGES[page]);
    }

    /** Write every page once - the unattended-boot artifact. */
    private void dumpAll() {
        Card.w("# SysTest " + Probe.VERSION + "  " + android.os.Build.MODEL
                + "  android " + android.os.Build.VERSION.RELEASE
                + " (sdk " + android.os.Build.VERSION.SDK_INT + ")\n");
        for (int p = 0; p < PAGES.length; p++) {
            String[] b;
            try {
                b = body(p);
            } catch (Throwable t) {
                b = new String[] { "threw: " + t };
            }
            Card.w("\n=== PAGE " + PAGES[p] + " ===\n");
            for (int i = 0; i < b.length; i++) Card.w(b[i] + "\n");
        }
        Card.w("\n# end of dump\n");
        Log.i(TAG, "dump written to /sdcard/systest.log");
    }

    // ------------------------------------------------------------------ input ---

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        noteKey(keyCode);
        switch (keyCode) {
        case KeyEvent.KEYCODE_DPAD_RIGHT:
            go(page + 1);
            return true;
        case KeyEvent.KEYCODE_DPAD_LEFT:
            go(page - 1);
            return true;
        case KeyEvent.KEYCODE_DPAD_UP:
            offset -= (ROWS - 1);
            if (offset < 0) offset = 0;
            refresh(true);
            return true;
        case KeyEvent.KEYCODE_DPAD_DOWN:
            offset += (ROWS - 1);
            refresh(true);
            return true;
        case KeyEvent.KEYCODE_DPAD_CENTER:
        case KeyEvent.KEYCODE_ENTER:
            action();
            return true;
        case KeyEvent.KEYCODE_A:
        case KeyEvent.KEYCODE_X:
            action();
            return true;
        default:
            return super.onKeyDown(keyCode, event);
        }
    }

    private void noteKey(int keyCode) {
        lastKey = keyCode;
        lastKeyAt = System.currentTimeMillis();
        keyCount++;
        String n = keyName(keyCode);
        if (!keysSeen.contains(n)) keysSeen.add(n);
        if (keysSeen.size() > 12) keysSeen.remove(0);
    }

    static String keyName(int k) {
        switch (k) {
        case -1: return "-";
        case 3: return "HOME";
        case 4: return "BACK";
        case 19: return "UP";
        case 20: return "DOWN";
        case 21: return "LEFT";
        case 22: return "RIGHT";
        case 23: return "CENTER";
        case 24: return "VOL+";
        case 25: return "VOL-";
        case 26: return "POWER";
        case 27: return "CAMERA";
        case 29: return "A";
        case 40: return "L";
        case 46: return "R";
        case 52: return "X";
        case 53: return "Y";
        case 66: return "ENTER";
        case 82: return "MENU";
        case 84: return "SEARCH";
        default: return "k" + k;
        }
    }

    private void go(int p) {
        int n = PAGES.length;
        page = ((p % n) + n) % n;
        offset = 0;
        pageEnteredAt = System.currentTimeMillis();
        if (PAGES[page].equals("SENSORS") || PAGES[page].equals("SENSOR-RAW")) {
            if (sensors != null) sensors.start();
        }
        refresh(true);
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (e.getAction() == MotionEvent.ACTION_DOWN) {
            touchCount++;
            int x = (int) e.getX();
            int w = tv != null ? tv.getWidth() : 0;
            lastTouch = x + "," + (int) e.getY() + (w > 0 ? " of " + w + "x"
                    + tv.getHeight() : "");
            if (w > 0) {
                if (x < w / 4) {
                    go(page - 1);
                } else if (x > (3 * w) / 4) {
                    go(page + 1);
                } else {
                    offset += (ROWS - 1);
                    refresh(true);
                }
            }
            return true;
        }
        return super.onTouchEvent(e);
    }

    // ----------------------------------------------------------------- utils ---

    static String join(String[] a) {
        if (a == null) return "-";
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < a.length; i++) {
            if (i > 0) sb.append(' ');
            sb.append(a[i]);
        }
        return sb.length() == 0 ? "-" : sb.toString();
    }

    static String join(List<String> a) {
        if (a == null) return "-";
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < a.size(); i++) {
            if (i > 0) sb.append(' ');
            sb.append(a.get(i));
        }
        return sb.length() == 0 ? "-" : sb.toString();
    }
}
