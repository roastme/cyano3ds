package com.cyano3ds.systest;

import java.io.File;
import java.io.FileInputStream;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

import android.content.Context;

/**
 * "Move to SD" (ASEC) end-to-end probe, driven from the card like the rest
 * of AUTO mode: create /sdcard/systest.auto, boot, and this runs on a
 * background thread, logging every step to /sdcard/systest.log.
 *
 * It installs the tiny Hello payload (/sdcard/CYANO3DS/Hello.apk) through
 * IPackageManager.installPackage, then calls IPackageManager.movePackage
 * with MOVE_EXTERNAL_MEDIA (2) - the exact path Settings > Move to SD takes
 * through PackageManagerService and DefContainerService into vold's
 * "asec create" - verifies the code path moved under /mnt/asec and the APK
 * inside is a real zip, then moves it back internal (MOVE_INTERNAL = 1).
 * Everything is reflection: IPackageManager and its observers are @hide.
 *
 * systest runs as a /system/app on the test card (init bind-mounts
 * CYANO3DS/*.apk), which is what grants the signatureOrSystem permissions
 * INSTALL_PACKAGES / MOVE_PACKAGE need.
 */
final class AsecProbe {

    private static boolean started;

    private AsecProbe() {
    }

    static synchronized void start(Context ctx) {
        if (started)
            return;
        started = true;
        /* No getApplicationContext(): that is API 12+, this app runs on
         * Froyo/Gingerbread. The activity context is fine for a thread. */
        final Context app = ctx;
        Thread t = new Thread(new Runnable() {
            public void run() {
                probe(app);
            }
        }, "asecprobe");
        t.start();
    }

    private static void log(String s) {
        Report.log("ASEC: " + s);
    }

    private static String describe(Throwable t) {
        StringBuilder sb = new StringBuilder();
        for (Throwable c = t; c != null; c = c.getCause()) {
            if (sb.length() > 0)
                sb.append(" <- ");
            sb.append(c.toString());
        }
        return sb.toString();
    }

    private static Object binderMethod(String cls, String method, Class<?>[] sig,
                                       Object... args) throws Exception {
        Class<?> sm = Class.forName("android.os.ServiceManager");
        Object binder = sm.getMethod("getService", String.class)
                .invoke(null, cls);
        if (binder == null)
            throw new IllegalStateException("no binder service " + cls);
        Class<?> stub = Class.forName(cls.equals("package")
                ? "android.content.pm.IPackageManager$Stub"
                : "android.os.storage.IMountService$Stub");
        return stub.getMethod("asInterface", Class.forName("android.os.IBinder"))
                .invoke(null, binder);
    }

    private static Object call(Object target, String name, Class<?>[] sig,
                               Object... args) throws Exception {
        Method m = target.getClass().getMethod(name, sig);
        return m.invoke(target, args);
    }

    private static String sourceDir(Object pm, String pkg) {
        try {
            Object info = call(pm, "getPackageInfo",
                    new Class<?>[] { String.class, Integer.TYPE }, pkg, 0);
            if (info == null)
                return null;
            Object ai = info.getClass().getField("applicationInfo").get(info);
            if (ai == null)
                return null;
            Object sd = ai.getClass().getField("sourceDir").get(ai);
            return sd == null ? null : sd.toString();
        } catch (Throwable t) {
            log("getPackageInfo(" + pkg + ") failed: " + t);
            return null;
        }
    }

    private static File helloApk() {
        String[] paths = { "/sdcard/CYANO3DS/Hello.apk",
                "/mnt/sdcard/CYANO3DS/Hello.apk", "/sdcard/Hello.apk" };
        for (int i = 0; i < paths.length; i++) {
            File f = new File(paths[i]);
            if (f.exists())
                return f;
        }
        return null;
    }

    private static Object observer(String ifaceName,
                                   final CountDownLatch latch,
                                   final int[] result,
                                   final String[] resultPkg) {
        try {
            Class<?> iface = Class.forName(ifaceName);
            InvocationHandler h = new InvocationHandler() {
                public Object invoke(Object proxy, Method m, Object[] args) {
                    /* Proxy also forwards toString/hashCode/equals; only the
                     * real callback should release the latch. */
                    String n = m.getName();
                    if (!n.equals("packageInstalled") && !n.equals("packageMoved"))
                        return null;
                    if (args != null && args.length >= 2) {
                        if (args[0] != null)
                            resultPkg[0] = String.valueOf(args[0]);
                        if (args[1] instanceof Integer)
                            result[0] = ((Integer) args[1]).intValue();
                    }
                    latch.countDown();
                    return null;
                }
            };
            return Proxy.newProxyInstance(AsecProbe.class.getClassLoader(),
                    new Class<?>[] { iface }, h);
        } catch (Throwable t) {
            log("observer " + ifaceName + " failed: " + t);
            return null;
        }
    }

