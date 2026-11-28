package com.cyano3ds.systest;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStreamReader;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;

import android.app.Activity;
import android.app.ActivityManager;
import android.media.AudioManager;
import android.os.StatFs;
import android.util.DisplayMetrics;
import android.view.Display;

/**
 * Every "specs" page.  Values come from three places, in order of trust:
 *
 *   1. the Android API (Build, DisplayMetrics, StatFs, AudioManager, WifiManager)
 *      - this is what apps see, and what the port actually has to deliver;
 *   2. /proc and /sys - the ground truth if the HAL lies (this port's recurring
 *      failure mode: the sensor list is empty while IIO devices exist);
 *   3. constants compiled into the kernel (version strings, cmdline, DT model).
 *
 * Nothing here touches hardware that can block (camera is behind a key press in
 * SysTest, Wi-Fi is sampled on a daemon thread with a timeout).
 */
final class Probe {

    static final String VERSION = "1.0";

    private final Activity act;

    /* CPU busy% baseline */
    private long[] cpuPrev;
    private long cpuPrevAt;

    /* Wi-Fi is sampled off the UI thread: getConnectionInfo() can block on this
       port while the supplicant is coming up. */
    private volatile String wifi = "sampling...";

    Probe(Activity a) {
        act = a;
        Thread t = new Thread() {
            public void run() {
                String s = sampleWifi();
                wifi = s;
            }
        };
        t.setDaemon(true);
        t.start();
    }

    // ------------------------------------------------------------ file utils ---

    static boolean exists(String p) {
        try {
            return new File(p).exists();
        } catch (Throwable t) {
            return false;
        }
    }

    static String read(String path) {
        try {
            FileInputStream in = new FileInputStream(path);
            byte[] buf = new byte[8192];
            int n = in.read(buf);
            in.close();
            if (n <= 0) return null;
            String s = new String(buf, 0, n, "UTF-8");
            return s.trim();
        } catch (Throwable t) {
            return null;
        }
    }

    static String read(String path, String def) {
        String s = read(path);
        return s == null || s.length() == 0 ? def : s;
    }

    static String[] readLines(String path, int max) {
        List<String> out = new ArrayList<String>();
        BufferedReader r = null;
        try {
            r = new BufferedReader(new InputStreamReader(new FileInputStream(path), "UTF-8"));
            String line;
            while ((line = r.readLine()) != null && out.size() < max) {
                out.add(line.trim());
            }
        } catch (Throwable t) {
            return new String[0];
        } finally {
            try {
                if (r != null) r.close();
            } catch (Throwable t2) {
            }
        }
        return out.toArray(new String[0]);
    }

    static String[] lines(String path, int max) {
        return readLines(path, max);
    }

    /** Entries of a directory, sorted, optionally only names with a prefix. */
    static String[] ls(String path, String prefix) {
        try {
            File d = new File(path);
            String[] names = d.list();
            if (names == null) return new String[0];
            List<String> out = new ArrayList<String>();
            for (int i = 0; i < names.length; i++) {
                if (prefix == null || names[i].startsWith(prefix)) out.add(names[i]);
            }
            String[] a = out.toArray(new String[0]);
            Arrays.sort(a);
            return a;
        } catch (Throwable t) {
            return new String[0];
        }
    }

    static String[] glob(String dir, String prefix) {
        return ls(dir, prefix);
    }

    static String trim(String s, int n) {
        if (s == null) return "?";
        s = s.trim();
        return s.length() <= n ? s : s.substring(0, n - 1) + "~";
    }

    /** kB -> "123M" */
    static String mb(long kb) {
        if (kb <= 0) return "0M";
        return (kb / 1024) + "M";
    }

    static String f(String fmt, Object... args) {
        return String.format(Locale.US, fmt, args);
    }

    private static void add(List<String> l, String s) {
        l.add(s);
    }

    // ------------------------------------------------------------------ BUILD ---

