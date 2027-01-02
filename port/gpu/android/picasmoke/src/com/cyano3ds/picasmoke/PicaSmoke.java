package com.cyano3ds.picasmoke;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

import android.app.Activity;
import android.content.pm.ApplicationInfo;
import android.graphics.Typeface;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * PicaSmoke - one-tap hardware GPU smoke test runner for Cyano3DS.
 *
 * Automatically extracts bundled static ARMv6K pica-smoke and citrogx-smoke
 * binaries from the APK's assets/ into the app's private executable files/
 * directory, runs them on launch (or on button tap), streams live output to
 * the bottom screen, and writes fsync'd logs to /sdcard/CYANO3DS/:
 *   - /sdcard/CYANO3DS/picasmoke-app.log  (combined log + /proc/ctr_pica)
 *   - /sdcard/CYANO3DS/pica-smoke.log     (pica-smoke --log output)
 *   - /sdcard/CYANO3DS/citrogx-smoke.log  (citrogx-smoke stdout+stderr)
 *   - /sdcard/CYANO3DS/citrogx-smoke.ppm  (rendered cube readback)
 */
public class PicaSmoke extends Activity {

    private static final String TAG = "PICASMOKE";
    private static final String SD_DIR = "/sdcard/CYANO3DS";
    private static final String APP_LOG = SD_DIR + "/picasmoke-app.log";
    private static final String PICA_LOG = SD_DIR + "/pica-smoke.log";
    private static final String CITRO_LOG = SD_DIR + "/citrogx-smoke.log";
    private static final String CITRO_PPM = SD_DIR + "/citrogx-smoke.ppm";

    private TextView logView;
    private ScrollView scrollView;
    private final StringBuilder uiBuf = new StringBuilder();
    private volatile boolean running;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setTitle("PicaSmoke");

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(0xFF101418);

        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.addView(makeButton("Run All", 0));
        bar.addView(makeButton("Pica 10", 1));
        bar.addView(makeButton("CitroGX", 2));
        root.addView(bar);

        scrollView = new ScrollView(this);
        logView = new TextView(this);
        logView.setTextColor(0xFFE0F0E0);
        logView.setTextSize(10.0f);
        logView.setTypeface(Typeface.MONOSPACE);
        logView.setPadding(6, 4, 6, 4);
        logView.setText("Starting PicaSmoke...\n");
        scrollView.addView(logView);
        root.addView(scrollView);

