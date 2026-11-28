package com.cyano3ds.systest;

import java.util.ArrayList;
import java.util.List;

import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;

/**
 * The sensor half of the app - the reason it exists (droidinfo cannot install on
 * Froyo at all, and "is the gyroscope alive?" is the question this port keeps
 * having to answer).
 *
 * API level care: Sensor.TYPE_GYROSCOPE was only *named* in API 9, so the type is
 * the literal 4 here (its value in every Android release).  Sensor.getMinDelay is
 * API 9 too and is reached reflectively.  Both matter: this apk must install and
 * run on CM6/Froyo (API 8) as well as CM7.
 *
 * It reports three independent views of the same hardware, so a disagreement is
 * visible instead of hidden:
 *   list()    what SensorManager says exists (the HAL + SensorService path)
 *   live()    what arrives from the driver through the HAL
 *   raw()     the IIO sysfs files the HAL reads (ctr_gyro.c / MCU accel)
 */
final class Sensors implements SensorEventListener {

    /* android.hardware.Sensor type ids (TYPE_* in API 9+, SENSOR_* before) */
    static final int T_ACCEL = 1;
    static final int T_MAG = 2;
    static final int T_GYRO = 4;

    private final SensorManager sm;
    private final List<Sensor> all;
    private Sensor accel, mag, gyro;
    private boolean listening;

    /* latest sample */
    private final float[] a = new float[3];
    private final float[] m = new float[3];
    private final float[] g = new float[3];
    private long aN, mN, gN;
    private long tFirst, tLast;

    /* at-rest statistics */
    private final double[] aSum = new double[3];
    private final double[] gSum = new double[3];
    private final float[] aMin = { 1e9f, 1e9f, 1e9f };
    private final float[] aMax = { -1e9f, -1e9f, -1e9f };
    private final float[] gMin = { 1e9f, 1e9f, 1e9f };
    private final float[] gMax = { -1e9f, -1e9f, -1e9f };
    private double aMagSum;
    private final String error;

    Sensors(android.app.Activity act) {
        SensorManager s = null;
        List<Sensor> l = new ArrayList<Sensor>();
        String err = null;
        try {
            s = (SensorManager) act.getSystemService(android.content.Context.SENSOR_SERVICE);
            if (s == null) {
                err = "SENSOR_SERVICE: null (sensors HAL did not load?)";
            } else {
                List<Sensor> got = s.getSensorList(SensorManager.SENSOR_ALL);
                if (got != null) {
                    for (int i = 0; i < got.size(); i++) {
                        Sensor x = got.get(i);
                        if (x == null) continue;
                        l.add(x);
                        int t = x.getType();
                        if (t == T_ACCEL) accel = x;
                        else if (t == T_MAG) mag = x;
                        else if (t == T_GYRO) gyro = x;
                    }
                }
            }
        } catch (Throwable t) {
            err = "getSensorList: " + t;
        }
        sm = s;
        all = l;
        error = err;
    }

    // ------------------------------------------------------------ listeners ---

    synchronized void start() {
        if (listening || sm == null) return;
        int n = 0;
        if (accel != null && sm.registerListener(this, accel, SensorManager.SENSOR_DELAY_GAME)) n++;
        if (mag != null && sm.registerListener(this, mag, SensorManager.SENSOR_DELAY_GAME)) n++;
        if (gyro != null && sm.registerListener(this, gyro, SensorManager.SENSOR_DELAY_GAME)) n++;
        listening = n > 0;
        if (n > 0 && tFirst == 0) tFirst = System.currentTimeMillis();
    }

    synchronized void stop() {
        if (!listening || sm == null) return;
        try {
            sm.unregisterListener(this);
        } catch (Throwable t) {
        }
        listening = false;
    }

