package javax.microedition.khronos.egl;

/**
 * Compile-time stub; the real (large) interface comes from framework.jar at
 * runtime.  Only the members SysTest uses to *list* configurations are declared,
 * and the EGL_* enum constants are deliberately ABSENT: they are read out of the
 * real interface reflectively so a wrong literal here cannot lie.
 */
public interface EGL10 {
    EGLDisplay eglGetDisplay(Object native_display);
    boolean eglInitialize(EGLDisplay dpy, int[] major_minor);
    boolean eglTerminate(EGLDisplay dpy);
    String eglQueryString(EGLDisplay dpy, int name);
    boolean eglGetConfigs(EGLDisplay dpy, EGLConfig[] configs, int config_size, int[] num_config);
    boolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config, int attribute, int[] value);
}
