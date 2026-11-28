package android.net.wifi;

/** Compile-time stub; the real android.net.wifi.WifiManager is used at runtime. */
public class WifiManager {
    public static final int WIFI_STATE_DISABLED = 1;
    public static final int WIFI_STATE_ENABLED = 3;

    public boolean isWifiEnabled() { return false; }
    public int getWifiState() { return 0; }
    public WifiInfo getConnectionInfo() { return null; }
}
