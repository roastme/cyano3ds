package com.cyano3ds.systest;

import java.io.File;
import java.io.FileInputStream;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.hardware.Camera;
import android.hardware.Sensor;
import android.hardware.SensorManager;
import android.media.AudioManager;
import android.net.wifi.WifiInfo;
import android.net.wifi.WifiManager;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Process;
import android.os.StatFs;

/**
 * Everything the app knows how to measure.  All static, all package-private,
 * every call wrapped: this has to run on Froyo (API 8) *and* Gingerbread
 * (API 10) on a 268 MHz ARM11, where a single missing framework method must
 * report a line of text instead of killing the process.
 *
 * Convention: one `key: value` per line, <= 54 chars, page name prepended by
 * SysView when it logs.  Nothing here blocks for more than a 100 ms sleep.
 */
final class Probes {

    static final int PAGE_BUILD = 0;
    static final int PAGE_CPU = 1;
    static final int PAGE_MEM = 2;
    static final int PAGE_DISPLAY = 3;
    static final int PAGE_SENSORS = 4;
    static final int PAGE_STORAGE = 5;
    static final int PAGE_POWER = 6;
    static final int PAGE_AUDIO = 7;
    static final int PAGE_INPUT = 8;
    static final int PAGE_CAMNET = 9;

    static final int MAXW = 54;

    private Probes() {
    }

    // ---------------------------------------------------------------- pages ---

    static String[] build(int page, SysView v) {
        try {
            switch (page) {
                case PAGE_BUILD: return buildInfo(v);
                case PAGE_CPU: return cpu(v);
                case PAGE_MEM: return mem(v);
                case PAGE_DISPLAY: return display(v);
                case PAGE_SENSORS: return sensors(v);
                case PAGE_STORAGE: return storage(v);
                case PAGE_POWER: return power(v);
                case PAGE_AUDIO: return audio(v);
                case PAGE_INPUT: return input(v);
                case PAGE_CAMNET: return camnet(v);
                default: return one("no such page " + page);
            }
        } catch (Throwable t) {
            return one("page threw: " + t);
        }
    }

    static String[] one(String s) {
        return new String[] { s };
    }

    // ---------------------------------------------------------------- BUILD ---

    private static String[] buildInfo(SysView v) {
        ArrayList<String> o = new ArrayList<String>();
        Runtime rt = Runtime.getRuntime();

        o.add("BUILD.VERSION / DEVICE");
        kv(o, "release", Build.VERSION.RELEASE);
        kv(o, "sdk", Build.VERSION.SDK + " (" + Build.VERSION.SDK_INT + ")");
        kv(o, "codename", Build.VERSION.CODENAME);
        kv(o, "incremental", Build.VERSION.INCREMENTAL);
        kv(o, "id/display", Build.ID + " / " + Build.DISPLAY);
        kv(o, "type/tags", Build.TYPE + " / " + Build.TAGS);
        o.add("");
        kv(o, "model", Build.MODEL);
        kv(o, "device", Build.DEVICE);
        kv(o, "board", Build.BOARD);
        kv(o, "brand", Build.BRAND);
        kv(o, "manufacturer", Build.MANUFACTURER);
        kv(o, "hardware", Build.HARDWARE);
        kv(o, "product", Build.PRODUCT);
        kv(o, "cpu_abi", Build.CPU_ABI);
        kv(o, "fingerprint", Build.FINGERPRINT);
        o.add("");
        o.add("VM / PROCESS");
        kv(o, "java.vm", System.getProperty("java.vm.version"));
        kv(o, "os.arch", System.getProperty("os.arch"));
        kv(o, "java.vendor", System.getProperty("java.vendor"));
        kv(o, "cores", "" + rt.availableProcessors());
        kv(o, "heap max", kb(rt.maxMemory()));
        kv(o, "heap now", kb(rt.totalMemory() - rt.freeMemory())
                + " used / " + kb(rt.totalMemory()));
        kv(o, "pid/uid", Process.myPid() + " / "
                + Process.myUid());
        return toArray(o);
    }

    // ------------------------------------------------------------------ CPU ---