    private static boolean readZipMagic(String path) {
        try {
            FileInputStream in = new FileInputStream(path);
            int b0 = in.read(), b1 = in.read();
            in.close();
            return b0 == 'P' && b1 == 'K';
        } catch (Throwable t) {
            log("read " + path + " failed: " + t);
            return false;
        }
    }

    private static void probe(Context ctx) {
        try {
            log("probe starting");
            Object pm = binderMethod("package", "getService", null);
            Class<?> pmCls = Class.forName("android.content.pm.IPackageManager");
            String pkg = "com.cyano3ds.hello";

            File apk = helloApk();
            if (apk == null) {
                log("Hello.apk not found on card, giving up");
                return;
            }
            String pre = sourceDir(pm, pkg);
            log("pre-install sourceDir=" + pre);
            boolean keep = new File("/sdcard/asec.keep").exists()
                    || new File("/mnt/sdcard/asec.keep").exists();
            if (pre != null && pre.startsWith("/mnt/asec/"))
                log("PASS container was mounted at boot (PMS asec list+mount)");
            if (pre != null) {
                log("already installed, skipping installPackage");
            } else {
                log("installing " + apk.getPath() + " (" + apk.length() + " bytes)");
                Class<?> uriCls = Class.forName("android.net.Uri");
                Object uri = uriCls.getMethod("fromFile", File.class).invoke(null, apk);
                CountDownLatch instLatch = new CountDownLatch(1);
                int[] instRc = { -999 };
                String[] instPkg = { null };
                Object instObs = observer("android.content.pm.IPackageInstallObserver",
                        instLatch, instRc, instPkg);
                try {
                    call(pm, "installPackage",
                            new Class<?>[] { uriCls,
                                    Class.forName("android.content.pm.IPackageInstallObserver"),
                                    Integer.TYPE, String.class },
                            uri, instObs, 0, "com.cyano3ds.systest");
                } catch (Throwable t) {
                    log("installPackage threw: " + describe(t));
                }
                boolean instDone = instLatch.await(60, TimeUnit.SECONDS);
                log("installPackage done=" + instDone + " rc=" + instRc[0]
                        + " pkg=" + instPkg[0] + " sourceDir=" + sourceDir(pm, pkg));
                for (int i = 0; i < 30 && sourceDir(pm, pkg) == null; i++)
                    Thread.sleep(1000);
            }
            if (sourceDir(pm, pkg) == null) {
                log("FAIL hello not installed, cannot move");
                return;
            }

            if (keep) {
                /* Persistence leg: leave the app on SD so the next boot has
                 * to mount the container itself. */
                if (pre != null && pre.startsWith("/mnt/asec/"))
                    log("PASS already on SD, leaving container for reboot");
                else
                    moveAndCheck(pm, pmCls, pkg, 2, "to SD (keep)");
                log("DONE-KEEP sourceDir=" + sourceDir(pm, pkg));
                return;
            }
            moveAndCheck(pm, pmCls, pkg, 2, "to SD");
            moveAndCheck(pm, pmCls, pkg, 1, "to internal");

            String after = sourceDir(pm, pkg);
            log("final sourceDir=" + after);
            log("DONE");
        } catch (Throwable t) {
            log("probe threw: " + describe(t));
        }
    }

    private static void moveAndCheck(Object pm, Class<?> pmCls, String pkg,
                                     int flags, String label) {
        try {
            /* The move observer cannot call back into us: a dynamic Proxy is
             * not a Binder, so Stub.asBinder(proxy) is null on the other
             * side and PMS simply has nobody to notify. Poll sourceDir
             * instead - it flips only when the move has completed. */
            CountDownLatch latch = new CountDownLatch(1);
            int[] rc = { -999 };
            String[] rpkg = { null };
            Object obs = observer("android.content.pm.IPackageMoveObserver",
                    latch, rc, rpkg);
            String want = flags == 2 ? "/mnt/asec/" : "/data/app";
            long t0 = System.currentTimeMillis();
            call(pm, "movePackage",
                    new Class<?>[] { String.class,
                            Class.forName("android.content.pm.IPackageMoveObserver"),
                            Integer.TYPE },
                    pkg, obs, flags);
            String sd = sourceDir(pm, pkg);
            while (System.currentTimeMillis() - t0 < 90000 &&
                    (sd == null || !sd.startsWith(want))) {
                Thread.sleep(1000);
                sd = sourceDir(pm, pkg);
            }
            long dt = System.currentTimeMillis() - t0;
            boolean ok = sd != null && sd.startsWith(want);
            log("move " + label + (ok ? " PASS" : " FAIL") + " (" + dt
                    + " ms) sourceDir=" + sd);
            if (flags == 2 && ok) {
                if (readZipMagic(sd))
                    log("PASS pkg.apk inside container is a zip");
                else
                    log("FAIL pkg.apk inside container unreadable/not zip");
            }
        } catch (Throwable t) {
            log("move " + label + " threw: " + describe(t));
        }
    }
}
