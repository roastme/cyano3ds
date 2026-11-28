package android.hardware;

import java.util.List;

/** Compile-time stub; the real android.hardware.SensorManager is used at runtime. */
public class SensorManager {
    public static final int SENSOR_ALL = -1;
    public static final int SENSOR_DELAY_FASTEST = 0;
    public static final int SENSOR_DELAY_GAME = 1;
    public static final int SENSOR_DELAY_UI = 2;
    public static final int SENSOR_DELAY_NORMAL = 3;
    public List<Sensor> getSensorList(int type) { return null; }
    public Sensor getDefaultSensor(int type) { return null; }
    public boolean registerListener(SensorEventListener listener, Sensor sensor, int rate) {
        return false;
    }
    public void unregisterListener(SensorEventListener listener) {}
    public void unregisterListener(SensorEventListener listener, Sensor sensor) {}
}