    private static String[] cpu(SysView v) {
        ArrayList<String> o = new ArrayList<String>();

        o.add("CPUINFO");
        String[] ci = grep("/proc/cpuinfo", new String[] {
                "Processor", "model name", "BogoMIPS", "Features",
                "Hardware", "Revision", "Serial" }, 8);
        for (int i = 0; i < ci.length; i++) o.add(ci[i]);
        if (ci.length == 0) o.add(cat1("/proc/cpuinfo"));
        o.add("");
        kv(o, "version", cat1("/proc/version"));
        kv(o, "cmdline", cat1("/proc/cmdline"));
        kv(o, "uptime", cat1("/proc/uptime"));
        kv(o, "loadavg", cat1("/proc/loadavg"));
        kv(o, "possible", cat1("/sys/devices/system/cpu/possible"));
        kv(o, "online", cat1("/sys/devices/system/cpu/online"));
        o.add("");

        for (int c = 0; c < 4; c++) {
            String base = "/sys/devices/system/cpu/cpu" + c + "/cpufreq/";
            String cur = cat1(base + "scaling_cur_freq");
            if (cur == null) continue;
            String min = cat1(base + "cpuinfo_min_freq");
            String max = cat1(base + "cpuinfo_max_freq");
            String gov = cat1(base + "scaling_governor");
            o.add("cpu" + c + " " + khz(cur) + " min " + khz(min)
                    + " max " + khz(max) + " " + (gov == null ? "?" : gov));
        }
        String gov = cat1("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor");
        if (gov != null) kv(o, "governor", gov);

        /* busy% is a delta between two /proc/stat reads: the page is not
         * redrawn continuously, so this shows the time since the last visit. */
        long[] now = statTicks();
        if (now != null && v != null && v.cpuPrev != null) {
            long dtot = 0;
            long didle = 0;
            for (int i = 0; i < now.length && i < v.cpuPrev.length; i++) {
                dtot += now[i] - v.cpuPrev[i];
            }
            didle = (now[3] - v.cpuPrev[3]) + (now[4] - v.cpuPrev[4]);
            if (dtot > 0) {
                long busy = (dtot - didle) * 100 / dtot;
                kv(o, "busy", busy + "% over " + (dtot / 100) + " s of ticks");
            }
        }
        if (now != null) {
            if (v != null) v.cpuPrev = now;
            kv(o, "stat", "user " + now[0] + " sys " + now[2]
                    + " idle " + now[3]);
        }
        return toArray(o);
    }

    /** /proc/stat first line -> {user,nice,system,idle,iowait,irq,softirq}. */
    static long[] statTicks() {
        String line = firstLine("/proc/stat");
        if (line == null || !line.startsWith("cpu ")) return null;
        String[] f = line.trim().split("\\s+");
        long[] out = new long[f.length - 1];
        for (int i = 1; i < f.length; i++) {
            try {
                out[i - 1] = Long.parseLong(f[i]);
            } catch (Throwable t) {
                return null;
            }
        }
        return out.length >= 5 ? out : null;
    }

    // ------------------------------------------------------------------ MEM ---

    private static String[] mem(SysView v) {
        ArrayList<String> o = new ArrayList<String>();
        o.add("MEMINFO");
        String[] mi = grep("/proc/meminfo", new String[] {
                "MemTotal", "MemFree", "Buffers", "Cached", "SwapTotal",
                "SwapFree", "VmallocTotal", "VmallocUsed", "Slab", "Shmem" }, 10);
        for (int i = 0; i < mi.length; i++) o.add(mi[i]);
        o.add("");
        String[] extra = grep("/proc/meminfo", new String[] {
                "Active", "Inactive", "HighTotal", "LowTotal", "LowFree",
                "Dirty", "Writeback" }, 6);
        for (int i = 0; i < extra.length; i++) o.add(extra[i]);
        o.add("");

        try {
            Object am = v == null ? null
                    : v.getContext().getSystemService(Context.ACTIVITY_SERVICE);
            if (am != null) {
                ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
                ((ActivityManager) am).getMemoryInfo(info);
                kv(o, "am.availMem", kb(info.availMem));
                kv(o, "am.threshold", kb(info.threshold));
                kv(o, "am.lowMemory", "" + info.lowMemory);
            } else {
                o.add("am.*: no activity service");
            }
        } catch (Throwable t) {
            o.add("am.*: " + t);
        }
        try {
            Runtime rt = Runtime.getRuntime();
            kv(o, "dalvik max", kb(rt.maxMemory()));
            kv(o, "dalvik free", kb(rt.freeMemory()));
            kv(o, "dalvik total", kb(rt.totalMemory()));
            kv(o, "art/dalvik", System.getProperty("java.vm.name"));
        } catch (Throwable t) {
            o.add("dalvik: " + t);
        }
        return toArray(o);
    }

