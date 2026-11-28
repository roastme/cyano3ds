package android.view;

import android.content.Context;
import android.graphics.Canvas;

/** Compile-time stub; the real android.view.View is used at runtime. */
public class View {
    public View(Context context) {}
    protected void onDraw(Canvas canvas) {}
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {}
    public boolean onKeyDown(int keyCode, KeyEvent event) { return false; }
    public boolean onKeyUp(int keyCode, KeyEvent event) { return false; }
    public boolean onTouchEvent(MotionEvent event) { return false; }
    public void invalidate() {}
    public void postInvalidate() {}
    public boolean postDelayed(Runnable action, long delayMillis) { return true; }
    public boolean post(Runnable action) { return true; }
    public int getWidth() { return 0; }
    public int getHeight() { return 0; }
    public void setBackgroundColor(int color) {}
    public void setFocusable(boolean focusable) {}
    public void setFocusableInTouchMode(boolean focusable) {}
    public void setKeepScreenOn(boolean on) {}
    public void setMinimumWidth(int w) {}
    public android.content.Context getContext() { return null; }
    protected void onAttachedToWindow() {}
    protected void onDetachedFromWindow() {}
    public android.content.res.Resources getResources() { return null; }
    public android.view.Window getWindow() { return null; }
}