        setContentView(root);
        startRun(0);
    }

    private Button makeButton(String label, final int mode) {
        Button b = new Button(this);
        b.setText(label);
        b.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) {
                startRun(mode);
            }
        });
        return b;
    }

    private synchronized void startRun(final int mode) {
        if (running) {
            appendUi("[busy] a run is already in progress\n");
            return;
        }
        running = true;
        uiBuf.setLength(0);
        updateUi("Running...\n");
        Thread t = new Thread(new Runnable() {
            public void run() {
                try {
                    runSuite(mode);
                } catch (Throwable e) {
                    appendLine(null, "FATAL exception: " + e);
                } finally {
                    running = false;
                }
            }
        }, "PicaSmokeRunner");
        t.start();
    }

    private void runSuite(int mode) {
        File sdDir = new File(SD_DIR);
        if (!sdDir.exists()) {
            sdDir.mkdirs();
        }
        FileOutputStream appOut = null;
        try {
            appOut = new FileOutputStream(APP_LOG, false);
        } catch (Throwable e) {
            Log.e(TAG, "cannot open " + APP_LOG + ": " + e);
        }

        appendLine(appOut, "=== PicaSmoke start (mode=" + mode + ") ===");
        File picaBin = stageBinary(appOut, "pica-smoke");
        File citroBin = stageBinary(appOut, "citrogx-smoke");

        dumpProcPica(appOut, "BEFORE");

        int picaRc = -999;
        int citroRc = -999;

        if (mode == 0 || mode == 1) {
            if (picaBin == null) {
                appendLine(appOut, "FAIL: pica-smoke binary not available");
                picaRc = 127;
            } else {
                // Remove old pica-smoke.log so this run starts clean.
                new File(PICA_LOG).delete();
                appendLine(appOut, "--- running pica-smoke --max 10 ---");
                String[] cmd = new String[] {
                    picaBin.getAbsolutePath(),
                    "--log", PICA_LOG,
                    "--max", "10"
                };
                picaRc = execAndStream(appOut, null, cmd, null);
                appendLine(appOut, "--- pica-smoke exit=" + picaRc + " ---");
            }
        }

        if (mode == 0 || mode == 2) {
            if (citroBin == null) {
                appendLine(appOut, "FAIL: citrogx-smoke binary not available");
                citroRc = 127;
            } else {
                appendLine(appOut, "--- running citrogx-smoke ---");
                FileOutputStream citroOut = null;
                try {
                    citroOut = new FileOutputStream(CITRO_LOG, false);
                } catch (Throwable e) {
                    appendLine(appOut, "WARN: cannot open " + CITRO_LOG + ": " + e);
                }
                String[] cmd = new String[] { citroBin.getAbsolutePath() };
                citroRc = execAndStream(appOut, citroOut, cmd, CITRO_PPM);
                closeQuiet(citroOut);
                appendLine(appOut, "--- citrogx-smoke exit=" + citroRc + " ---");
            }
        }

        dumpProcPica(appOut, "AFTER");

        StringBuilder sum = new StringBuilder("=== SUMMARY:");
        if (mode == 0 || mode == 1) {
            sum.append(" pica-smoke=").append(picaRc == 0 ? "PASS" : "FAIL(" + picaRc + ")");
        }
        if (mode == 0 || mode == 2) {
            sum.append(" citrogx-smoke=").append(citroRc == 0 ? "PASS" : "FAIL(" + citroRc + ")");
        }
        sum.append(" ===");
        appendLine(appOut, sum.toString());
        appendLine(appOut, "Logs saved in " + SD_DIR + "/");
        closeQuiet(appOut);
    }

    private File stageBinary(FileOutputStream log, String name) {
        File dst = new File(getFilesDir(), name);
        boolean copied = false;

        // 1. Prefer binary bundled inside this APK's assets/<name>.
        ApplicationInfo ai = getApplicationInfo();
        if (ai != null && ai.sourceDir != null) {
            ZipFile zf = null;
            InputStream in = null;
            FileOutputStream out = null;
            try {
                zf = new ZipFile(ai.sourceDir);
                ZipEntry ze = zf.getEntry("assets/" + name);
                if (ze != null) {
                    in = zf.getInputStream(ze);
                    out = new FileOutputStream(dst, false);
                    byte[] buf = new byte[16384];
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        out.write(buf, 0, n);
                    }
                    out.flush();
                    copied = true;
                    appendLine(log, "staged " + name + " from APK (" + ze.getSize() + " B)");
                }
            } catch (Throwable e) {
                appendLine(log, "WARN: APK extract " + name + " failed: " + e);
            } finally {
                closeQuiet(out);
                closeQuiet(in);
                if (zf != null) {
                    try { zf.close(); } catch (Throwable ignore) {}
                }
            }
        }

        // 2. Fallback: copy from /sdcard/CYANO3DS/<name> if present.
        if (!copied) {
            File sdBin = new File(SD_DIR, name);
            if (sdBin.exists()) {
                FileInputStream in = null;
                FileOutputStream out = null;
                try {
                    in = new FileInputStream(sdBin);
                    out = new FileOutputStream(dst, false);
                    byte[] buf = new byte[16384];
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        out.write(buf, 0, n);
                    }
                    out.flush();
                    copied = true;
                    appendLine(log, "staged " + name + " from " + sdBin.getAbsolutePath());
                } catch (Throwable e) {
                    appendLine(log, "WARN: SD copy " + name + " failed: " + e);
                } finally {
                    closeQuiet(out);
                    closeQuiet(in);
                }
            }
        }

        // 3. Fallback: /system/bin/<name>.
        if (!copied) {
            File sysBin = new File("/system/bin", name);
            if (sysBin.exists()) {
                appendLine(log, "using " + sysBin.getAbsolutePath());
                return sysBin;
            }
            return null;
        }

        try {
            Process p = Runtime.getRuntime().exec(new String[] {
                "/system/bin/chmod", "0755", dst.getAbsolutePath()
            });
            p.waitFor();
        } catch (Throwable e) {
            appendLine(log, "WARN: chmod 0755 " + name + " failed: " + e);
        }
        return dst;
    }

    private int execAndStream(FileOutputStream appOut, FileOutputStream extraOut,
                              String[] cmd, String ppmPath) {
        try {
            ProcessBuilder pb = new ProcessBuilder(cmd);
            pb.redirectErrorStream(true);
            if (ppmPath != null) {
                Map<String, String> env = pb.environment();
                env.put("CITROGX_SMOKE_PPM", ppmPath);
            }
            Process p = pb.start();
            BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream()));
            String line;
            while ((line = br.readLine()) != null) {
                appendLine(appOut, line);
                if (extraOut != null) {
                    writeSync(extraOut, line + "\n");
                }
            }
            br.close();
            return p.waitFor();
        } catch (Throwable e) {
            appendLine(appOut, "EXEC ERROR: " + e);
            return -1;
        }
    }

    private void dumpProcPica(FileOutputStream appOut, String label) {
        appendLine(appOut, "--- /proc/ctr_pica (" + label + ") ---");
        BufferedReader br = null;
        try {
            br = new BufferedReader(new InputStreamReader(new FileInputStream("/proc/ctr_pica")));
            String line;
            while ((line = br.readLine()) != null) {
                appendLine(appOut, "  " + line);
            }
        } catch (Throwable e) {
            appendLine(appOut, "  (unavailable: " + e + ")");
        } finally {
            closeQuiet(br);
        }
    }

    private void appendLine(FileOutputStream out, String line) {
        Log.i(TAG, line);
        if (out != null) {
            writeSync(out, line + "\n");
        }
        appendUi(line + "\n");
    }

    private void writeSync(FileOutputStream out, String s) {
        try {
            out.write(s.getBytes("UTF-8"));
            out.flush();
            out.getFD().sync();
        } catch (Throwable ignore) {}
    }

    private void appendUi(String s) {
        synchronized (uiBuf) {
            uiBuf.append(s);
            if (uiBuf.length() > 16384) {
                uiBuf.delete(0, uiBuf.length() - 12288);
            }
            updateUi(uiBuf.toString());
        }
    }

    private void updateUi(final String text) {
        runOnUiThread(new Runnable() {
            public void run() {
                if (logView != null) {
                    logView.setText(text);
                }
                if (scrollView != null) {
                    scrollView.fullScroll(ScrollView.FOCUS_DOWN);
                }
            }
        });
    }

    private static void closeQuiet(java.io.Closeable c) {
        if (c != null) {
            try { c.close(); } catch (Throwable ignore) {}
        }
    }
}