    String[] build() {
        List<String> o = new ArrayList<String>();
        add(o, "android  " + b(android.os.Build.VERSION.RELEASE) + "  sdk "
                + android.os.Build.VERSION.SDK_INT + "  " + b(android.os.Build.VERSION.INCREMENTAL));
        add(o, "model    " + b(android.os.Build.MODEL));
        add(o, "device   " + b(android.os.Build.DEVICE) + "   board " + b(android.os.Build.BOARD));
        add(o, "brand    " + b(android.os.Build.BRAND) + "   mfr " + b(android.os.Build.MANUFACTURER));
        add(o, "hardware " + b(android.os.Build.HARDWARE));
        add(o, "product  " + b(android.os.Build.PRODUCT) + "   id " + b(android.os.Build.ID));
        add(o, "tags     " + b(android.os.Build.TAGS) + "   type " + b(android.os.Build.TYPE));
        add(o, "-- fingerprint --");
        String[] fp = chunk(b(android.os.Build.FINGERPRINT), 42);
        for (int i = 0; i < fp.length && i < 3; i++) add(o, fp[i]);
        add(o, "-- java / runtime --");
        add(o, "vm       " + p("java.vm.version") + "  " + p("java.vm.name"));
        add(o, "arch     " + p("os.arch") + "  os " + p("os.version"));
        Runtime rt = Runtime.getRuntime();
        add(o, "cpus     " + rt.availableProcessors() + "   heap max "
                + (rt.maxMemory() / (1024 * 1024)) + "M now " + (rt.totalMemory() / (1024 * 1024))
                + "M");
        String up = read("/proc/uptime");
        if (up != null) {
            String[] s = up.split(" ");
            try {
                long sec = (long) Double.parseDouble(s[0]);
                add(o, "uptime   " + (sec / 3600) + "h" + ((sec / 60) % 60) + "m" + (sec % 60) + "s");
            } catch (Throwable t) {
            }
        }
        add(o, "time     " + f("%1$tY-%1$tm-%1$td %1$tH:%1$tM:%1$tS",
                java.util.Calendar.getInstance()));
        return o.toArray(new String[0]);
    }

    private static String b(String s) {
        return s == null ? "?" : s;
    }

    private static String p(String key) {
        try {
            String s = System.getProperty(key);
            return s == null ? "?" : s;
        } catch (Throwable t) {
            return "?";
        }
    }

    private static String[] chunk(String s, int n) {
        int count = (s.length() + n - 1) / n;
        String[] out = new String[count];
        for (int i = 0; i < count; i++) {
            out[i] = s.substring(i * n, Math.min(s.length(), (i + 1) * n));
        }
        return out;
    }

    // -------------------------------------------------------------------- CPU ---

    String[] cpu() {
        List<String> o = new ArrayList<String>();
        String[] ci = readLines("/proc/cpuinfo", 200);
        List<String> keys = new ArrayList<String>();
        for (int i = 0; i < ci.length; i++) {
            int c = ci[i].indexOf(':');
            if (c < 0) continue;
            String k = ci[i].substring(0, c).trim();
            String v = ci[i].substring(c + 1).trim();
            if (k.length() == 0 || keys.contains(k)) continue;
            keys.add(k);
            if (k.equals("Processor") || k.equals("model name") || k.equals("BogoMIPS")
                    || k.equals("Features") || k.equals("CPU implementer")
                    || k.equals("CPU architecture") || k.equals("CPU part")
                    || k.equals("CPU revision") || k.equals("Hardware")
                    || k.equals("Revision") || k.equals("Serial")) {
                add(o, trim(k, 12) + " " + trim(v, 32));
            }
        }
        add(o, "-- cpus --");
        add(o, "possible " + or(read("/sys/devices/system/cpu/possible"), "?")
                + "  present " + or(read("/sys/devices/system/cpu/present"), "?")
                + "  online " + or(read("/sys/devices/system/cpu/online"), "?"));
        String[] cpus = ls("/sys/devices/system/cpu", "cpu");
        int shown = 0;
        for (int i = 0; i < cpus.length && shown < 4; i++) {
            String base = "/sys/devices/system/cpu/" + cpus[i];
            if (!exists(base + "/cpufreq/scaling_cur_freq")) continue;
            add(o, cpus[i] + " " + khz(base + "/cpufreq/scaling_cur_freq") + "kHz "
                    + khz(base + "/cpufreq/cpuinfo_min_freq") + "-"
                    + khz(base + "/cpufreq/cpuinfo_max_freq") + " "
                    + or(read(base + "/cpufreq/scaling_governor"), "?"));
            shown++;
        }
        add(o, "-- load --");
        add(o, "stat " + cpuBusy());
        String la = read("/proc/loadavg");
        if (la != null) add(o, "loadavg " + trim(la, 38));
        String ver = read("/proc/version");
        if (ver != null) {
            String[] ch = chunk("kern " + ver, 44);
            for (int i = 0; i < ch.length && i < 2; i++) add(o, ch[i]);
        }
        return o.toArray(new String[0]);
    }

