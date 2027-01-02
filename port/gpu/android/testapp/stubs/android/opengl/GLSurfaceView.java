package android.opengl;

import android.content.Context;
import android.view.View;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

/**
 * Compile-time stub.  Only the members this app uses are declared; the real
 * android.opengl.GLSurfaceView from /system/framework/framework.jar provides
 * everything at runtime.  It extends View/Context exactly like the real one so
 * setContentView(...) type-checks.  The nested Renderer interface must match
 * the real one exactly (3 methods) because our activity implements it.
 */
public class GLSurfaceView extends View {

    public static final int RENDERMODE_WHEN_DIRTY = 0;
    public static final int RENDERMODE_CONTINUOUSLY = 1;

    public GLSurfaceView(Context context) { super(context); }

    public void setRenderer(Renderer renderer) {}

    public void setRenderMode(int mode) {}

    public void setEGLConfigChooser(int redSize, int greenSize, int blueSize,
                                    int alphaSize, int depthSize, int stencilSize) {}

    public void onPause() {}

    public void onResume() {}

    public interface Renderer {
        void onSurfaceCreated(GL10 gl, EGLConfig config);
        void onSurfaceChanged(GL10 gl, int width, int height);
        void onDrawFrame(GL10 gl);
    }
}
