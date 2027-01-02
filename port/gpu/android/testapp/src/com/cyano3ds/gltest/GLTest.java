package com.cyano3ds.gltest;

import java.io.FileOutputStream;
import java.lang.reflect.Array;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.FloatBuffer;

import android.app.Activity;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.util.Log;
import android.view.View;

import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

/**
 * GLTest - a self-describing GLES1.1 test card for the Cyano3DS PICA driver.
 *
 * One screen, 12 labelled cells, each isolating one thing that has broken (or
 * could break) in the NovaGL/pica path: vertex colour, projection, texture
 * upload and filtering, power-of-two padding for the 1024x512 / 512x1024 class
 * of shapes Angry Birds uses, ETC1 block order, alpha test, blending,
 * multitexture, depth and colour mask.
 *
 * Everything that is normal is a solid, recognisable pattern; every cell that
 * depends on a working path shows a marker (corner squares, centre cross) so a
 * wrong answer is visible at a glance instead of "looks a bit odd".
 *
 * Results are also written to logcat (tag GLTEST) and, when the launch is
 * allowed to write external storage, to /sdcard/gltest.log.
 */
public class GLTest extends Activity {

    private GLSurfaceView view;

    private static final String TAG = "GLTEST";

    /** Log to logcat AND straight to the card file.  logdump dropped the two
     *  "probe: setRenderer done"/"setContentView begin" lines on the
     *  2026-11-14b 3Beans run even though the dex contained them, and the whole
     *  point of those lines is to survive a boot where the GL thread never gets
     *  anywhere.  The card write is the channel the RESULT line already uses. */
    private static void trace(String s) {
        Log.i(TAG, s);
        Card.cardWrite(s + "\n");
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        probe();
        view = new GLSurfaceView(this);
        view.setEGLConfigChooser(8, 8, 8, 8, 16, 0);
        view.setRenderer(new Card());
        // 2026-11-14b: on hardware the process last logged "probe: end" and then
        // nothing, so the stall is somewhere in setRenderer/setContentView (the
        // GLThread is started by setRenderer, the surface by setContentView).
        // These two lines pin it down from the log alone.
        trace("probe: setRenderer done");
        view.setRenderMode(GLSurfaceView.RENDERMODE_WHEN_DIRTY);
        trace("probe: setContentView begin");
        try {
            setContentView(view);
            trace("probe: setContentView OK");
        } catch (Throwable t) {
            trace("probe: setContentView threw :: " + t);
        }
        setTitle("GLTest");
    }

