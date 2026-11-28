package android.content;

/**
 * Compile-time stub only; at runtime the real framework class is used.
 *
 * The service names are STRINGS in AOSP (Context.SENSOR_SERVICE == "sensor"),
 * so these constants cannot silently be wrong the way an int could.
 */
public class Context {
    public static final String SENSOR_SERVICE = "sensor";
    public static final String WINDOW_SERVICE = "window";
    public static final String LAYOUT_INFLATER_SERVICE = "layout_inflater";
    public static final String AUDIO_SERVICE = "audio";
    public static final String WIFI_SERVICE = "wifi";
    public static final String ACTIVITY_SERVICE = "activity";
    public static final String POWER_SERVICE = "power";
    public static final String CONNECTIVITY_SERVICE = "connectivity";

    public Object getSystemService(String name) { return null; }
    public String getPackageName() { return null; }
    public Intent registerReceiver(BroadcastReceiver r, IntentFilter f) { return null; }
    public void sendBroadcast(Intent i) {}
}
