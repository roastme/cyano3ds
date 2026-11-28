package com.cyano3ds.systest;

import java.util.ArrayList;

import android.content.Context;
import android.content.Intent;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.media.AudioManager;
import android.media.ToneGenerator;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;

/**
 * The whole UI: one full-screen View that draws a text page and switches pages
 * with Left/Right (or a tap in the top/bottom strip).  No widgets, no
 * resources, no layout inflation - the only thing the framework has to do is
 * create a View, so nothing here can hit the AssetManager/decor-layout bug
 * that ate GLTest's first launches.
 *
 * Pages are built on demand by {@link Probes} and logged the first time they
 * are shown, so a later hang on a page (camera, GL) cannot cost the results of
 * the pages before it.
 */
class SysView extends View implements SensorEventListener {

    static final String[] NAMES = { "BUILD", "CPU", "MEM", "DISPLAY", "SENSORS",
            "STORAGE", "POWER", "AUDIO", "INPUT", "CAMNET" };

    /** Shown on the audio page; TONE_DTMF_5 is the loud one. */
    static final int BEEP_TONE = ToneGenerator.TONE_DTMF_5;

    // ---- drawing
    final Paint paint = new Paint();
    final int textSize = 9;
    final int lineHeight = 10;
    int drawCount;
    String[] lines;
    int page;
    int scroll;
    /** Set from SysTest when /sdcard/systest.auto exists: walk every page
     *  once, unhurried, so one boot logs the whole report with no touch or
     *  keyboard involved (the only way to do it on a CM6 boot, whose console
     *  shell is unreachable). */
    boolean auto;
    int autoStep;
    boolean autoArmed;
    long loadedAt;
    boolean refreshed = true;

    // ---- cpu busy% needs two /proc/stat samples
    long[] cpuPrev;

    // ---- keys / touch
    private final boolean[] keySeen = new boolean[300];
    private final ArrayList<String> keyNames = new ArrayList<String>();
    int touchN;
    float touchX = -1f;
    float touchY = -1f;

    // ---- sensors
    SensorManager sm;
    Sensor sAcc, sMag, sGyro;
    float[] accV, magV, gyroV;
    long accT, magT, gyroT;
    int accN, magN, gyroN;

    // ---- gyro statistics (accumulated since the page was opened / Y pressed)
    int gyroTestN;
    long gyroT0, gyroT1;
    double gSumX, gSumY, gSumZ, gPeak;

    // ---- audio
    ToneGenerator tone;
    int beepCount;

    SysView(Context c) {
        super(c);
        setBackgroundColor(Color.BLACK);
        setFocusable(true);
        setFocusableInTouchMode(true);
        paint.setAntiAlias(false);
        paint.setTextSize(textSize);
        paint.setTypeface(Typeface.MONOSPACE);
        sensors();
    }

    // ----------------------------------------------------------- sensors ---

    private void sensors() {
        try {
            Context c = getContext();
            sm = (SensorManager) c.getSystemService(Context.SENSOR_SERVICE);
            if (sm == null) return;
            sAcc = sm.getDefaultSensor(Sensor.TYPE_ACCELEROMETER);
            sMag = sm.getDefaultSensor(Sensor.TYPE_MAGNETIC_FIELD);
            sGyro = sm.getDefaultSensor(4);                 /* TYPE_GYROSCOPE */
        } catch (Throwable t) {
            Report.log("sensors: setup failed " + t);
        }
    }

