package com.cyano3ds.installtest;

import java.io.File;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;

/**
 * InstallTest - the in-Android APK install exerciser for Cyano3DS 0.3.0.
 *
 * This activity does exactly what a file manager or browser does when the
 * user taps an APK: it starts VIEW on the file with the package-archive MIME
 * type.  Android then runs its own PackageInstallerActivity (permission list
 * -> Install), and PackageManagerService copies the APK into /data/app and
 * asks installd to dexopt it.  Nothing here uses a hidden API or the shell.
 *
 * The payload is /sdcard/apks/hello.apk (built by the same script).  It must
 * NOT live in /CYANO3DS: the boot init bind-mounts every /CYANO3DS/*.apk into
 * /system/app, which installs it before Android starts and skips the path
 * this app tests.
 *
 * Evidence: /sdcard/installtest.log, logcat tag INSTALLTEST, and the
 * PackageInstaller's own lines in /CYANO3DS/android-log.txt.
 */
public class InstallTest extends Activity {

    static final String HELLO_PKG = "com.cyano3ds.hello";

    private static final String[] HELLO_PATHS = {
            "/sdcard/apks/hello.apk",
            "/mnt/sdcard/apks/hello.apk",
            "/sdcard/CYANO3DS/install/hello.apk",
            "/mnt/sdcard/CYANO3DS/install/hello.apk",
    };

    static InstallTest instance;
    private StatusView view;

    protected void onCreate(Bundle b) {
        super.onCreate(b);
        instance = this;
        CardLog.reset();
        CardLog.log("InstallTest 1.0 starting (pid " + android.os.Process.myPid()
                + ", uid " + android.os.Process.myUid() + ")");

        view = new StatusView(this);
        setContentView(view);
        setTitle("InstallTest");

        String found = null;
        for (int i = 0; i < HELLO_PATHS.length; i++) {
            if (CardLog.exists(HELLO_PATHS[i])) {
                found = HELLO_PATHS[i];
                break;
            }
        }
        StatusView.set(0, "InstallTest - Android PackageInstaller");
        StatusView.set(1, "payload: " + (found != null ? found : "NOT FOUND"));
        StatusView.set(4, "A = install again");
        StatusView.set(5, "B = launch " + HELLO_PKG);
        StatusView.set(7, "log: " + CardLog.path());
        CardLog.log("payload " + (found != null ? found : "NOT FOUND"));

        /* Auto-fire after the UI has had time to appear (this is also the
         * test's automation hook: no input injection needed on 3Beans). */
        view.postDelayed(new Runnable() {
            public void run() {
                runInstall("auto");
            }
        }, 4000);
    }

    protected void onResume() {
        super.onResume();
        CardLog.log("onResume");
        if (view != null) {
            view.postDelayed(new Runnable() {
                public void run() {
                    verify();
                }
            }, 1500);
        }
    }

    protected void onPause() {
        super.onPause();
        CardLog.log("onPause");
    }

    static void runInstall(String why) {
        InstallTest a = instance;
        if (a == null) return;
        a.doInstall(why);
    }

    private void doInstall(String why) {
        String path = null;
        for (int i = 0; i < HELLO_PATHS.length; i++) {
            if (CardLog.exists(HELLO_PATHS[i])) {
                path = HELLO_PATHS[i];
                break;
            }
        }
        if (path == null) {
            CardLog.log("install: payload APK not found in any of the known paths");
            StatusView.set(2, "payload missing");
            view.invalidate();
            return;
        }
        CardLog.log("install(" + why + "): ACTION_VIEW " + path
                + " type=application/vnd.android.package-archive");
        StatusView.set(2, "starting PackageInstaller...");
        view.invalidate();
        try {
            Intent i = new Intent(Intent.ACTION_VIEW);
            i.setDataAndType(Uri.fromFile(new File(path)),
                    "application/vnd.android.package-archive");
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(i);
            CardLog.log("install: startActivity returned");
            StatusView.set(2, "PackageInstaller launched");
        } catch (Throwable t) {
            CardLog.log("install: startActivity FAILED: " + t);
            StatusView.set(2, "startActivity FAILED: " + t);
        }
        view.invalidate();
    }

    private void verify() {
        try {
            android.content.pm.PackageInfo pi = getPackageManager()
                    .getPackageInfo(HELLO_PKG, 0);
            CardLog.log("VERIFY: INSTALLED " + pi.packageName
                    + " versionCode=" + pi.versionCode);
            StatusView.set(3, "INSTALLED " + pi.packageName + " v" + pi.versionCode);
        } catch (Throwable t) {
            CardLog.log("VERIFY: not installed yet (" + t + ")");
            StatusView.set(3, "not installed yet");
        }
        view.invalidate();
    }

    static void launchHello(String why) {
        InstallTest a = instance;
        if (a == null) return;
        CardLog.log("launchHello(" + why + ")");
        try {
            Intent i = a.getPackageManager().getLaunchIntentForPackage(HELLO_PKG);
            if (i == null) {
                CardLog.log("launchHello: no launch intent (not installed?)");
                return;
            }
            a.startActivity(i);
        } catch (Throwable t) {
            CardLog.log("launchHello FAILED: " + t);
        }
    }
}