    // -------------------------------------------------------------- DISPLAY ---

    private static String[] display(SysView v) {
        ArrayList<String> o = new ArrayList<String>();
        o.add("VIEW");
        kv(o, "view size", (v == null ? "?" : v.getWidth() + "x" + v.getHeight()));
        kv(o, "text", (v == null ? "?" : v.textSize + "px/" + v.lineHeight + "px"));
        kv(o, "draws", (v == null ? "?" : Integer.toString(v.drawCount)));
        o.add("");
        o.add("FRAMEBUFFER");
        kv(o, "fb0 size", cat1("/sys/class/graphics/fb0/virtual_size"));
        kv(o, "fb0 bpp", cat1("/sys/class/graphics/fb0/bits_per_pixel"));
        kv(o, "fb0 stride", cat1("/sys/class/graphics/fb0/stride"));
        kv(o, "fb0 name", cat1("/sys/class/graphics/fb0/name"));
        kv(o, "fb0 pan", cat1("/sys/class/graphics/fb0/pan"));
        kv(o, "/proc/fb", cat1("/proc/fb"));
        File[] fb = list("/sys/class/graphics");
        kv(o, "graphics class", fb == null ? "?" : names(fb));
        File[] dv = list("/dev/graphics");
        kv(o, "/dev/graphics", dv == null ? "-" : names(dv));
        File[] egl = list("/system/lib/egl");
        kv(o, "/system/lib/egl", egl == null ? "-" : names(egl));
        o.add("");
        /* DisplayMetrics through the real framework (no stub needed). */
        try {
            Object res = call(v, "getResources");
            Object dm = call(res, "getDisplayMetrics");
            kv(o, "widthPixels", "" + field(dm, "widthPixels"));
            kv(o, "heightPixels", "" + field(dm, "heightPixels"));
            kv(o, "density", "" + field(dm, "density"));
            kv(o, "densityDpi", "" + field(dm, "densityDpi"));
            kv(o, "scaledDensity", "" + field(dm, "scaledDensity"));
        } catch (Throwable t) {
            o.add("DisplayMetrics: " + t);
        }
        return toArray(o);
    }

    // -------------------------------------------------------------- SENSORS ---

    private static String[] sensors(SysView v) {
        ArrayList<String> o = new ArrayList<String>();

        Object sm = v == null ? null : v.sm;
        if (sm == null) {
            o.add("no sensor service (getSystemService == null)");
            return toArray(o);
        }
        List<?> list = null;
        try {
            list = ((SensorManager) sm).getSensorList(SensorManager.SENSOR_ALL);
        } catch (Throwable t) {
            o.add("getSensorList threw: " + t);
        }
        kv(o, "count", list == null ? "null" : Integer.toString(list.size()));
        if (list != null) {
            for (int i = 0; i < list.size() && i < 12; i++) {
                Sensor s = (Sensor) list.get(i);
                String md;
                try {
                    md = String.valueOf(call0(s, "getMinDelay"));
                } catch (Throwable t) {
                    md = "noMeth";
                }
                o.add("#" + i + " t" + s.getType() + " " + s.getName());
                o.add("   " + s.getVendor() + " v" + s.getVersion()
                        + " rng " + f1(s.getMaximumRange())
                        + " res " + f2(s.getResolution())
                        + " pwr " + f1(s.getPower())
                        + " minD " + md);
            }
        }
        o.add("");
        o.add("LIVE (age ms)");
        if (v != null) {
            kv(o, "accel", v.accText());
            kv(o, "mag", v.magText());
            kv(o, "gyro", v.gyroText());
            kv(o, "accel evts", "" + v.accN + "  mag " + v.magN
                    + "  gyro " + v.gyroN);
            o.add("");
            o.add("GYRO TEST (Y = restart)");
            kv(o, "samples", "" + v.gyroTestN);
            kv(o, "span", v.gyroSpan() + " ms");
            kv(o, "mean deg/s", f2(v.gyroMeanX()) + " " + f2(v.gyroMeanY())
                    + " " + f2(v.gyroMeanZ()));
            kv(o, "peak |d|", f2(v.gyroPeak()));
            kv(o, "verdict", v.gyroVerdict() + "  [" + v.gyroAdvice() + "]");
        }
        return toArray(o);
    }