    /**
     * Launch-crash diagnostics (2026-11-13g).  The stock build dies inside
     * PhoneWindow.generateLayout -> FrameLayout.<init> -> View.<init> ->
     * TypedArray.getDrawable -> AssetManager.getPooledString with an
     * ArrayIndexOutOfBoundsException on mStringBlocks[cookie-1].  This dumps
     * the asset-manager state (string blocks, cookie names, theme attachment)
     * and the raw TypedArray for the exact failing obtain (the decor layout
     * screen_title.xml line 25 FrameLayout with the View styleable), all via
     * reflection because the compile-time stubs only cover the GLES path.
     * XmlPullParser.START_TAG == 2; TypedValue fields are read reflectively.
     */
    private void probe() {
        Log.i(TAG, "probe: begin");
        try {
            Object res = getClass().getMethod("getResources").invoke(this);
            Object am = res.getClass().getMethod("getAssets").invoke(res);

            try {
                Object ai = getClass().getMethod("getApplicationInfo").invoke(this);
                Log.i(TAG, "probe: app.isThemeable="
                        + ai.getClass().getField("isThemeable").get(ai));
            } catch (Throwable t) {
                Log.i(TAG, "probe: isThemeable fail :: " + t);
            }

            try {
                Object blocks = am.getClass().getDeclaredField("mStringBlocks").get(am);
                Log.i(TAG, "probe: mStringBlocks=" + (blocks == null ? "null"
                        : Integer.toString(Array.getLength(blocks))));
            } catch (Throwable t) {
                Log.i(TAG, "probe: mStringBlocks fail :: " + t);
            }
            try {
                Object sys = am.getClass().getDeclaredField("sSystem").get(null);
                Object b = sys.getClass().getDeclaredField("mStringBlocks").get(sys);
                Log.i(TAG, "probe: sSystem.blocks=" + (b == null ? "null"
                        : Integer.toString(Array.getLength(b))));
            } catch (Throwable t) {
                Log.i(TAG, "probe: sSystem fail :: " + t);
            }

            StringBuilder sb = new StringBuilder("probe: cookies");
            for (int c = 1; c <= 6; c++) {
                try {
                    sb.append(' ').append(c).append('=')
                            .append(am.getClass().getMethod("getCookieName", int.class)
                                    .invoke(am, Integer.valueOf(c)));
                } catch (Throwable t) {
                    sb.append(' ').append(c).append("=ERR(")
                            .append(t.getClass().getSimpleName()).append(')');
                }
            }
            Log.i(TAG, sb.toString());

            try {
                int n = ((Integer) am.getClass().getMethod("getBasePackageCount")
                        .invoke(am)).intValue();
                sb = new StringBuilder("probe: basePackages n=").append(n);
                for (int i = 0; i < n; i++) {
                    sb.append(" [id=0x").append(Integer.toHexString(
                            ((Integer) am.getClass().getMethod("getBasePackageId", int.class)
                                    .invoke(am, Integer.valueOf(i))).intValue()))
                            .append(' ').append(am.getClass()
                                    .getMethod("getBasePackageName", int.class)
                                    .invoke(am, Integer.valueOf(i))).append(']');
                }
                Log.i(TAG, sb.toString());
            } catch (Throwable t) {
                Log.i(TAG, "probe: basePackages fail :: " + t);
            }

            try {
                Log.i(TAG, "probe: themeSupport="
                        + am.getClass().getMethod("hasThemeSupport").invoke(am)
                        + " themePkg=" + am.getClass().getMethod("getThemePackageName").invoke(am)
                        + " themeCookie=" + am.getClass().getMethod("getThemeCookie").invoke(am));
            } catch (Throwable t) {
                Log.i(TAG, "probe: theme fields fail :: " + t);
            }
            try {
                Object cfg = res.getClass().getMethod("getConfiguration").invoke(res);
                Object ct = cfg.getClass().getField("customTheme").get(cfg);
                String tp = null;
                if (ct != null) {
                    tp = (String) ct.getClass().getMethod("getThemePackageName").invoke(ct);
                }
                Log.i(TAG, "probe: config.customTheme=" + ct + " pkg=" + tp);
            } catch (Throwable t) {
                Log.i(TAG, "probe: config.customTheme fail :: " + t);
            }

            // --- the exact failing obtain: screen_title.xml line 25 FrameLayout ---
            try {
                Class<?> rs = Class.forName("com.android.internal.R$styleable");
                Class<?> ra = Class.forName("com.android.internal.R$attr");
                Class<?> rl = Class.forName("com.android.internal.R$layout");
                int[] viewS = (int[]) rs.getField("View").get(null);
                int bgIdx = rs.getField("View_background").getInt(null);
                int flStyle = ra.getField("frameLayoutStyle").getInt(null);
                int screenTitle = rl.getField("screen_title").getInt(null);
                Log.i(TAG, "probe: bgIdx=" + bgIdx + " attr=0x"
                        + Integer.toHexString(viewS[bgIdx]) + " flStyle=0x"
                        + Integer.toHexString(flStyle) + " screen_title=0x"
                        + Integer.toHexString(screenTitle));
                Object p = res.getClass().getMethod("getLayout", int.class)
                        .invoke(res, Integer.valueOf(screenTitle));
                Method next = p.getClass().getMethod("next");
                while (((Integer) next.invoke(p)).intValue() != 2) { /* START_TAG */ }
                Log.i(TAG, "probe: parser at " + p.getClass().getMethod("getName").invoke(p)
                        + " line " + p.getClass().getMethod("getLineNumber").invoke(p));
                Method osa = null;
                for (Method m : getClass().getMethods()) {
                    if ("obtainStyledAttributes".equals(m.getName())
                            && m.getParameterTypes().length == 4) {
                        osa = m;
                        break;
                    }
                }
                Object ta = osa.invoke(this, p, viewS,
                        Integer.valueOf(flStyle), Integer.valueOf(0));
                try {
                    int[] data = (int[]) ta.getClass().getDeclaredField("mData").get(ta);
                    int n = data.length / 6;
                    sb = new StringBuilder();
                    int emitted = 0;
                    for (int i = 0; i < n; i++) {
                        if (data[i * 6] == 0) continue;      // TYPE_NULL slot
                        sb.append(i).append(":[t=0x").append(Integer.toHexString(data[i * 6]))
                                .append(" d=0x").append(Integer.toHexString(data[i * 6 + 1]))
                                .append(" c=").append(data[i * 6 + 2])
                                .append(" r=0x").append(Integer.toHexString(data[i * 6 + 3]))
                                .append("] ");
                        if (++emitted % 3 == 0) {
                            Log.i(TAG, sb.toString());
                            sb.setLength(0);
                        }
                    }
                    if (sb.length() > 0) Log.i(TAG, sb.toString());
                    Log.i(TAG, "probe: TA entries=" + emitted + "/" + n);
                } catch (Throwable t) {
                    Log.i(TAG, "probe: TA dump threw :: " + t);
                }
                try {
                    Object tv = ta.getClass().getMethod("peekValue", int.class)
                            .invoke(ta, Integer.valueOf(bgIdx));
                    if (tv == null) {
                        Log.i(TAG, "probe: bg tv=null");
                    } else {
                        Log.i(TAG, "probe: bg tv=type=0x" + Integer.toHexString(
                                        ((Integer) tv.getClass().getField("type").get(tv)).intValue())
                                + " data=0x" + Integer.toHexString(
                                        ((Integer) tv.getClass().getField("data").get(tv)).intValue())
                                + " cookie=" + tv.getClass().getField("assetCookie").get(tv)
                                + " resid=0x" + Integer.toHexString(
                                        ((Integer) tv.getClass().getField("resourceId").get(tv)).intValue())
                                + " str=" + tv.getClass().getField("string").get(tv));
                    }
                } catch (Throwable t) {
                    Log.i(TAG, "probe: bg peek threw :: " + t);
                }
                try {
                    Object d = ta.getClass().getMethod("getDrawable", int.class)
                            .invoke(ta, Integer.valueOf(bgIdx));
                    Log.i(TAG, "probe: bg drawable=" + d);
                } catch (Throwable t) {
                    Log.i(TAG, "probe: bg getDrawable threw :: " + t);
                }
                ta.getClass().getMethod("recycle").invoke(ta);
                p.getClass().getMethod("close").invoke(p);
            } catch (Throwable t) {
                Log.i(TAG, "probe: stylechain fail :: " + t);
            }
        } catch (Throwable t) {
            Log.i(TAG, "probe: outer fail :: " + t);
        }
        Log.i(TAG, "probe: end");
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (view != null) view.onResume();
    }

    @Override
    protected void onPause() {
        super.onPause();
        if (view != null) view.onPause();
    }

    // ----------------------------------------------------------------------
    private static final class Card implements GLSurfaceView.Renderer {

        private static final String TAG = "GLTEST";

        private Object gl;
        private int w, h;
        private int frames;
        private boolean reported;
        private static boolean dumped;