    private static String khz(String path) {
        String s = read(path);
        return s == null ? "?" : s.trim();
    }

    static String or(String s, String def) {
        return s == null || s.length() == 0 ? def : s;
    }

    /** busy% / idle% from /proc/stat's first line, over the time since last call. */
    private String cpuBusy() {
        String[] st = readLines("/proc/stat", 1);
        if (st.length == 0) return "?";
        String[] f = st[0].trim().split("\\s+");
        if (f.length < 5) return "?";
        long[] v = new long[f.length];
        long total = 0;
        for (int i = 1; i < f.length; i++) {
            try {
                v[i] = Long.parseLong(f[i]);
            } catch (Throwable t) {
                v[i] = 0;
            }
            total += v[i];
        }
        long idle = v.length > 4 ? v[4] : 0;
        if (v.length > 5) idle += v[5];   /* iowait counts as idle for humans */
        String out;
        long now = System.currentTimeMillis();
        if (cpuPrev != null && now - cpuPrevAt > 200) {
            long dTotal = total - cpuPrev[0];
            long dIdle = idle - cpuPrev[1];
            if (dTotal > 0) {
                long busy = 100 - (100 * dIdle) / dTotal;
                out = busy + "% busy (" + dIdle + "/" + dTotal + " jiffies idle)";
            } else {
                out = "nodelta";
            }
        } else {
            out = "sampling...";
        }
        cpuPrev = new long[] { total, idle };
        cpuPrevAt = now;
        return out;
    }

    // -------------------------------------------------------------------- MEM ---

    String[] mem() {
        List<String> o = new ArrayList<String>();
        String[] mi = readLines("/proc/meminfo", 60);
        String[] want = { "MemTotal", "MemFree", "MemAvailable", "Buffers", "Cached",
                "SwapTotal", "SwapFree", "Active", "Inactive", "Slab", "Dirty",
                "Writeback", "PageTables" };
        for (int w = 0; w < want.length; w++) {
            for (int i = 0; i < mi.length; i++) {
                if (!mi[i].startsWith(want[w] + ":")) continue;
                String[] f = mi[i].trim().split("\\s+");
                long kb = 0;
                try {
                    kb = Long.parseLong(f[1]);
                } catch (Throwable t) {
                }
                add(o, pad(want[w], 12) + pad(mb(kb), 8) + kb + " kB");
                break;
            }
        }
        add(o, "-- android --");
        try {
            ActivityManager am = (ActivityManager) act.getSystemService(android.content.Context.ACTIVITY_SERVICE);
            if (am != null) {
                ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
                am.getMemoryInfo(info);
                add(o, "lowMemory " + info.lowMemory + "  threshold "
                        + (info.threshold / (1024 * 1024)) + "M");
                if (info.totalMem > 0) add(o, "totalMem " + (info.totalMem / (1024 * 1024)) + "M");
                if (info.availMem > 0) add(o, "availMem " + (info.availMem / (1024 * 1024)) + "M");
            } else {
                add(o, "ActivityManager: null");
            }
        } catch (Throwable t) {
            add(o, "ActivityManager: " + t);
        }
        Runtime rt = Runtime.getRuntime();
        add(o, "dalvik heap " + (rt.totalMemory() / (1024 * 1024)) + "M / max "
                + (rt.maxMemory() / (1024 * 1024)) + "M, free "
                + (rt.freeMemory() / (1024 * 1024)) + "M");
        return o.toArray(new String[0]);
    }

