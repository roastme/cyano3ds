package android.content;

import android.content.pm.PackageManager;

/** Compile-time stub only; the real android.content.Context is used at runtime. */
public class Context {
    public static final String SENSOR_SERVICE = "sensor";
    public static final String AUDIO_SERVICE = "audio";
    public static final String WIFI_SERVICE = "wifi";
    public static final String ACTIVITY_SERVICE = "activity";
    public Object getSystemService(String name) { return null; }
    public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) { return null; }
    public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, String perm, Object handler) { return null; }
    public void unregisterReceiver(BroadcastReceiver receiver) {}
    public Object getApplicationContext() { return null; }
    public void startActivity(Intent intent) {}
    public PackageManager getPackageManager() { return null; }
}