        private final int COL = 4, ROW = 4;
        private int cw, ch;

        // texture ids: [0] checker nearest, [1] checker linear, [2] corners 1024x512,
        // [3] corners 256x512, [4] gradient, [5] solid magenta, [6] solid green
        // ([5]/[6] exist only for cell A: NovaGL emits ONE texcoord set to every
        //  sampler, so a unit-1 texture is only ever sampled at UV (0,0) - a
        //  solid colour is what makes that test judgeable.)
        private final int[] tex = new int[7];

        private final StringBuilder report = new StringBuilder();

        // ---- lifecycle ---------------------------------------------------
        public void onSurfaceCreated(GL10 g, EGLConfig cfg) {
            // First line: proves the GL thread reached the renderer callback.  If
            // the log stops before this, the stall is in libEGL/eglInitialize/the
            // driver and not in any GL call this app makes.
            Log.i(TAG, "renderer: onSurfaceCreated entered");
            cardWrite("renderer: onSurfaceCreated entered\n");
            gl = g;
            dumpGlClass(g);
            Log.i(TAG, "vendor   = " + str(GL.GL_VENDOR));
            Log.i(TAG, "renderer = " + str(GL.GL_RENDERER));
            Log.i(TAG, "version  = " + str(GL.GL_VERSION));
            Log.i(TAG, "ext      = " + str(GL.GL_EXTENSIONS));

            int[] ids = new int[7];
            GL.call(gl, "glGenTextures", Integer.valueOf(7), ids, Integer.valueOf(0));
            for (int i = 0; i < 7; i++) tex[i] = ids[i];

            upload(tex[0], GL.GL_NEAREST, GL.GL_CLAMP_TO_EDGE, GL.makeChecker(64, 8), 64, 64);
            upload(tex[1], GL.GL_LINEAR, GL.GL_REPEAT, GL.makeChecker(64, 8), 64, 64);
            upload(tex[2], GL.GL_NEAREST, GL.GL_CLAMP_TO_EDGE, GL.makeCorners(1024, 512), 1024, 512);
            upload(tex[3], GL.GL_NEAREST, GL.GL_CLAMP_TO_EDGE, GL.makeCorners(256, 512), 256, 512);
            upload(tex[4], GL.GL_LINEAR, GL.GL_CLAMP_TO_EDGE, GL.makeGradient(128, 128), 128, 128);
            upload(tex[5], GL.GL_NEAREST, GL.GL_CLAMP_TO_EDGE, GL.makeSolid(8, 255, 0, 255), 8, 8);
            upload(tex[6], GL.GL_NEAREST, GL.GL_CLAMP_TO_EDGE, GL.makeSolid(8, 0, 255, 0), 8, 8);

            // ETC1 is a separate upload path (compressed); record whether the
            // binding exposes it so a missing cell 7 is explained in the log.
            append("etc1-binding=" + (GL.has(gl, "glCompressedTexImage2D", 8) ? "yes" : "no"));
            // PVRTC is advertised by the extension string, not by a method
            // (glCompressedTexImage2D is the same binding as ETC1's).
            String exts = str(GL.GL_EXTENSIONS);
            append("pvrtc-ext=" + (exts != null
                    && exts.indexOf("GL_IMG_texture_compression_pvrtc") >= 0
                    ? "yes" : "no"));
        }

        public void onSurfaceChanged(GL10 g, int width, int height) {
            Log.i(TAG, "renderer: onSurfaceChanged entered " + width + "x" + height);
            gl = g;
            w = width;
            h = height;
            cw = w / COL;
            ch = h / ROW;
            Log.i(TAG, "surface " + w + "x" + h + " cell " + cw + "x" + ch);
            GL.call(gl, "glViewport", Integer.valueOf(0), Integer.valueOf(0),
                    Integer.valueOf(w), Integer.valueOf(h));
            GL.call(gl, "glMatrixMode", Integer.valueOf(GL.GL_PROJECTION));
            GL.call(gl, "glLoadIdentity");
            // y grows downwards: cell (col,row) starts at (col*cw, row*ch)
            GL.call(gl, "glOrthof", Float.valueOf(0), Float.valueOf(w),
                    Float.valueOf(h), Float.valueOf(0), Float.valueOf(-1), Float.valueOf(1));
            GL.call(gl, "glMatrixMode", Integer.valueOf(GL.GL_MODELVIEW));
            GL.call(gl, "glLoadIdentity");
        }

