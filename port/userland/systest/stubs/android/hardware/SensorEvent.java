package android.hardware;

/**
 * Compile-time stub; the real android.hardware.SensorEvent is used at runtime.
 * The field names/types must match AOSP exactly (public final float[] values,
 * public Sensor sensor, public int accuracy, public long timestamp).
 */
public class SensorEvent {
    public final float[] values = new float[3];
    public Sensor sensor;
    public int accuracy;
    public long timestamp;
}
