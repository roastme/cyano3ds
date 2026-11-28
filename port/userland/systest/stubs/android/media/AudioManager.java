package android.media;

/** Compile-time stub; the real android.media.AudioManager is used at runtime. */
public class AudioManager {
    public static final int STREAM_VOICE_CALL = 0;
    public static final int STREAM_SYSTEM = 1;
    public static final int STREAM_RING = 2;
    public static final int STREAM_MUSIC = 3;
    public static final int STREAM_ALARM = 4;
    public static final int STREAM_NOTIFICATION = 5;

    public static final int RINGER_MODE_SILENT = 0;
    public static final int RINGER_MODE_VIBRATE = 1;
    public static final int RINGER_MODE_NORMAL = 2;

    public static final int MODE_INVALID = -2;
    public static final int MODE_CURRENT = -1;
    public static final int MODE_NORMAL = 0;
    public static final int MODE_RINGTONE = 1;
    public static final int MODE_IN_CALL = 2;

    public int getStreamVolume(int streamType) { return 0; }
    public int getStreamMaxVolume(int streamType) { return 0; }
    public int getRingerMode() { return 0; }
    public int getMode() { return 0; }
    public void setStreamVolume(int streamType, int index, int flags) {}
    public boolean isMusicActive() { return false; }
    public boolean isSpeakerphoneOn() { return false; }
}
