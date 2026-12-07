package android.hardware;

/** Compile-time stub; the real interface is used at runtime. */
public interface SensorEventListener {
    void onSensorChanged(SensorEvent event);
    void onAccuracyChanged(Sensor sensor, int accuracy);
}