    public void onSensorChanged(SensorEvent ev) {
        if (ev == null || ev.sensor == null || ev.values == null || ev.values.length < 3) return;
        int type = ev.sensor.getType();
        float[] v = ev.values;
        synchronized (this) {
            tLast = System.currentTimeMillis();
            if (type == T_ACCEL) {
                aN++;
                double mag = 0;
                for (int i = 0; i < 3; i++) {
                    a[i] = v[i];
                    aSum[i] += v[i];
                    if (v[i] < aMin[i]) aMin[i] = v[i];
                    if (v[i] > aMax[i]) aMax[i] = v[i];
                    mag += (double) v[i] * v[i];
                }
                aMagSum += Math.sqrt(mag);
            } else if (type == T_MAG) {
                mN++;
                for (int i = 0; i < 3; i++) m[i] = v[i];
            } else if (type == T_GYRO) {
                gN++;
                for (int i = 0; i < 3; i++) {
                    g[i] = v[i];
                    gSum[i] += v[i];
                    if (v[i] < gMin[i]) gMin[i] = v[i];
                    if (v[i] > gMax[i]) gMax[i] = v[i];
                }
            }
        }
    }

    public void onAccuracyChanged(Sensor sensor, int accuracy) {
    }

    // --------------------------------------------------------------- listing ---

    String[] list() {
        List<String> o = new ArrayList<String>();
        if (error != null) o.add("ERROR " + error);
        if (sm == null) {
            o.add("SensorManager: null");
        } else {
            o.add("SensorService reports " + all.size() + " sensor(s)");
        }
        for (int i = 0; i < all.size(); i++) {
            Sensor s = all.get(i);
            o.add("[" + i + "] t" + s.getType() + " " + Probe.trim(s.getName(), 26));
            int minDelay = Refl.callInt(s, "getMinDelay", -1);
            o.add("    " + Probe.trim(s.getVendor(), 10) + " v" + s.getVersion()
                    + " rng " + fmt(s.getMaximumRange()) + " res " + fmt(s.getResolution())
                    + (minDelay >= 0 ? " d" + (minDelay / 1000) + "ms" : ""));
        }
        o.add("");
        o.add("accel " + (accel != null ? "present" : "MISSING") + "   mag "
                + (mag != null ? "present" : "MISSING") + "   gyro "
                + (gyro != null ? "present" : "MISSING/silent"));
        if (accel == null && gyro == null) {
            o.add("HAL found no IIO accel/gyro device:");
            o.add("(see SENSOR-RAW for the sysfs side)");
        }
        return o.toArray(new String[0]);
    }

    private static String fmt(float f) {
        if (f == 0f) return "0";
        if (Math.abs(f) >= 100f) return String.valueOf((int) f);
        return String.format(java.util.Locale.US, "%.3f", f);
    }

    // ------------------------------------------------------------------ live ---

    String[] live() {
        List<String> o = new ArrayList<String>();
        String[] head = list();
        int n = Math.min(head.length, 9);
        for (int i = 0; i < n; i++) o.add(head[i]);
        o.add("");
        synchronized (this) {
            o.add("accel   n=" + aN + "  " + vec(a));
            o.add("        |a| " + fmt((float) (aN > 0 ? aMagSum / aN : 0))
                    + (aN > 0 ? gravityHint(aMagSum / aN) : ""));
            o.add("mag     n=" + mN + "  " + vec(m));
            o.add("gyro    n=" + gN + "  " + vec(g));
        }
        return o.toArray(new String[0]);
    }

    private static String vec(float[] v) {
        return String.format(java.util.Locale.US, "%+.3f %+.3f %+.3f", v[0], v[1], v[2]);
    }

    private static String gravityHint(double mag) {
        if (mag > 8.0 && mag < 11.5) return "  (1g, m/s2)";
        if (mag > 0.8 && mag < 1.15) return "  (1g, in g)";
        if (mag > 800 && mag < 1150) return "  (1g, in mg)";
        return "";
    }

    // ------------------------------------------------------------------- raw ---

