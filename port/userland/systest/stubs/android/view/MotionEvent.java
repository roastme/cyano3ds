package android.view;

/** Compile-time stub; the real android.view.MotionEvent is used at runtime. */
public class MotionEvent {
    public static final int ACTION_DOWN = 0;
    public static final int ACTION_UP = 1;
    public static final int ACTION_MOVE = 2;
    public static final int ACTION_CANCEL = 3;
    public static final int ACTION_OUTSIDE = 4;

    public int getAction() { return 0; }
    public float getX() { return 0f; }
    public float getY() { return 0f; }
    public float getRawX() { return 0f; }
    public float getRawY() { return 0f; }
    public int getPointerCount() { return 1; }
    public long getEventTime() { return 0; }
}
