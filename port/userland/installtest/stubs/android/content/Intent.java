package android.content;

import android.net.Uri;

/** Compile-time stub; the real android.content.Intent is used at runtime. */
public class Intent {
    public static final String ACTION_MAIN = "android.intent.action.MAIN";
    public static final String ACTION_VIEW = "android.intent.action.VIEW";
    public static final String ACTION_BOOT_COMPLETED = "android.intent.action.BOOT_COMPLETED";
    public static final int FLAG_ACTIVITY_NEW_TASK = 0x10000000;
    public static final int FLAG_ACTIVITY_CLEAR_TOP = 0x04000000;
    public Intent(String action) {}
    public Intent() {}
    public Intent setClassName(String packageName, String className) { return this; }
    public Intent setDataAndType(Uri data, String type) { return this; }
    public Intent setType(String type) { return this; }
    public Intent addFlags(int flags) { return this; }
    public String getAction() { return null; }
    public int getIntExtra(String name, int defaultValue) { return defaultValue; }
    public String getStringExtra(String name) { return null; }
    public boolean getBooleanExtra(String name, boolean defaultValue) { return defaultValue; }
}
