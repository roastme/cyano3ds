package android.app;

import android.content.Context;
import android.os.Bundle;
import android.view.View;

/** Compile-time stub; the real android.app.Activity is used at runtime. */
public class Activity extends Context {
    protected void onCreate(Bundle savedInstanceState) {}
    protected void onResume() {}
    protected void onPause() {}
    protected void onDestroy() {}
    public void setContentView(View view) {}
    public void setTitle(CharSequence title) {}
    public Object getSystemService(String name) { return null; }
    public android.view.Window getWindow() { return null; }
}