    // -------------------------------------------------------------- STORAGE ---

    private static String[] storage(SysView v) {
        ArrayList<String> o = new ArrayList<String>();
        o.add("MOUNTS (/proc/mounts)");
        String[] mp = { "/", "/system", "/data", "/cache", "/sdcard",
                "/mnt/sdcard", "/mnt/secure/asec", "/vendor" };
        for (int i = 0; i < mp.length; i++) {
            String m = mountOf(mp[i]);
            if (m != null) o.add(m);
        }
        o.add("");
        o.add("STATFS (MB)");
        String[] p = { "/data", "/system", "/cache", "/sdcard", "/mnt/sdcard" };
        for (int i = 0; i < p.length; i++) {
            try {
                StatFs s = new StatFs(p[i]);
                long bs = s.getBlockSize();
                long total = (long) s.getBlockCount() * bs / (1024 * 1024);
                long free = (long) s.getAvailableBlocks() * bs / (1024 * 1024);
                o.add(p[i] + ": " + free + " free / " + total + " MB");
            } catch (Throwable t) {
                o.add(p[i] + ": " + t.getClass().getSimpleName());
            }
        }
        o.add("");
        o.add("CARD");
        kv(o, "/sdcard link", linkTarget("/sdcard"));
        kv(o, "bins", count("/system/bin") + " in /system/bin, "
                + count("/system/xbin") + " in /system/xbin");
        kv(o, "/data entries", "" + count("/data"));
        return toArray(o);
    }

    // ---------------------------------------------------------------- POWER ---

    private static String[] power(SysView v) {
        ArrayList<String> o = new ArrayList<String>();
        o.add("BATTERY (sticky intent)");
        if (v == null) {
            o.add("no view");
            return toArray(o);
        }
        Intent b = v.battery();
        if (b == null) {
            o.add("ACTION_BATTERY_CHANGED: null");
        } else {
            int level = b.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
            int scale = b.getIntExtra(BatteryManager.EXTRA_SCALE, -1);
            kv(o, "level/scale", level + "/" + scale + " ("
                    + (scale > 0 ? (level * 100 / scale) : -1) + "%)");
            kv(o, "voltage", b.getIntExtra(BatteryManager.EXTRA_VOLTAGE, -1) + " mV");
            kv(o, "temperature", f1(b.getIntExtra(
                    BatteryManager.EXTRA_TEMPERATURE, 0) / 10f) + " C");
            kv(o, "technology", b.getStringExtra(BatteryManager.EXTRA_TECHNOLOGY));
            kv(o, "status", statusName(b.getIntExtra(
                    BatteryManager.EXTRA_STATUS, -1)));
            kv(o, "plugged", pluggedName(b.getIntExtra(
                    BatteryManager.EXTRA_PLUGGED, -1)));
            kv(o, "health", healthName(b.getIntExtra(
                    BatteryManager.EXTRA_HEALTH, -1)));
            kv(o, "present", "" + b.getBooleanExtra(
                    BatteryManager.EXTRA_PRESENT, false));
        }
        o.add("");
        o.add("POWER_SUPPLY");
        File[] ps = list("/sys/class/power_supply");
        kv(o, "dirs", ps == null ? "-" : names(ps));
        if (ps != null) {
            for (int i = 0; i < ps.length && i < 3; i++) {
                String d = ps[i].getPath();
                String base = "/sys/class/power_supply/" + ps[i].getName() + "/";
                kv(o, ps[i].getName() + " type", cat1(base + "type"));
                kv(o, ps[i].getName() + " online", cat1(base + "online"));
                kv(o, ps[i].getName() + " capacity", cat1(base + "capacity"));
                kv(o, ps[i].getName() + " status", cat1(base + "status"));
                if (!cat1(base + "voltage_now").equals("-")) {
                    kv(o, "voltage_now", cat1(base + "voltage_now"));
                }
                if (d == null) break;
            }
        }
        return toArray(o);
    }