        public void onDrawFrame(GL10 g) {
            if (frames == 0) {
                Log.i(TAG, "renderer: onDrawFrame entered");
                cardWrite("renderer: onDrawFrame entered\n");
            }
            gl = g;
            if (frames++ > 0) return;          // RENDERMODE_WHEN_DIRTY: draw once

            GL.call(gl, "glViewport", Integer.valueOf(0), Integer.valueOf(0),
                    Integer.valueOf(w), Integer.valueOf(h));
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_DEPTH_TEST));
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_BLEND));
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_ALPHA_TEST));
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_SCISSOR_TEST));
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1), Float.valueOf(1),
                    Float.valueOf(1));
            GL.call(gl, "glClearColor", Float.valueOf(0.1f), Float.valueOf(0.1f),
                    Float.valueOf(0.2f), Float.valueOf(1));
            GL.call(gl, "glClear", Integer.valueOf(GL.GL_COLOR_BUFFER_BIT
                    | GL.GL_DEPTH_BUFFER_BIT));

            // vertex-array draw path: GLES 1.1 has no immediate mode on this binding
            GL.call(gl, "glEnableClientState", Integer.valueOf(GL.GL_VERTEX_ARRAY));
            GL.call(gl, "glDisableClientState", Integer.valueOf(GL.GL_COLOR_ARRAY));
            GL.call(gl, "glDisableClientState", Integer.valueOf(GL.GL_TEXTURE_COORD_ARRAY));

            clearError("start");
            cell1Bars();      label("1", 0, 0);
            cell2Gradient();  label("2", 1, 0);
            cell3Tex();       label("3", 2, 0);
            cell4Repeat();    label("4", 3, 0);
            cell5Npot();      label("5", 0, 1);
            cell6OddShape();  label("6", 1, 1);
            cell7Etc1();      label("7", 2, 1);
            cell8AlphaTest(); label("8", 3, 1);
            cell9Blend();     label("9", 0, 2);
            cellAMulti();     label("A", 1, 2);
            cellBDepth();     label("B", 2, 2);
            cellCMask();      label("C", 3, 2);
            cellPvrtc(false); label("D", 0, 3);
            cellPvrtc(true);  label("E", 1, 3);

            GL.call(gl, "glFinish");
            if (!reported) {
                reported = true;
                selfCheck();
            }
        }

        // ---- vertex-array draw path (GLES 1.1 has no immediate mode) -------
        private final FloatBuffer posBuf = GL.fbuf(64 * 3);
        private final FloatBuffer uvBuf = GL.fbuf(64 * 2);
        private final FloatBuffer colBuf = GL.fbuf(64 * 4);

        private void beginV() {
            posBuf.position(0); uvBuf.position(0); colBuf.position(0);
        }
        private void v3(float x, float y, float z) { posBuf.put(x).put(y).put(z); }
        private void uv2(float u, float t) { uvBuf.put(u).put(t); }
        private void c4(float r, float g, float b, float a) { colBuf.put(r).put(g).put(b).put(a); }
        /** Strip-order rect corners TL,TR,BL,BR. */
        private void quadXY(float x, float y, float w, float h, float z) {
            v3(x, y, z); v3(x + w, y, z); v3(x, y + h, z); v3(x + w, y + h, z);
        }
        private void quadUV(float u0, float v0, float u1, float v1) {
            uv2(u0, v0); uv2(u1, v0); uv2(u0, v1); uv2(u1, v1);
        }
        private void drawArrays(int mode, int nv, boolean uv, boolean col) {
            posBuf.position(0);
            GL.call(gl, "glVertexPointer", Integer.valueOf(3), Integer.valueOf(GL.GL_FLOAT),
                    Integer.valueOf(0), posBuf);
            if (uv) {
                uvBuf.position(0);
                GL.call(gl, "glEnableClientState", Integer.valueOf(GL.GL_TEXTURE_COORD_ARRAY));
                GL.call(gl, "glTexCoordPointer", Integer.valueOf(2), Integer.valueOf(GL.GL_FLOAT),
                        Integer.valueOf(0), uvBuf);
            } else {
                GL.call(gl, "glDisableClientState", Integer.valueOf(GL.GL_TEXTURE_COORD_ARRAY));
            }
            if (col) {
                colBuf.position(0);
                GL.call(gl, "glEnableClientState", Integer.valueOf(GL.GL_COLOR_ARRAY));
                GL.call(gl, "glColorPointer", Integer.valueOf(4), Integer.valueOf(GL.GL_FLOAT),
                        Integer.valueOf(0), colBuf);
            } else {
                GL.call(gl, "glDisableClientState", Integer.valueOf(GL.GL_COLOR_ARRAY));
            }
            GL.call(gl, "glDrawArrays", Integer.valueOf(mode), Integer.valueOf(0),
                    Integer.valueOf(nv));
        }

        // ---- cells -------------------------------------------------------
        private void cell1Bars() {
            quadCol(0, 0, 1, 0, 0);
            quadCol(1, 0, 0, 1, 0);
            quadCol(2, 0, 0, 0, 1);
            quadCol(3, 0, 1, 1, 1);
        }

        private void cell2Gradient() {
            int x = cw, y = 0;
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
            beginV();
            quadXY(x, y, cw, ch, 0);
            // strip TL,TR,BL,BR = old GL_QUADS corners red,yellow,green,blue
            c4(1, 0, 0, 1); c4(1, 1, 0, 1); c4(0, 1, 0, 1); c4(0, 0, 1, 1);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, true);
        }

        private void cell3Tex() {
            bind(tex[0]);
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_MAG_FILTER), Integer.valueOf(GL.GL_NEAREST));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_MIN_FILTER), Integer.valueOf(GL.GL_NEAREST));
            quadTex(2, 0, 0, 0, 1, 1);
        }

        private void cell4Repeat() {
            bind(tex[1]);
            // UV 0..3: REPEAT must tile; CLAMP would smear the edge pixels
            quadTex(3, 0, 0, 0, 3, 3);
        }

        private void cell5Npot() {
            bind(tex[2]);                      // 1024x512, the AB shape class
            quadTex(0, 1, 0, 0, 1, 1);
        }

        private void cell6OddShape() {
            bind(tex[3]);                      // 256x512
            quadTex(1, 1, 0, 0, 1, 1);
        }

        private void cell7Etc1() {
            int x = 2 * cw, y = ch;
            // Grey background FIRST, and the ETC1 quad INSET by 6 px so the grey
            // ring survives.  The old cell drew the ETC1 quad over the whole
            // background, so "all black" could not tell "ETC1 sampled black"
            // from "the textured quad never drew" (the previous verdict pass
            // read it as "the colour-only background failed too").  Now:
            //   quadrants/stripes      -> PASS
            //   black + grey ring      -> quad drew, sample is black (decode)
            //   solid grey, no black   -> the textured quad never drew
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(0.2f), Float.valueOf(0.2f),
                    Float.valueOf(0.2f), Float.valueOf(1));
            beginV();
            quadXY(x, y, cw, ch, 0);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
            if (!GL.has(gl, "glCompressedTexImage2D", 8)) return;

            int[] id = new int[1];
            GL.call(gl, "glGenTextures", Integer.valueOf(1), id, Integer.valueOf(0));
            int etcTex = id[0];
            append("etc1-id=" + etcTex);
            GL.call(gl, "glBindTexture", Integer.valueOf(GL.GL_TEXTURE_2D), Integer.valueOf(etcTex));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_MAG_FILTER), Integer.valueOf(GL.GL_NEAREST));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_MIN_FILTER), Integer.valueOf(GL.GL_NEAREST));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_S), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_T), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
            ByteBuffer src = GL.makeEtc1(128, 128);
            GL.call(gl, "glCompressedTexImage2D",
                    Integer.valueOf(GL.GL_TEXTURE_2D), Integer.valueOf(0),
                    Integer.valueOf(GL.GL_ETC1_RGB8_OES), Integer.valueOf(128),
                    Integer.valueOf(128), Integer.valueOf(0),
                    Integer.valueOf(src.capacity()), src);
            err("etc1-upload");
            GL.call(gl, "glEnable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1), Float.valueOf(1), Float.valueOf(1));
            beginV();
            quadXY(x + 6, y + 6, cw - 12, ch - 12, 0);
            quadUV(0, 0, 1, 1);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, true, false);
        }

        private void cell8AlphaTest() {
            int x = 3 * cw, y = ch;
            bind(tex[0]);
            GL.call(gl, "glEnable", Integer.valueOf(GL.GL_ALPHA_TEST));
            GL.call(gl, "glAlphaFunc", Integer.valueOf(GL.GL_GREATER), Float.valueOf(0.5f));
            // 4 quadrants at alpha 1.0 / 0.75 / 0.25 / 0.0 over a white background
            float[] a = { 1.0f, 0.75f, 0.25f, 0.0f };
            for (int i = 0; i < 4; i++) {
                int qx = x + (i % 2) * (cw / 2), qy = y + (i / 2) * (ch / 2);
                // white background, untextured (original relied on stale texcoords)
                GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
                GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1), Float.valueOf(1), Float.valueOf(1));
                beginV();
                quadXY(qx, qy, cw / 2, ch / 2, 0);
                drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
                // red overlay, checker UVs, per-quadrant alpha
                GL.call(gl, "glEnable", Integer.valueOf(GL.GL_TEXTURE_2D));
                GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(0), Float.valueOf(0), Float.valueOf(a[i]));
                beginV();
                quadXY(qx, qy, cw / 2, ch / 2, 0);
                quadUV(0, 0, 1, 1);
                drawArrays(GL.GL_TRIANGLE_STRIP, 4, true, false);
            }
            err("alpha-test");
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_ALPHA_TEST));
        }

        private void cell9Blend() {
            // tex[0] is uploaded CLAMP_TO_EDGE, so the old UV 0..2 smeared the
            // edge texels: wide bars plus a solid block built from the corner
            // texel (makeChecker's corner is the GREEN marker; 50 % of
            // (0,153,255) over it is (0,204,128) - the "teal block" of the last
            // verdict pass).  That is spec CLAMP behaviour, not a driver bug and
            // not overdraw.  REPEAT here keeps the pattern a predictable 2x2
            // tiling, and the blend quad now covers only the LEFT half so the
            // blended and unblended checker are both judgeable in one cell.
            bind(tex[0]);
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_S), Integer.valueOf(GL.GL_REPEAT));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_T), Integer.valueOf(GL.GL_REPEAT));
            quadTex(0, 2, 0, 0, 2, 2);
            GL.call(gl, "glEnable", Integer.valueOf(GL.GL_BLEND));
            GL.call(gl, "glBlendFunc", Integer.valueOf(GL.GL_SRC_ALPHA),
                    Integer.valueOf(GL.GL_ONE_MINUS_SRC_ALPHA));
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(0), Float.valueOf(0.6f),
                    Float.valueOf(1), Float.valueOf(0.5f));
            beginV();
            quadXY(0, 2 * ch, cw / 2, ch, 0);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
            err("blend");
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_BLEND));
            // put tex[0] back to its uploaded CLAMP state for the cells after us
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_S), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_T), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
        }

        private void cellAMulti() {
            int x = cw, y = 2 * ch;
            boolean units = GL.has(gl, "glActiveTexture", 1);
            append("multitexture-binding=" + (units ? "yes" : "no"));
            if (!units) {
                GL.text(gl, "NA", x + 8, y + 30, 3);
                return;
            }
            // NovaGL emits ONE texcoord set to every sampler and deliberately
            // DROPS a unit that has its own client texcoord array
            // (vendor/nova-src/utils.c:1787 - "vertex shaders emit one texcoord
            // for every sampler").  A per-unit UV gradient therefore cannot be
            // judged here, and an earlier version of this cell that tried it
            // (UV 0..2 on a CLAMP checker + unit 1 sampling one constant texel)
            // produced the "stretched checker / black third / flat blue" that
            // the first verdict pass mis-read as a gather bug.
            //
            // The honest test: unit 1 reads only the texel at UV (0,0), so give
            // it a SOLID colour and check that MODULATE tints unit 0's checker.
            // Two bands bind two different solids - that proves per-unit binding
            // and the MODULATE maths, not just "something got drawn".
            //   upper half: checker x magenta  -> magenta/black checker
            //   lower half: checker x green    -> green/black checker
            GL.call(gl, "glActiveTexture", Integer.valueOf(GL.GL_TEXTURE1));
            bind(tex[5]);
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_S), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_T), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
            // GL10 has no glTexEnvi - glTexEnvx(int,int,int) is the ES1 spelling
            GL.call(gl, "glTexEnvx", Integer.valueOf(GL.GL_TEXTURE_ENV),
                    Integer.valueOf(GL.GL_TEXTURE_ENV_MODE), Integer.valueOf(GL.GL_MODULATE));

            GL.call(gl, "glActiveTexture", Integer.valueOf(GL.GL_TEXTURE0));
            bind(tex[0]);
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_S), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_T), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
            GL.call(gl, "glTexEnvx", Integer.valueOf(GL.GL_TEXTURE_ENV),
                    Integer.valueOf(GL.GL_TEXTURE_ENV_MODE), Integer.valueOf(GL.GL_MODULATE));

            beginV();
            quadXY(x, y, cw, ch / 2, 0);
            quadUV(0, 0, 1, 1);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, true, false);

            GL.call(gl, "glActiveTexture", Integer.valueOf(GL.GL_TEXTURE1));
            bind(tex[6]);
            beginV();
            quadXY(x, y + ch / 2, cw, ch / 2, 0);
            quadUV(0, 0, 1, 1);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, true, false);
            err("multitexture");

            // cleanup: unit 1 off, back to MODULATE, unit 0 active again
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glTexEnvx", Integer.valueOf(GL.GL_TEXTURE_ENV),
                    Integer.valueOf(GL.GL_TEXTURE_ENV_MODE), Integer.valueOf(GL.GL_MODULATE));
            GL.call(gl, "glBindTexture", Integer.valueOf(GL.GL_TEXTURE_2D), Integer.valueOf(0));
            GL.call(gl, "glActiveTexture", Integer.valueOf(GL.GL_TEXTURE0));
            GL.call(gl, "glEnable", Integer.valueOf(GL.GL_TEXTURE_2D));
        }
        private void cellBDepth() {
            int x = 2 * cw, y = 2 * ch;
            GL.call(gl, "glEnable", Integer.valueOf(GL.GL_DEPTH_TEST));
            GL.call(gl, "glDepthFunc", Integer.valueOf(0x0201));   // GL_LESS
            GL.call(gl, "glClear", Integer.valueOf(GL.GL_DEPTH_BUFFER_BIT));
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
            // far: blue full-cell quad at z=0.5
            GL.call(gl, "glColor4f", Float.valueOf(0), Float.valueOf(0), Float.valueOf(1), Float.valueOf(1));
            beginV();
            quadXY(x, y, cw, ch, 0.5f);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
            // near: red triangle at z=0.0, drawn second
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(0), Float.valueOf(0), Float.valueOf(1));
            beginV();
            v3(x + cw / 2, y + 6, 0);
            v3(x + cw - 6, y + ch - 6, 0);
            v3(x + 6, y + ch - 6, 0);
            drawArrays(GL.GL_TRIANGLES, 3, false, false);
            err("depth");
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_DEPTH_TEST));
        }

        private void cellCMask() {
            int x = 3 * cw, y = 2 * ch;
            int half = ch / 2;
            // Two bands, one question each.  The old cell drew both passes WHITE
            // with the scissored pass LAST, so "all white" (what was measured)
            // could mean either feature was ignored - it could not distinguish
            // glColorMask from glScissor.  Now each band uses a colour the other
            // pass cannot produce:
            //   top band   SCISSOR: white, then RED clipped to the left half
            //              -> left red / right white = pass; all red = ignored
            //   bottom band MASK:   white, then RED with only green writable
            //              -> magenta (255,0,255) = pass; red = mask ignored
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1),
                    Float.valueOf(1), Float.valueOf(1));
            beginV();
            quadXY(x, y, cw, half, 0);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
            GL.call(gl, "glEnable", Integer.valueOf(GL.GL_SCISSOR_TEST));
            GL.call(gl, "glScissor", Integer.valueOf(x), Integer.valueOf(h - y - half),
                    Integer.valueOf(cw / 2), Integer.valueOf(half));
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(0),
                    Float.valueOf(0), Float.valueOf(1));
            beginV();
            quadXY(x, y, cw, half, 0);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_SCISSOR_TEST));

            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1),
                    Float.valueOf(1), Float.valueOf(1));
            beginV();
            quadXY(x, y + half, cw, ch - half, 0);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
            GL.call(gl, "glColorMask", Boolean.FALSE, Boolean.TRUE,
                    Boolean.FALSE, Boolean.FALSE);
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(0),
                    Float.valueOf(0), Float.valueOf(1));
            beginV();
            quadXY(x, y + half, cw, ch - half, 0);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
            GL.call(gl, "glColorMask", Boolean.TRUE, Boolean.TRUE,
                    Boolean.TRUE, Boolean.TRUE);
            err("mask");
        }

        /**
         * Cells D/E (row 3): PVRTC1 64x64, 4bpp (0x8C00) and 2bpp (0x8C01),
         * same judging scheme as cell 7 (grey background FIRST, textured quad
         * INSET by 6 px so the grey ring survives): thirds + white top quarter
         * + corner markers decode to visible blocks -> PASS; solid grey -> the
         * textured quad never drew; black + grey ring -> upload/decode failed.
         * NEAREST + CLAMP_TO_EDGE, one glCompressedTexImage2D per cell.
         */
        private void cellPvrtc(boolean twoBpp) {
            String tag = twoBpp ? "pvrtc2" : "pvrtc4";
            int x = twoBpp ? cw : 0, y = 3 * ch;
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(0.2f), Float.valueOf(0.2f),
                    Float.valueOf(0.2f), Float.valueOf(1));
            beginV();
            quadXY(x, y, cw, ch, 0);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
            if (!GL.has(gl, "glCompressedTexImage2D", 8)) {
                append(tag + "=missing");
                return;
            }

            int[] id = new int[1];
            GL.call(gl, "glGenTextures", Integer.valueOf(1), id, Integer.valueOf(0));
            GL.call(gl, "glBindTexture", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(id[0]));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_MAG_FILTER), Integer.valueOf(GL.GL_NEAREST));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_MIN_FILTER), Integer.valueOf(GL.GL_NEAREST));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_S), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_T), Integer.valueOf(GL.GL_CLAMP_TO_EDGE));
            ByteBuffer src = GL.makePvr(64, 64, twoBpp);
            GL.call(gl, "glCompressedTexImage2D",
                    Integer.valueOf(GL.GL_TEXTURE_2D), Integer.valueOf(0),
                    Integer.valueOf(twoBpp ? GL.GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG
                                           : GL.GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG),
                    Integer.valueOf(64), Integer.valueOf(64), Integer.valueOf(0),
                    Integer.valueOf(src.capacity()), src);
            err(tag);
            GL.call(gl, "glEnable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1),
                    Float.valueOf(1), Float.valueOf(1));
            beginV();
            quadXY(x + 6, y + 6, cw - 12, ch - 12, 0);
            quadUV(0, 0, 1, 1);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, true, false);
        }

        // ---- one-time runtime GL binding dump (2026-11-13, g14) ----------
        // Boot 1 (GLTEST2) rendered only the clear colour: the RESULT's
        // "missing" list means GL.call() could not resolve the method on the
        // runtime object.  This dumps gl.getClass().getName() plus its gl*
        // method signatures (capped at 200) into /sdcard/gltest.log BEFORE
        // the cells run, so the next boot shows the actual binding instead of
        // anyone guessing which interface the shim implements.
        private void dumpGlClass(GL10 g) {
            if (dumped) return;
            dumped = true;
            try {
                Class<?> c = g.getClass();
                Method[] ms = c.getMethods();
                StringBuilder sb = new StringBuilder();
                sb.append("glclass ").append(c.getName()).append('\n');
                int n = 0;
                for (Method m : ms) {
                    if (!m.getName().startsWith("gl")) continue;
                    if (n >= 200) {
                        sb.append("...truncated at 200 gl methods\n");
                        break;
                    }
                    n++;
                    sb.append(m.getName()).append('(');
                    Class<?>[] p = m.getParameterTypes();
                    for (int i = 0; i < p.length; i++) {
                        if (i > 0) sb.append(',');
                        sb.append(p[i].getSimpleName());
                    }
                    sb.append(")\n");
                }
                // targeted existence check (name + arity) for every method the
                // RESULT summary reports as "missing"
                String[] targets = { "glVertex2f:2", "glTexCoord2f:2",
                        "glVertex3f:2", "glBegin:1", "glEnd:0",
                        "glGenTextures:2", "glGenTextures:3",
                        "glLoadIdentity:0", "glGetError:0", "glFinish:0",
                        "glVertexPointer:4", "glTexCoordPointer:4", "glColorPointer:4",
                        "glDrawArrays:3", "glEnableClientState:1", "glDisableClientState:1",
                        "glTexEnvx:3", "glOrthof:6", "glReadPixels:7",
                        "glClientActiveTexture:1", "glActiveTexture:1" };
                StringBuilder one = new StringBuilder("probe: find");
                for (String t : targets) {
                    String[] pa = t.split(":");
                    String nm = pa[0];
                    int ar = Integer.parseInt(pa[1]);
                    String found = "ABSENT";
                    for (Method m : ms) {
                        if (m.getName().equals(nm)
                                && m.getParameterTypes().length == ar) {
                            StringBuilder q = new StringBuilder();
                            Class<?>[] p = m.getParameterTypes();
                            for (int i = 0; i < p.length; i++) {
                                if (i > 0) q.append(',');
                                q.append(p[i].getSimpleName());
                            }
                            found = "EXISTS(" + q + ")";
                            break;
                        }
                    }
                    sb.append("find ").append(t).append(' ')
                            .append(found).append('\n');
                    one.append(' ').append(t).append('=').append(found);
                }
                Log.i(TAG, "probe: glclass " + c.getName()
                        + " glmethods=" + n);
                Log.i(TAG, one.toString());
                cardWrite(sb.toString());
            } catch (Throwable t) {
                Log.i(TAG, "probe: glclass dump failed :: " + t);
            }
        }

        // ---- helpers -----------------------------------------------------
        // The report path is not guaranteed on hardware: /sdcard is a symlink to
        // the FAT card in this port, and a boot that never reaches the first draw
        // writes nothing at all.  Try the likely paths and log which one worked,
        // so "no gltest.log" can be told apart from "never drew".
        private static final String[] LOGPATHS = {
                "/sdcard/gltest.log", "/mnt/sdcard/gltest.log", "/data/gltest.log" };
        private static String logPath = null;

        // Package-private on purpose: GLTest.trace() calls this from the
        // enclosing class, and javac compiles a call to a *private* member of a
        // nested class into an `access$` bridge.  The 2026-11-14 13:10 hardware
        // boot then never installed the app at all: dexopt SIGSEGV'd on
        // '/system/app/GLTEST.apk' (installd: status=0x000b -> signal 11), the
        // only build whose dex contains an access$ method.
        static void cardWrite(String s) {
            byte[] b = s.getBytes();
            if (logPath != null) {
                try {
                    FileOutputStream f = new FileOutputStream(logPath, true);
                    f.write(b);
                    f.close();
                    return;
                } catch (Throwable t) {
                    Log.w(TAG, "append " + logPath + " failed: " + t);
                    logPath = null;
                }
            }
            for (int i = 0; i < LOGPATHS.length; i++) {
                try {
                    FileOutputStream f = new FileOutputStream(LOGPATHS[i], true);
                    f.write(b);
                    f.close();
                    logPath = LOGPATHS[i];
                    Log.i(TAG, "log file -> " + logPath);
                    return;
                } catch (Throwable t) {
                    // try the next path
                }
            }
            Log.w(TAG, "no writable log path (tried " + LOGPATHS.length + ")");
        }
        private String str(int name) {
            Object o = GL.call(gl, "glGetString", Integer.valueOf(name));
            return o == null ? "<null>" : o.toString();
        }

        private void append(String kv) {
            report.append(kv).append(' ');
        }

        private void upload(int id, int filter, int wrap, ByteBuffer data, int tw, int th) {
            GL.call(gl, "glBindTexture", Integer.valueOf(GL.GL_TEXTURE_2D), Integer.valueOf(id));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_MAG_FILTER), Integer.valueOf(filter));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_MIN_FILTER), Integer.valueOf(filter));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_S), Integer.valueOf(wrap));
            GL.call(gl, "glTexParameteri", Integer.valueOf(GL.GL_TEXTURE_2D),
                    Integer.valueOf(GL.GL_TEXTURE_WRAP_T), Integer.valueOf(wrap));
            GL.call(gl, "glTexImage2D",
                    Integer.valueOf(GL.GL_TEXTURE_2D), Integer.valueOf(0),
                    Integer.valueOf(GL.GL_RGBA), Integer.valueOf(tw), Integer.valueOf(th),
                    Integer.valueOf(0), Integer.valueOf(GL.GL_RGBA),
                    Integer.valueOf(GL.GL_UNSIGNED_BYTE), data);
            err("upload-" + id);
        }

        private void bind(int id) {
            GL.call(gl, "glBindTexture", Integer.valueOf(GL.GL_TEXTURE_2D), Integer.valueOf(id));
            GL.call(gl, "glEnable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1), Float.valueOf(1), Float.valueOf(1));
        }

        /** Solid cell quad; col/row index. */
        private void quadCol(int col, int row, float r, float g, float b) {
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(r), Float.valueOf(g), Float.valueOf(b), Float.valueOf(1));
            beginV();
            quadXY(col * cw, row * ch, cw, ch, 0);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
        }

        /** Textured cell quad with explicit UV range. */
        private void quadTex(int col, int row, float u0, float v0, float u1, float v1) {
            GL.call(gl, "glEnable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1), Float.valueOf(1), Float.valueOf(1));
            beginV();
            quadXY(col * cw, row * ch, cw, ch, 0);
            quadUV(u0, v0, u1, v1);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, true, false);
        }

        private void label(String s, int col, int row) {
            int x = col * cw + 4, y = row * ch + 4;
            // dark tag box so the digit stays readable on any cell content
            GL.call(gl, "glDisable", Integer.valueOf(GL.GL_TEXTURE_2D));
            GL.call(gl, "glColor4f", Float.valueOf(0), Float.valueOf(0), Float.valueOf(0),
                    Float.valueOf(0.7f));
            beginV();
            quadXY(x - 2, y - 2, 22, 20, 0);
            drawArrays(GL.GL_TRIANGLE_STRIP, 4, false, false);
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1), Float.valueOf(0), Float.valueOf(1));
            GL.text(gl, s, x, y, 3);
            GL.call(gl, "glColor4f", Float.valueOf(1), Float.valueOf(1), Float.valueOf(1), Float.valueOf(1));
        }

        private void clearError(String where) {
            int e = num(GL.call(gl, "glGetError"));
            if (e != 0) append("err@" + where + "=0x" + Integer.toHexString(e));
        }

        private void err(String where) {
            int e = num(GL.call(gl, "glGetError"));
            append(where + (e == 0 ? "=ok" : "=0x" + Integer.toHexString(e)));
        }

        /**
         * Read back a few known pixels.  A driver whose glReadPixels is broken
         * (the shim currently returns black when nothing owns the display) makes
         * this say so instead of pretending the card failed.
         */
        private void selfCheck() {
            // glReadPixels is window y-up while the card draws y-down, so the
            // centre of cell 1 in draw coords (cw/2, ch/2) is (cw/2, h-ch/2) in
            // read-back coords.  The old (cw/2, ch/2) read a row near the
            // BOTTOM of the surface, which is why g15 reported
            // readback=(254,254,254) p1=FAIL(want red) with cell 1 solid red.
            int[] px = readPixel(cw / 2, h - ch / 2);       // cell 1: red bar
            append("readback=" + fmt(px));
            if (px == null) {
                append("readback=unavailable");
            } else if (px[0] > 180 && px[1] < 80 && px[2] < 80) {
                append("p1=PASS");
            } else if (px[0] == 0 && px[1] == 0 && px[2] == 0) {
                append("p1=BLACK(readback-unreliable)");
            } else {
                append("p1=FAIL(want red)");
            }

            String line = "RESULT " + report + " " + GL.errorSummary();
            Log.i(TAG, line);
            cardWrite(line + "\n");
        }

        private int[] readPixel(int x, int y) {
            ByteBuffer b = ByteBuffer.allocateDirect(4);
            try {
                GL.call(gl, "glReadPixels", Integer.valueOf(x), Integer.valueOf(y),
                        Integer.valueOf(1), Integer.valueOf(1),
                        Integer.valueOf(GL.GL_RGBA), Integer.valueOf(GL.GL_UNSIGNED_BYTE), b);
            } catch (Throwable t) {
                return null;
            }
            int e = num(GL.call(gl, "glGetError"));
            if (e != 0) return null;
            b.position(0);
            int[] out = new int[3];
            out[0] = b.get(0) & 0xFF;
            out[1] = b.get(1) & 0xFF;
            out[2] = b.get(2) & 0xFF;
            return out;
        }

        private static int num(Object o) {
            return o instanceof Integer ? ((Integer) o).intValue() : 0;
        }

        private static String fmt(int[] p) {
            return p == null ? "null" : "(" + p[0] + "," + p[1] + "," + p[2] + ")";
        }
    }
}