    private static String pad(String s, int n) {
        StringBuilder sb = new StringBuilder(s);
        while (sb.length() < n) sb.append(' ');
        return sb.toString();
    }

    // ---------------------------------------------------------------- DISPLAY ---

    String[] display() {
        List<String> o = new ArrayList<String>();
        try {
            android.view.WindowManager wm = act.getWindowManager();
            if (wm != null) {
                Display d = wm.getDefaultDisplay();
                DisplayMetrics dm = new DisplayMetrics();
                d.getMetrics(dm);
                add(o, "window " + dm.widthPixels + "x" + dm.heightPixels + " px");
                add(o, "density " + dm.density + "  dpi " + dm.densityDpi + "  scaled "
                        + dm.scaledDensity);
                add(o, "xdpi " + (int) dm.xdpi + "  ydpi " + (int) dm.ydpi
                        + "  rot " + d.getRotation() + "  fmt " + d.getPixelFormat());
                try {
                    add(o, "refresh " + d.getRefreshRate() + " Hz");
                } catch (Throwable t) {
                }
                try {
                    add(o, "name " + or(d.getName(), "?"));
                } catch (Throwable t) {
                }
            } else {
                add(o, "WindowManager: null");
            }
        } catch (Throwable t) {
            add(o, "display: " + t);
        }
        add(o, "-- framebuffers --");
        String[] fb = ls("/sys/class/graphics", "fb");
        for (int i = 0; i < fb.length; i++) {
            String base = "/sys/class/graphics/" + fb[i];
            add(o, fb[i] + " " + or(read(base + "/virtual_size"), "?") + " bpp "
                    + or(read(base + "/bits_per_pixel"), "?") + " stride "
                    + or(read(base + "/stride"), "?"));
            add(o, "   " + trim(or(read(base + "/name"), "?"), 38));
        }
        add(o, "/dev/graphics: " + SysTest.join(ls("/dev/graphics", null)));
        add(o, "/dev/fb*: " + SysTest.join(glob("/dev", "fb")));
        return o.toArray(new String[0]);
    }

    // ---------------------------------------------------------------- STORAGE ---

    String[] storage() {
        List<String> o = new ArrayList<String>();
        String[] mt = readLines("/proc/mounts", 200);
        String[] want = { "/", "/system", "/data", "/cache", "/sdcard", "/mnt/sdcard",
                "/mnt/ext4", "/vendor", "/mnt/system-img" };
        for (int w = 0; w < want.length; w++) {
            for (int i = 0; i < mt.length; i++) {
                String[] f = mt[i].split("\\s+");
                if (f.length < 3 || !f[1].equals(want[w])) continue;
                String fs = stat(want[w]);
                add(o, pad(want[w], 14) + trim(f[0], 12));
                add(o, "  " + trim(f[2], 8) + " " + fs);
                break;
            }
        }
        add(o, "-- all ext4/vfat mounts --");
        int n = 0;
        for (int i = 0; i < mt.length && n < 6; i++) {
            String[] f = mt[i].split("\\s+");
            if (f.length < 3) continue;
            if (!f[2].equals("ext4") && !f[2].equals("vfat") && !f[2].equals("tmpfs")) continue;
            if (f[2].equals("tmpfs") && !f[1].equals("/data") && !f[1].equals("/system")) continue;
            add(o, trim(f[0], 14) + " " + trim(f[1], 14) + " " + f[2]);
            n++;
        }
        return o.toArray(new String[0]);
    }

