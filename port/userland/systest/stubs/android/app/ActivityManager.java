package android.app;

/** Compile-time stub; the real android.app.ActivityManager is used at runtime. */
public class ActivityManager {
    public static class MemoryInfo {
        public boolean lowMemory;
        public long threshold;
        public long availMem;
        public long totalMem;
    }
    public void getMemoryInfo(MemoryInfo outInfo) {}
    public int getMemoryClass() { return 0; }
    public boolean isLowRamDevice() { return false; }
}
