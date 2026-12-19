package android.hardware;

/** Compile-time stub; the real android.hardware.Sensor is used at runtime. */
public class Sensor {
    public static final int TYPE_ACCELEROMETER = 1;
    public static final int TYPE_MAGNETIC_FIELD = 2;
    public static final int TYPE_ORIENTATION = 3;
    public static final int TYPE_GYROSCOPE = 4;
    public static final int TYPE_LIGHT = 5;
    public static final int TYPE_PRESSURE = 6;
    public static final int TYPE_TEMPERATURE = 7;
    public static final int TYPE_PROXIMITY = 8;
    public String getName() { return ""; }
    public String getVendor() { return ""; }
    public int getVersion() { return 0; }
    public int getType() { return 0; }
    public float getMaximumRange() { return 0f; }
    public float getResolution() { return 0f; }
    public float getPower() { return 0f; }
}