    private static String stat(String path) {
        try {
            StatFs sf = new StatFs(path);
            long bs = sf.getBlockSize();
            long total = (long) sf.getBlockCount() * bs;
            long avail = (long) sf.getAvailableBlocks() * bs;
            return (avail / (1024 * 1024)) + "M free / " + (total / (1024 * 1024)) + "M";
        } catch (Throwable t) {
            return "statfs: " + t.getClass().getSimpleName();
        }
    }

    // ------------------------------------------------------------------ POWER ---

    String[] power() {
        List<String> o = new ArrayList<String>();
        try {
            android.content.Intent i = act.registerReceiver(null,
                    new android.content.IntentFilter(android.content.Intent.ACTION_BATTERY_CHANGED));
            if (i != null) {
                int level = i.getIntExtra("level", -1);
                int scale = i.getIntExtra("scale", -1);
                add(o, "level " + level + "/" + scale + "  status " + i.getIntExtra("status", -1)
                        + "  health " + i.getIntExtra("health", -1));
                add(o, "voltage " + i.getIntExtra("voltage", -1) + " mV  temp "
                        + (i.getIntExtra("temperature", -1) / 10.0) + " C");
                add(o, "plugged " + i.getIntExtra("plugged", -1) + "  present "
                        + i.getIntExtra("present", -1) + "  tech "
                        + or(i.getStringExtra("technology"), "?"));
            } else {
                add(o, "battery sticky intent: null");
            }
        } catch (Throwable t) {
            add(o, "battery: " + t);
        }
        add(o, "-- power_supply --");
        String[] ps = ls("/sys/class/power_supply", null);
        if (ps.length == 0) add(o, "(none)");
        for (int i = 0; i < ps.length && i < 3; i++) {
            String base = "/sys/class/power_supply/" + ps[i];
            add(o, ps[i] + ": " + or(read(base + "/type"), "?") + " "
                    + or(read(base + "/status"), "?") + " cap "
                    + or(read(base + "/capacity"), "?") + "%");
            String v = read(base + "/voltage_now");
            if (v != null) add(o, "  V " + v + " uV  I " + or(read(base + "/current_now"), "?")
                    + "  charge " + or(read(base + "/charge_now"), "?") + "/"
                    + or(read(base + "/charge_full"), "?"));
        }
        return o.toArray(new String[0]);
    }

    // ------------------------------------------------------------------ AUDIO ---

    String[] audio() {
        List<String> o = new ArrayList<String>();
        try {
            AudioManager am = (AudioManager) act.getSystemService(android.content.Context.AUDIO_SERVICE);
            if (am != null) {
                add(o, "music " + am.getStreamVolume(AudioManager.STREAM_MUSIC) + "/"
                        + am.getStreamMaxVolume(AudioManager.STREAM_MUSIC) + "  ring "
                        + am.getStreamVolume(AudioManager.STREAM_RING) + "/"
                        + am.getStreamMaxVolume(AudioManager.STREAM_RING));
                add(o, "system " + am.getStreamVolume(AudioManager.STREAM_SYSTEM) + "/"
                        + am.getStreamMaxVolume(AudioManager.STREAM_SYSTEM) + "  alarm "
                        + am.getStreamVolume(AudioManager.STREAM_ALARM) + "/"
                        + am.getStreamMaxVolume(AudioManager.STREAM_ALARM));
                add(o, "ringer " + am.getRingerMode() + "  mode " + am.getMode()
                        + "  musicActive " + am.isMusicActive());
            } else {
                add(o, "AudioManager: null");
            }
        } catch (Throwable t) {
            add(o, "AudioManager: " + t);
        }
        String cards = read("/proc/asound/cards");
        if (cards == null) {
            add(o, "/proc/asound/cards: missing");
        } else {
            String[] cl = cards.split("\n");
            for (int i = 0; i < cl.length && i < 4; i++) add(o, trim(cl[i], 44));
        }
        add(o, "/dev/snd: " + SysTest.join(ls("/dev/snd", null)));
        return o.toArray(new String[0]);
    }

