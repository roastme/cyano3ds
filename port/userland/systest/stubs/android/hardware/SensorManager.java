package android.hardware;

import java.util.List;

/**
 * Compile-time stub; the real android.hardware.SensorManager is used at runtime.
 *
 * Only the SENSOR_ALL / legacy SENSOR_* names are declared (Froyo names) plus the
 * TYPE_* values as plain ints, because the app has to compile against API 8 where
 * Sensor.TYPE_GYROSCOPE does not exist yet.  TYPE_GYROSCOPE is 4 in every Android
 * release, so the literal is correct for both images - it is documented at the
 * use site in SysTest.java.
 */
public class SensorManager {
    public static final int SENSOR_ALL = -1;
    public static final int SENSOR_ACCELEROMETER = 1;
    public static final int SENSOR_MAGNETIC_FIELD = 2;
    public static final int SENSOR_ORIENTATION = 3;
    public static final int SENSOR_GYROSCOPE = 4;
    public static final int SENSOR_LIGHT = 5;
    public static final int SENSOR_PRESSURE = 6;
    public static final int SENSOR_TEMPERATURE = 7;
    public static final int SENSOR_PROXIMITY = 8;

    public static final int SENSOR_DELAY_FASTEST = 0;
    public static final int SENSOR_DELAY_GAME = 1;
    public static final int SENSOR_DELAY_UI = 2;
    public static final int SENSOR_DELAY_NORMAL = 3;

    public SensorManager() {}
    public List<Sensor> getSensorList(int type) { return null; }
    public Sensor getDefaultSensor(int type) { return null; }
    public boolean registerListener(SensorEventListener l, Sensor s, int rate) { return false; }
    public void unregisterListener(SensorEventListener l) {}
    public void unregisterListener(SensorEventListener l, Sensor s) {}
}