    private void listen(boolean on) {
        if (sm == null) return;
        try {
            if (on) {
                /* SENSOR_DELAY_UI: 60 ms.  The ARM11 is 268 MHz and the point
                 * of the app is to not change what it measures. */
                if (sAcc != null) sm.registerListener(this, sAcc, SensorManager.SENSOR_DELAY_UI);
                if (sMag != null) sm.registerListener(this, sMag, SensorManager.SENSOR_DELAY_UI);
                if (sGyro != null) sm.registerListener(this, sGyro, SensorManager.SENSOR_DELAY_UI);
            } else {
                sm.unregisterListener(this);
            }
        } catch (Throwable t) {
            Report.log("sensors: listen(" + on + ") failed " + t);
        }
    }

    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        Report.log("view: attached, " + getWidth() + "x" + getHeight());
        listen(true);
    }

    protected void onDetachedFromWindow() {
        listen(false);
        super.onDetachedFromWindow();
    }

    public void onSensorChanged(SensorEvent e) {
        try {
            float[] v = e.values;
            if (v == null || v.length < 2) return;
            int t = e.sensor == null ? -1 : e.sensor.getType();
            if (t == 1) {
                accV = copy(v);
                accT = System.currentTimeMillis();
                accN++;
            } else if (t == 2) {
                magV = copy(v);
                magT = System.currentTimeMillis();
                magN++;
            } else if (t == 4) {
                gyroV = copy(v);
                gyroT = System.currentTimeMillis();
                gyroN++;
                if (v.length >= 3) {
                    double ax = Math.abs(v[0]), ay = Math.abs(v[1]), az = Math.abs(v[2]);
                    double m = ax > ay ? (ax > az ? ax : az) : (ay > az ? ay : az);
                    if (m > gPeak) gPeak = m;
                    gSumX += v[0];
                    gSumY += v[1];
                    gSumZ += v[2];
                }
                if (gyroTestN++ == 0) gyroT0 = gyroT;
                gyroT1 = gyroT;
            }
        } catch (Throwable ignored) {
        }
    }

    public void onAccuracyChanged(Sensor s, int accuracy) {
    }

    private static float[] copy(float[] v) {
        float[] o = new float[v.length];
        System.arraycopy(v, 0, o, 0, v.length);
        return o;
    }

    String accText() {
        return fmt(accV, accT);
    }

    String magText() {
        return fmt(magV, magT);
    }

    String gyroText() {
        return fmt(gyroV, gyroT);
    }

    private String fmt(float[] v, long t) {
        if (v == null) return "no samples";
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < v.length && i < 3; i++) {
            if (i > 0) sb.append(' ');
            sb.append(Probes.f2(v[i]));
        }
        if (t > 0) sb.append(" (").append(System.currentTimeMillis() - t).append("ms)");
        return sb.toString();
    }

    long gyroSpan() {
        return gyroTestN < 2 ? 0 : gyroT1 - gyroT0;
    }

    double gyroMeanX() {
        return gyroTestN == 0 ? 0 : gSumX / gyroTestN;
    }

    double gyroMeanY() {
        return gyroTestN == 0 ? 0 : gSumY / gyroTestN;
    }

    double gyroMeanZ() {
        return gyroTestN == 0 ? 0 : gSumZ / gyroTestN;
    }

    double gyroPeak() {
        return gPeak;
    }

    double gyroBias() {
        double x = gyroMeanX(), y = gyroMeanY(), z = gyroMeanZ();
        return Math.sqrt(x * x + y * y + z * z);
    }

    /** Only meaningful after the user was asked to spin the console. */
    String gyroVerdict() {
        if (sGyro == null) return "NO GYRO SENSOR";
        if (gyroTestN < 5) return "WAITING (" + gyroTestN + " samples)";
        if (gPeak < 0.05) return "STUCK: no movement seen";
        if (gyroBias() > 5) return "BIAS HIGH " + Probes.f2(gyroBias());
        return "MOVING";
    }

    String gyroAdvice() {
        if (sGyro == null) return "getDefaultSensor(4) == null";
        if (gyroTestN < 5) return "rotate the console";
        if (gPeak < 0.05) return "is the lid closed / gyro asleep?";
        if (gyroBias() > 5) return "expect ~0 at rest";
        return "peak " + Probes.f2(gPeak);
    }

    void resetGyro() {
        gyroTestN = 0;
        gyroT0 = gyroT1 = 0;
        gSumX = gSumY = gSumZ = gPeak = 0;
    }

    // -------------------------------------------------------- keys / touch ---

    void noteKey(int code) {
        if (code < 0 || code >= keySeen.length) return;
        if (keySeen[code]) return;
        keySeen[code] = true;
        keyNames.add(nameOf(code) + "(" + code + ")");
        if (page == Probes.PAGE_INPUT) refreshed = true;
    }

    int keySeenCount() {
        return keyNames.size();
    }

    /** Distinct keys seen so far, wrapped to <= 54 chars per line. */
    String[] keySeenLines() {
        if (keyNames.isEmpty()) return new String[] { "none yet" };
        ArrayList<String> out = new ArrayList<String>();
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < keyNames.size(); i++) {
            String s = keyNames.get(i);
            if (sb.length() + s.length() + 1 > Probes.MAXW) {
                out.add(sb.toString());
                sb.setLength(0);
            }
            if (sb.length() > 0) sb.append(' ');
            sb.append(s);
        }
        if (sb.length() > 0) out.add(sb.toString());
        return Probes.toArray(out);
    }

    static String nameOf(int code) {
        switch (code) {
            case 4: return "BACK";
            case 19: return "UP";
            case 20: return "DOWN";
            case 21: return "LEFT";
            case 22: return "RIGHT";
            case 23: return "CENTER";
            case 62: return "SPACE";
            case 66: return "ENTER";
            case 82: return "MENU";
            case 96: return "A";
            case 97: return "B";
            case 99: return "X";
            case 100: return "Y";
            case 102: return "L1";
            case 103: return "R1";
            default: return "k";
        }
    }

    public boolean onKeyDown(int keyCode, KeyEvent event) {
        noteKey(keyCode);
        if (keyCode == KeyEvent.KEYCODE_DPAD_RIGHT || keyCode == KeyEvent.KEYCODE_BUTTON_R1) {
            setPage(page + 1);
            return true;
        }
        if (keyCode == KeyEvent.KEYCODE_DPAD_LEFT || keyCode == KeyEvent.KEYCODE_BUTTON_L1) {
            setPage(page - 1);
            return true;
        }
        if (keyCode == KeyEvent.KEYCODE_DPAD_DOWN) {
            if (lines != null && scroll + visibleLines() < lines.length) scroll++;
            invalidate();
            return true;
        }
        if (keyCode == KeyEvent.KEYCODE_DPAD_UP) {
            if (scroll > 0) scroll--;
            invalidate();
            return true;
        }
        if (keyCode == KeyEvent.KEYCODE_BUTTON_Y) {
            resetGyro();
            refreshed = true;
            invalidate();
            return true;
        }
        if (keyCode == KeyEvent.KEYCODE_BUTTON_A || keyCode == KeyEvent.KEYCODE_DPAD_CENTER
                || keyCode == KeyEvent.KEYCODE_ENTER || keyCode == KeyEvent.KEYCODE_SPACE
                || keyCode == KeyEvent.KEYCODE_BUTTON_X) {
            beep();
            refreshed = true;
            invalidate();
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    public boolean onTouchEvent(MotionEvent e) {
        if (e.getAction() != MotionEvent.ACTION_DOWN) return true;
        touchN++;
        touchX = e.getX();
        touchY = e.getY();
        if (page == Probes.PAGE_INPUT) refreshed = true;
        if (touchY < 18) {
            setPage(page + 1);
        } else if (touchY > getHeight() - 18) {
            setPage(page - 1);
        } else {
            refreshed = true;
            invalidate();
        }
        return true;
    }

    int visibleLines() {
        int h = getHeight();
        if (h <= 0) h = 240;
        return (h - lineHeight * 2) / lineHeight;
    }

    void setPage(int p) {
        int n = NAMES.length;
        if (p < 0) p = n - 1;
        if (p >= n) p = 0;
        page = p;
        scroll = 0;
        lines = null;
        refreshed = true;
        invalidate();
    }

    void beep() {
        beepCount++;
        try {
            if (tone == null) {
                tone = new ToneGenerator(AudioManager.STREAM_MUSIC, 90);
                Report.log("audio: ToneGenerator created");
            }
            tone.startTone(BEEP_TONE, 300);
        } catch (Throwable t) {
            Report.log("audio: beep failed " + t);
        }
    }

    /** Battery is only delivered as a sticky broadcast while a receiver exists. */
    Intent battery() {
        try {
            return getContext().registerReceiver(null, Probes.batteryFilter());
        } catch (Throwable t) {
            return null;
        }
    }

    // ------------------------------------------------------------- drawing ---

    protected void onSizeChanged(int w, int h, int ow, int oh) {
        super.onSizeChanged(w, h, ow, oh);
        Report.log("view: size " + w + "x" + h + " (was " + ow + "x" + oh + ")");
        refreshed = true;
    }

    protected void onDraw(Canvas c) {
        int w = getWidth();
        int h = getHeight();
        c.drawColor(Color.BLACK);

        long now = System.currentTimeMillis();
        boolean sensors = page == Probes.PAGE_SENSORS;
        if (lines == null || refreshed) {
            load(true);
        } else if (sensors && now - loadedAt > 900) {
            load(false);                    /* live values, no log flood */
        }

        paint.setTextSize(textSize);
        paint.setColor(Color.CYAN);
        c.drawText(header(w), 2, textSize + 1, paint);

        paint.setColor(Color.WHITE);
        int y = textSize + 1;
        int max = visibleLines();
        String[] l = lines == null ? new String[0] : lines;
        for (int i = scroll; i < l.length && i < scroll + max; i++) {
            y += lineHeight;
            c.drawText(l[i], 2, y, paint);
        }
        drawCount++;

        if (auto && !autoArmed) {
            autoArmed = true;
            postDelayed(autoTick, 3500);
        }

        /* Only the sensor page needs to be redrawn on a timer. */
        if (sensors) {
            postDelayed(new Runnable() {
                public void run() {
                    if (page == Probes.PAGE_SENSORS) invalidate();
                }
            }, 1000);
        }
    }

    final Runnable autoTick = new Runnable() {
        public void run() {
            if (!auto) return;
            autoStep++;
            if (autoStep >= NAMES.length) {
                Report.log("AUTO: walked all " + NAMES.length + " pages");
                auto = false;
                setPage(Probes.PAGE_BUILD);
                return;
            }
            Report.log("AUTO: -> page " + autoStep + " " + NAMES[autoStep]);
            setPage(autoStep);
            postDelayed(autoTick, 3500);
        }
    };

    private String header(int w) {
        String left = "p." + (page + 1) + "/" + NAMES.length + " " + NAMES[page];
        String right = scroll > 0 ? "v" + scroll : "<> v ^";
        int gap = Math.max(1, (w / 6) - left.length() - right.length());
        StringBuilder sb = new StringBuilder(left);
        for (int i = 0; i < gap; i++) sb.append(' ');
        sb.append(right);
        return sb.toString();
    }

    /** Build the page.  `log` is false for the 1 Hz sensor refresh. */
    void load(boolean log) {
        lines = Probes.build(page, this);
        loadedAt = System.currentTimeMillis();
        refreshed = false;
        if (!log) return;
        String n = NAMES[page];
        Report.log("===== PAGE " + page + " " + n + " =====");
        for (int i = 0; i < lines.length; i++) Report.log(n + "| " + lines[i]);
        if (page == Probes.PAGE_SENSORS) {
            /* The interesting line for the gyro work: what it says at rest. */
            Report.log("SENSORS| verdict " + gyroVerdict());
        }
    }
}