    // -------------------------------------------------------------------- EGL ---

    String[] egl() {
        List<String> o = new ArrayList<String>();
        add(o, "egl.cfg " + or(read("/system/lib/egl/egl.cfg"), "missing"));
        add(o, "libEGL " + (exists("/system/lib/libEGL.so") ? "yes" : "NO")
                + "  libGLESv1 " + (exists("/system/lib/libGLESv1_CM.so") ? "yes" : "NO"));
        add(o, "/dev/pica: " + SysTest.join(glob("/dev", "pica")));
        try {
            Object e = javax.microedition.khronos.egl.EGLContext.getEGL();
            javax.microedition.khronos.egl.EGL10 egl =
                    (javax.microedition.khronos.egl.EGL10) e;
            javax.microedition.khronos.egl.EGLDisplay dpy = egl.eglGetDisplay(null);
            int[] maj = new int[2];
            boolean ok = egl.eglInitialize(dpy, maj);
            add(o, "eglInitialize " + ok + " " + maj[0] + "." + maj[1]);
            if (ok) {
                int VENDOR = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_VENDOR", 0x3053);
                int VERSION = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_VERSION", 0x3054);
                int EXT = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_EXTENSIONS", 0x3055);
                int APIS = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_CLIENT_APIS", 0x308D);
                add(o, "vendor " + trim(egl.eglQueryString(dpy, VENDOR), 38));
                add(o, "version " + trim(egl.eglQueryString(dpy, VERSION), 38));
                add(o, "apis " + trim(egl.eglQueryString(dpy, APIS), 40));
                String ex = egl.eglQueryString(dpy, EXT);
                if (ex != null) add(o, "ext " + trim(ex, 40));
                int[] num = new int[1];
                javax.microedition.khronos.egl.EGLConfig[] cfg =
                        new javax.microedition.khronos.egl.EGLConfig[8];
                if (egl.eglGetConfigs(dpy, cfg, cfg.length, num)) {
                    add(o, "configs " + num[0] + " (first " + Math.min(8, num[0]) + ")");
                    int NONE = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_NONE", 0x3038);
                    int R = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_RED_SIZE", 0x3024);
                    int G = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_GREEN_SIZE", 0x3023);
                    int B = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_BLUE_SIZE", 0x3022);
                    int A = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_ALPHA_SIZE", 0x3021);
                    int D = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_DEPTH_SIZE", 0x3025);
                    int S = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_STENCIL_SIZE", 0x3026);
                    int CAV = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_CONFIG_CAVEAT", 0x3027);
                    int ID = Refl.intConst("javax.microedition.khronos.egl.EGL10", "EGL_CONFIG_ID", 0x3028);
                    int[] v = new int[1];
                    for (int i = 0; i < num[0] && i < cfg.length; i++) {
                        int id = attr(egl, dpy, cfg[i], ID, v);
                        add(o, "cfg" + i + " id" + id + " " + attr(egl, dpy, cfg[i], R, v)
                                + attr(egl, dpy, cfg[i], G, v) + attr(egl, dpy, cfg[i], B, v)
                                + attr(egl, dpy, cfg[i], A, v) + " d"
                                + attr(egl, dpy, cfg[i], D, v) + " s"
                                + attr(egl, dpy, cfg[i], S, v) + " cav"
                                + attr(egl, dpy, cfg[i], CAV, v));
                    }
                    if (NONE != 0) { /* constant lookup worked */ }
                } else {
                    add(o, "eglGetConfigs failed");
                }
                egl.eglTerminate(dpy);
            }
        } catch (Throwable t) {
            add(o, "EGL: " + t);
        }
        return o.toArray(new String[0]);
    }

