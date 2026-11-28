package android.view;

import android.content.Context;

/** Compile-time stub; the real android.view.View is used at runtime. */
public class View {
    public static final int VISIBLE = 0;
    public static final int INVISIBLE = 4;
    public static final int GONE = 8;
    public static final int NO_ID = -1;

    public View(Context context) {}
    public void setBackgroundColor(int color) {}
    public void setVisibility(int visibility) {}
    public void setPadding(int l, int t, int r, int b) {}
    public int getWidth() { return 0; }
    public int getHeight() { return 0; }
    public void invalidate() {}
    public void postInvalidate() {}
    public void setKeepScreenOn(boolean on) {}
    public void setMinimumWidth(int pq) {}
    public void setMinimumHeight(int pq) {}
}
