package android.media;

/** Compile-time stub; the real android.media.ToneGenerator is used at runtime. */
public class ToneGenerator {
    public static final int TONE_PROP_BEEP = 24;
    public static final int TONE_DTMF_5 = 5;
    public ToneGenerator(int streamType, int volume) {}
    public boolean startTone(int toneType, int durationMs) { return true; }
    public void stopTone() {}
    public void release() {}
}