    String[] raw() {
        List<String> o = new ArrayList<String>();
        String[] devs = Probe.ls("/sys/bus/iio/devices", "iio:device");
        if (devs.length == 0) {
            o.add("/sys/bus/iio/devices: no iio:deviceN");
            o.add("(kernel IIO missing or sysfs not mounted)");
            return o.toArray(new String[0]);
        }
        for (int i = 0; i < devs.length && i < 3; i++) {
            String b = "/sys/bus/iio/devices/" + devs[i];
            o.add(devs[i] + " " + Probe.or(Probe.read(b + "/name"), "?"));
            String[] chan = { "in_accel", "in_anglvel" };
            for (int c = 0; c < chan.length; c++) {
                String x = Probe.read(b + "/" + chan[c] + "_x_raw");
                if (x == null) continue;
                o.add("  " + chan[c] + " x" + x + " y"
                        + Probe.or(Probe.read(b + "/" + chan[c] + "_y_raw"), "?") + " z"
                        + Probe.or(Probe.read(b + "/" + chan[c] + "_z_raw"), "?"));
                o.add("  scale " + Probe.or(Probe.read(b + "/" + chan[c] + "_scale"), "?")
                        + " bias " + Probe.or(Probe.read(b + "/" + chan[c] + "_calibbias"), "-")
                        + " en " + Probe.or(Probe.read(b + "/" + chan[c] + "_en"), "-"));
            }
            String freq = Probe.read(b + "/in_anglvel_sampling_frequency");
            if (freq == null) freq = Probe.read(b + "/sampling_frequency");
            if (freq != null) o.add("  sampling " + freq + " Hz");
            // every channel file, so nothing silently disappears
            String[] files = Probe.ls(b, "in_");
            o.add("  files " + Probe.trim(SysTest.join(files), 40));
        }
        return o.toArray(new String[0]);
    }

    // ---------------------------------------------------------------- summary ---

    /** At-rest statistics + verdict (called ~3 s after launch, and from the log). */
    synchronized String[] summary() {
        List<String> o = new ArrayList<String>();
        long span = (tLast - tFirst);
        o.add("window " + span + "ms  listening=" + listening);
        if (gyro != null) {
            o.add("GYRO  " + retype(gyro));
            if (gN == 0) {
                o.add("  NO SAMPLES - registered but the driver/HAL delivers nothing");
            } else {
                double[] mean = new double[3];
                for (int i = 0; i < 3; i++) mean[i] = gSum[i] / gN;
                o.add("  n=" + gN + "  mean " + mean3(mean) + " rad/s");
                o.add("  min  " + String.format(java.util.Locale.US, "%+.3f %+.3f %+.3f",
                        gMin[0], gMin[1], gMin[2]));
                o.add("  max  " + String.format(java.util.Locale.US, "%+.3f %+.3f %+.3f",
                        gMax[0], gMax[1], gMax[2]));
                boolean stuck = true;
                for (int i = 0; i < 3; i++) {
                    if (gMax[i] != gMin[i]) stuck = false;
                }
                if (stuck) {
                    o.add("  STUCK: every sample identical (driver returns a constant)");
                } else {
                    o.add("  ALIVE: values change; the mean above is the at-rest bias");
                }
            }
        } else {
            o.add("GYRO  absent from SensorService");
        }
        if (accel != null) {
            o.add("ACCEL " + retype(accel));
            if (aN == 0) {
                o.add("  NO SAMPLES");
            } else {
                double[] mean = new double[3];
                for (int i = 0; i < 3; i++) mean[i] = aSum[i] / aN;
                o.add("  n=" + aN + "  mean " + mean3(mean));
                o.add("  |a| " + String.format(java.util.Locale.US, "%.3f", aMagSum / aN)
                        + gravityHint(aMagSum / aN));
            }
        } else {
            o.add("ACCEL absent from SensorService");
        }
        if (mag != null) o.add("MAG   present, n=" + mN);
        return o.toArray(new String[0]);
    }

    private static String mean3(double[] v) {
        return String.format(java.util.Locale.US, "%+.4f %+.4f %+.4f", v[0], v[1], v[2]);
    }

    private static String retype(Sensor s) {
        return Probe.trim(s.getName(), 30) + " [" + Probe.trim(s.getVendor(), 12) + "]";
    }
}
