package android.content;

/** Compile-time stub; the real android.content.Intent is used at runtime. */
public class Intent {
    public static final String ACTION_BATTERY_CHANGED = "android.intent.action.BATTERY_CHANGED";
    public static final String ACTION_MAIN = "android.intent.action.MAIN";

    public String getAction() { return null; }
    public int getIntExtra(String name, int def) { return def; }
    public long getLongExtra(String name, long def) { return def; }
    public float getFloatExtra(String name, float def) { return def; }
    public String getStringExtra(String name) { return null; }
    public boolean hasExtra(String name) { return false; }
    public Object getExtra(String name) { return null; }
}
