package android.app;

/** Compile-time stub; the real android.app.ActivityManager is used at runtime. */
public class ActivityManager {
    public static class MemoryInfo {
        public long availMem;
        public long threshold;
        public boolean lowMemory;
    }
    public void getMemoryInfo(MemoryInfo outInfo) {}
}
