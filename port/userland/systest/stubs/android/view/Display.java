package android.view;

import android.util.DisplayMetrics;

/** Compile-time stub; the real android.view.Display is used at runtime. */
public class Display {
    public static final int ROTATION_0 = 0;
    public static final int ROTATION_90 = 1;
    public static final int ROTATION_180 = 2;
    public static final int ROTATION_270 = 3;

    public void getMetrics(DisplayMetrics outMetrics) {}
    public int getWidth() { return 0; }
    public int getHeight() { return 0; }
    public int getRotation() { return 0; }
    public int getOrientation() { return 0; }
    public int getPixelFormat() { return 0; }
    public int getRefreshRate() { return 0; }
    public String getName() { return null; }
}