    // ---------------------------------------------------------------- AUDIO ---

    private static String[] audio(SysView v) {
        ArrayList<String> o = new ArrayList<String>();
        Object am = v == null ? null : v.getContext()
                .getSystemService(Context.AUDIO_SERVICE);
        if (am == null) {
            o.add("no audio service");
        } else {
            AudioManager a = (AudioManager) am;
            kv(o, "mode", modeName(a.getMode()));
            kv(o, "ringer", ringerName(a.getRingerMode()));
            kv(o, "music active", "" + a.isMusicActive());
            String[] names = { "VOICE", "SYSTEM", "RING", "MUSIC", "ALARM",
                    "NOTIF" };
            for (int i = 0; i < names.length; i++) {
                try {
                    o.add(names[i] + ": " + a.getStreamVolume(i) + "/"
                            + a.getStreamMaxVolume(i));
                } catch (Throwable t) {
                    o.add(names[i] + ": " + t.getClass().getSimpleName());
                }
            }
        }
        o.add("");
        o.add("DEVICES");
        kv(o, "/proc/asound/cards", cat1("/proc/asound/cards"));
        File[] snd = list("/dev/snd");
        kv(o, "/dev/snd", snd == null ? "-" : names(snd));
        kv(o, "beeps", v == null ? "?" : Integer.toString(v.beepCount)
                + "  [A = 300ms beep]");
        return toArray(o);
    }

    // ---------------------------------------------------------------- INPUT ---

    private static String[] input(SysView v) {
        ArrayList<String> o = new ArrayList<String>();
        if (v == null) return one("no view");
        o.add("SEEN KEYS (" + v.keySeenCount() + ")");
        String[] kl = v.keySeenLines();
        for (int i = 0; i < kl.length; i++) o.add(kl[i]);
        o.add("");
        kv(o, "touches", "" + v.touchN);
        kv(o, "last touch", f1(v.touchX) + ", " + f1(v.touchY));
        kv(o, "tap zones", "top=next bot=prev mid=reload");
        o.add("");
        o.add("INPUT DEVICES");
        kv(o, "/dev/input", names(list("/dev/input")));
        String[] p = grep("/proc/bus/input/devices", new String[] {
                "Name=", "Handlers=" }, 6);
        for (int i = 0; i < p.length; i++) o.add(p[i]);
        return toArray(o);
    }

    // ------------------------------------------------------------- CAM / NET ---

    private static String[] camnet(SysView v) {
        ArrayList<String> o = new ArrayList<String>();
        o.add("CAMERA");
        kv(o, "/dev/video*", namesWith(list("/dev"), "video"));
        String cam = "not tried";
        try {
            Camera c = Camera.open();
            cam = c == null ? "open() == null" : "open() ok";
            if (c != null) c.release();
        } catch (Throwable t) {
            cam = "open() threw " + t.getClass().getSimpleName();
        }
        kv(o, "Camera.open", cam);
        o.add("");
        o.add("WIFI");
        Object wm = v == null ? null : v.getContext()
                .getSystemService(Context.WIFI_SERVICE);
        if (wm == null) {
            o.add("no wifi service");
        } else {
            try {
                WifiManager w = (WifiManager) wm;
                kv(o, "enabled", "" + w.isWifiEnabled());
                WifiInfo wi = w.getConnectionInfo();
                if (wi == null) {
                    o.add("connectionInfo: null");
                } else {
                    kv(o, "ssid", wi.getSSID());
                    kv(o, "bssid", wi.getBSSID());
                    kv(o, "rssi", wi.getRssi() + " dBm");
                    kv(o, "linkspeed", wi.getLinkSpeed() + " Mbps");
                    kv(o, "ip", ip4(wi.getIpAddress()));
                    kv(o, "netid", "" + wi.getNetworkId());
                }
            } catch (Throwable t) {
                o.add("wifi: " + t);
            }
        }
        o.add("");
        o.add("NET");
        kv(o, "ifaces", names(list("/sys/class/net")));
        kv(o, "/proc/net/wireless", secondLine("/proc/net/wireless"));
        kv(o, "/proc/net/dev", secondLine("/proc/net/dev"));
        return toArray(o);
    }