    private static int attr(javax.microedition.khronos.egl.EGL10 egl,
                            javax.microedition.khronos.egl.EGLDisplay dpy,
                            javax.microedition.khronos.egl.EGLConfig c, int which, int[] v) {
        try {
            if (egl.eglGetConfigAttrib(dpy, c, which, v)) return v[0];
        } catch (Throwable t) {
        }
        return -1;
    }

    // -------------------------------------------------------------------- NET ---

    String[] net() {
        List<String> o = new ArrayList<String>();
        o.addAll(Arrays.asList(wifi.split("\n")));
        add(o, "-- interfaces --");
        String[] nics = ls("/sys/class/net", null);
        for (int i = 0; i < nics.length && i < 5; i++) {
            String base = "/sys/class/net/" + nics[i];
            add(o, nics[i] + " " + or(read(base + "/operstate"), "?") + " mtu "
                    + or(read(base + "/mtu"), "?"));
            add(o, "  mac " + or(read(base + "/address"), "?"));
        }
        String[] wr = readLines("/proc/net/wireless", 4);
        for (int i = 0; i < wr.length; i++) add(o, trim(wr[i], 44));
        return o.toArray(new String[0]);
    }

    private String sampleWifi() {
        StringBuilder sb = new StringBuilder();
        try {
            Object o = act.getSystemService(android.content.Context.WIFI_SERVICE);
            if (o == null) return "wifi: no WIFI_SERVICE";
            android.net.wifi.WifiManager wm = (android.net.wifi.WifiManager) o;
            sb.append("wifi ").append(wm.isWifiEnabled() ? "enabled" : "disabled")
                    .append(" state ").append(wm.getWifiState()).append('\n');
            android.net.wifi.WifiInfo wi = wm.getConnectionInfo();
            if (wi == null) return sb.append("connectionInfo: null").toString();
            int ip = wi.getIpAddress();
            sb.append("ssid ").append(or(wi.getSSID(), "?")).append('\n');
            sb.append("ip ").append((ip & 0xff)).append('.').append((ip >> 8) & 0xff)
                    .append('.').append((ip >> 16) & 0xff).append('.').append((ip >> 24) & 0xff)
                    .append('\n');
            sb.append("bssid ").append(or(wi.getBSSID(), "?")).append(" rssi ")
                    .append(wi.getRssi()).append(" link ").append(wi.getLinkSpeed())
                    .append("M\n");
        } catch (Throwable t) {
            sb.append("wifi: ").append(t);
        }
        return sb.toString();
    }

    // ------------------------------------------------------------------- MISC ---

    String[] misc() {
        List<String> o = new ArrayList<String>();
        add(o, "kernel " + or(read("/proc/sys/kernel/osrelease"), "?"));
        String[] cl = readLines("/proc/cmdline", 1);
        if (cl.length > 0) {
            String[] ch = chunk("cmdline " + cl[0], 44);
            for (int i = 0; i < ch.length && i < 3; i++) add(o, ch[i]);
        }
        add(o, "dt model " + or(read("/proc/device-tree/model"),
                or(read("/sys/firmware/devicetree/base/model"), "?")));
        add(o, "-- devices --");
        add(o, "i2c " + SysTest.join(glob("/dev", "i2c")));
        add(o, "input " + SysTest.join(glob("/dev/input", "event")));
        add(o, "video " + SysTest.join(glob("/dev", "video")));
        add(o, "iio " + SysTest.join(ls("/sys/bus/iio/devices", null)));
        add(o, "mcu " + or(read("/sys/class/mcu/mcu0/name"), "-"));
        add(o, "-- card flags (CYANO3DS) --");
        String[] fl = ls("/sdcard/CYANO3DS", null);
        if (fl.length == 0) fl = ls("/mnt/sdcard/CYANO3DS", null);
        add(o, trim(SysTest.join(fl), 44));
        add(o, "log: " + or(Card.path(), "not writable"));
        return o.toArray(new String[0]);
    }
}
