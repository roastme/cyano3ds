package android.os;

/**
 * Compile-time stub; the real android.os.Build is used at runtime.
 *
 * NOTE: the fields are deliberately NOT `final`.  javac inlines
 * `static final String X = "";` / `static final int X = 0;` into the caller,
 * so a final placeholder stub made every Build field read as ""/0 in the dex
 * (SysTest printed an empty release and sdk 0 on CM6, 2026-11-28).  Non-final
 * fields compile to a real getstatic, which resolves against the image at
 * runtime.  Same rule for Typeface.MONOSPACE and every other value the image
 * supplies - only true API constants (KeyEvent.KEYCODE_*, Sensor.TYPE_*,
 * Intent.ACTION_*) may stay final.
 */
public class Build {
    public static String MODEL = "";
    public static String DEVICE = "";
    public static String BOARD = "";
    public static String BRAND = "";
    public static String MANUFACTURER = "";
    public static String PRODUCT = "";
    public static String HARDWARE = "";
    public static String FINGERPRINT = "";
    public static String ID = "";
    public static String DISPLAY = "";
    public static String TYPE = "";
    public static String TAGS = "";
    public static String CPU_ABI = "";
    public static String CPU_ABI2 = "";
    public static class VERSION {
        public static String RELEASE = "";
        public static String SDK = "";
        public static String INCREMENTAL = "";
        public static String CODENAME = "";
        public static int SDK_INT = 0;
    }
}