    // --------------------------------------------------------------- helpers ---

    static String ip4(int addr) {
        if (addr == 0) return "0.0.0.0";
        return (addr & 0xff) + "." + ((addr >> 8) & 0xff) + "."
                + ((addr >> 16) & 0xff) + "." + ((addr >> 24) & 0xff);
    }

    static String statusName(int s) {
        switch (s) {
            case 2: return "charging";
            case 3: return "discharging";
            case 4: return "not charging";
            case 5: return "full";
            case 1: return "unknown";
            default: return "?(" + s + ")";
        }
    }

    static String pluggedName(int p) {
        switch (p) {
            case 0: return "none";
            case 1: return "AC";
            case 2: return "USB";
            default: return "?(" + p + ")";
        }
    }

    static String healthName(int h) {
        switch (h) {
            case 1: return "unknown";
            case 2: return "good";
            case 3: return "overheat";
            case 4: return "dead";
            case 5: return "over voltage";
            case 6: return "failure";
            case 7: return "cold";
            default: return "?(" + h + ")";
        }
    }

    static String modeName(int m) {
        switch (m) {
            case 0: return "normal";
            case 1: return "ringtone";
            case 2: return "in_call";
            case 3: return "in_communication";
            default: return "?(" + m + ")";
        }
    }

    static String ringerName(int r) {
        switch (r) {
            case 0: return "silent";
            case 1: return "vibrate";
            case 2: return "normal";
            default: return "?(" + r + ")";
        }
    }

    static void kv(ArrayList<String> o, String k, String val) {
        if (val == null) val = "-";
        o.add(k + ": " + trim(val, MAXW - k.length() - 2));
    }

    static String trim(String s, int max) {
        if (s == null) return "-";
        if (max < 8) max = 8;
        if (s.length() <= max) return s;
        return s.substring(0, max - 1) + "~";
    }

    static String[] toArray(ArrayList<String> o) {
        String[] a = new String[o.size()];
        o.toArray(a);
        return a;
    }

    static String kb(long b) {
        return (b / 1024) + " KB";
    }

    static String khz(String s) {
        if (s == null) return "?";
        try {
            long k = Long.parseLong(s.trim());
            return (k / 1000) + " MHz";
        } catch (Throwable t) {
            return s;
        }
    }

    static String f1(float f) {
        return f1((double) f);
    }

    static String f2(float f) {
        return f2((double) f);
    }

    static String f1(double d) {
        return round(d, 10) + "";
    }

    static String f2(double d) {
        return round(d, 100) + "";
    }

    private static String round(double d, int scale) {
        double r = Math.round(d * scale) / (double) scale;
        String s = Double.toString(r);
        int dot = s.indexOf('.');
        if (dot < 0) return s + (scale == 10 ? ".0" : ".00");
        while (s.length() - dot < (scale == 10 ? 2 : 3)) s = s + "0";
        return s;
    }

    static String cat1(String path) {
        String s = read(path, 4096);
        if (s == null) return "-";
        s = s.trim();
        if (s.length() == 0) return "(empty)";
        int nl = s.indexOf('\n');
        if (nl >= 0) s = s.substring(0, nl).trim();
        return s;
    }

    static String firstLine(String path) {
        String s = read(path, 8192);
        if (s == null) return null;
        int nl = s.indexOf('\n');
        return nl < 0 ? s : s.substring(0, nl);
    }

