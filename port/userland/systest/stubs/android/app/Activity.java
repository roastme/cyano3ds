package android.app;

import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;

/** Compile-time stub; the real android.app.Activity is used at runtime. */
public class Activity extends Context {
    protected void onCreate(Bundle savedInstanceState) {}
    protected void onStart() {}
    protected void onResume() {}
    protected void onPause() {}
    protected void onStop() {}
    protected void onDestroy() {}
    protected void onNewIntent(Intent intent) {}
    public void setContentView(View view) {}
    public void setTitle(CharSequence title) {}
    public WindowManager getWindowManager() { return null; }
    public void runOnUiThread(Runnable action) {}
    public boolean onKeyDown(int keyCode, KeyEvent event) { return false; }
    public boolean onKeyUp(int keyCode, KeyEvent event) { return false; }
    public boolean onTouchEvent(MotionEvent event) { return false; }
    public void finish() {}
    public int getWindowManagerId() { return 0; }
}
