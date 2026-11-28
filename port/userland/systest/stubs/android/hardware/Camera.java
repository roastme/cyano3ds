package android.hardware;

import java.util.List;

/** Compile-time stub; the real android.hardware.Camera is used at runtime. */
public class Camera {
    public static Camera open() { return null; }
    public static Camera open(int cameraId) { return null; }
    public static int getNumberOfCameras() { return 0; }
    public void release() {}
    public void lock() {}
    public void unlock() {}
    public Parameters getParameters() { return null; }

    public static class Size {
        public int width;
        public int height;
        public Size(int w, int h) { width = w; height = h; }
    }

    public static class Parameters {
        public Size getPreviewSize() { return null; }
        public Size getPictureSize() { return null; }
        public List<Size> getSupportedPreviewSizes() { return null; }
        public List<Size> getSupportedPictureSizes() { return null; }
        public int getPreviewFormat() { return 0; }
        public int getPictureFormat() { return 0; }
        public int getJpegQuality() { return 0; }
        public int getPreviewFrameRate() { return 0; }
        public String getFocusMode() { return null; }
        public String getFlashMode() { return null; }
        public List<String> getSupportedFocusModes() { return null; }
        public List<Integer> getSupportedPreviewFormats() { return null; }
        public void setPreviewSize(int w, int h) {}
        public void setPictureSize(int w, int h) {}
        public void setJpegQuality(int q) {}
    }
}