    static String secondLine(String path) {
        String s = read(path, 8192);
        if (s == null) return "-";
        String[] l = s.split("\n");
        for (int i = 1; i < l.length; i++) {
            String t = l[i].trim();
            if (t.length() > 0) return trim(t, 40);
        }
        return "-";
    }

    /** Lines of `path` containing any of `keys`, with the key trimmed. */
    static String[] grep(String path, String[] keys, int max) {
        ArrayList<String> out = new ArrayList<String>();
        String s = read(path, 64 * 1024);
        if (s == null) return new String[0];
        String[] lines = s.split("\n");
        for (int i = 0; i < lines.length && out.size() < max; i++) {
            String t = lines[i].trim();
            for (int k = 0; k < keys.length; k++) {
                if (t.startsWith(keys[k])) {
                    out.add(trim(t.replace('\t', ' '), 46));
                    break;
                }
            }
        }
        return toArray(out);
    }

    /** The /proc/mounts line whose mount point (field 2) is exactly `mp`. */
    static String mountOf(String mp) {
        String s = read("/proc/mounts", 32 * 1024);
        if (s == null) return null;
        String[] lines = s.split("\n");
        for (int i = 0; i < lines.length; i++) {
            String[] f = lines[i].trim().split("\\s+");
            if (f.length >= 3 && f[1].equals(mp)) {
                return trim(f[0] + " " + f[1] + " " + f[2], 44);
            }
        }
        return mp + ": not mounted";
    }

    static String linkTarget(String path) {
        try {
            return new File(path).getCanonicalPath();
        } catch (Throwable t) {
            return "-";
        }
    }

    static int count(String dir) {
        File[] f = list(dir);
        return f == null ? -1 : f.length;
    }

    static File[] list(String dir) {
        try {
            File d = new File(dir);
            File[] f = d.listFiles();
            if (f == null) return null;
            java.util.Arrays.sort(f);
            return f;
        } catch (Throwable t) {
            return null;
        }
    }

    /** Only the entries starting with `prefix` (e.g. /dev/video0). */
    static String namesWith(File[] f, String prefix) {
        if (f == null) return "-";
        ArrayList<File> keep = new ArrayList<File>();
        for (int i = 0; i < f.length; i++) {
            if (f[i].getName().startsWith(prefix)) keep.add(f[i]);
        }
        if (keep.isEmpty()) return "(none)";
        File[] a = new File[keep.size()];
        keep.toArray(a);
        return names(a);
    }

    static String names(File[] f) {
        if (f == null) return "-";
        if (f.length == 0) return "(empty)";
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < f.length; i++) {
            String n = f[i].getName();
            if (sb.length() + n.length() + 1 > MAXW - 6) {
                sb.append(" +").append(f.length - i);
                break;
            }
            if (sb.length() > 0) sb.append(' ');
            sb.append(n);
        }
        return sb.toString();
    }

    static String read(String path, int max) {
        FileInputStream in = null;
        try {
            in = new FileInputStream(path);
            byte[] b = new byte[max];
            int n = 0;
            int r;
            while (n < max && (r = in.read(b, n, max - n)) > 0) n += r;
            return new String(b, 0, n);
        } catch (Throwable t) {
            return null;
        } finally {
            try {
                if (in != null) in.close();
            } catch (Throwable ignored) {
            }
        }
    }

    // --- reflection, for API > 8 members and framework classes without stubs ---

    static Object call(Object o, String method) throws Exception {
        if (o == null) return null;
        Method m = o.getClass().getMethod(method);
        return m.invoke(o);
    }

    static Object call0(Object o, String method) throws Exception {
        if (o == null) return null;
        Method m = o.getClass().getMethod(method);
        return m.invoke(o);
    }

    static Object field(Object o, String name) throws Exception {
        if (o == null) return null;
        Field f = o.getClass().getField(name);
        return f.get(o);
    }

    static IntentFilter batteryFilter() {
        return new IntentFilter(Intent.ACTION_BATTERY_CHANGED);
    }
}
