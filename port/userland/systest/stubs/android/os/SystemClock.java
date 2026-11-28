package android.os;

/** Compile-time stub; the real android.os.SystemClock is used at runtime. */
public final class SystemClock {
    public static long uptimeMillis() { return 0; }
    public static long elapsedRealtime() { return 0; }
    public static void sleep(long ms) {}
}
