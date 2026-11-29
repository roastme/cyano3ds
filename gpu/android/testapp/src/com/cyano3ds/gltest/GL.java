package com.cyano3ds.gltest;

import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.util.HashMap;

/**
 * GLES1 helpers.
 *
 * Every GL call is made reflectively on the concrete GL10 implementation.  Two
 * reasons: (1) the app is compiled against hand-written stubs (no android.jar on
 * this host), so a stub interface with the full GLES1 method set would be a
 * second source of truth that can silently disagree with the device; (2) the
 * methods this test needs beyond GLES1.0 (glCompressedTexImage2D, glActiveTexture,
 * glMultiTexCoord4x) live on extension interfaces whose exact spelling differs
 * between API levels — reflection finds them or reports them missing, which is
 * itself a useful diagnostic line in logcat.
 */
final class GL {

    // ---- enums ------------------------------------------------------------
    static final int GL_TEXTURE_2D        = 0x0DE1;
    static final int GL_TRIANGLES         = 0x0004;
    static final int GL_TRIANGLE_STRIP    = 0x0005;
    static final int GL_QUADS             = 0x0007;
    static final int GL_VERTEX_ARRAY         = 0x8074;
    static final int GL_COLOR_ARRAY          = 0x8076;
    static final int GL_TEXTURE_COORD_ARRAY  = 0x8078;
    static final int GL_FLOAT             = 0x1406;
    static final int GL_UNSIGNED_BYTE     = 0x1401;
    static final int GL_UNSIGNED_SHORT    = 0x1403;
    static final int GL_RGBA              = 0x1908;
    static final int GL_RGB               = 0x1907;
    static final int GL_TEXTURE_MIN_FILTER = 0x2801;
    static final int GL_TEXTURE_MAG_FILTER = 0x2800;
    static final int GL_TEXTURE_WRAP_S    = 0x2802;
    static final int GL_TEXTURE_WRAP_T    = 0x2803;
    static final int GL_NEAREST           = 0x2600;
    static final int GL_LINEAR            = 0x2601;
    static final int GL_REPEAT            = 0x2901;
    static final int GL_CLAMP_TO_EDGE     = 0x812F;
    static final int GL_MODULATE          = 0x2100;
    static final int GL_REPLACE           = 0x1E01;
    static final int GL_ADD               = 0x0104;
    static final int GL_COMBINE           = 0x8570;
    static final int GL_COMBINE_RGB       = 0x8571;
    static final int GL_COMBINE_ALPHA     = 0x8572;
    static final int GL_INTERPOLATE       = 0x8575;
    static final int GL_SRC0_RGB          = 0x8580;
    static final int GL_SRC1_RGB          = 0x8581;
    static final int GL_SRC2_RGB          = 0x8582;
    static final int GL_TEXTURE           = 0x1702;
    static final int GL_TEXTURE_ENV       = 0x2300;
    static final int GL_TEXTURE_ENV_MODE  = 0x2200;
    static final int GL_TEXTURE0          = 0x84C0;
    static final int GL_TEXTURE1          = 0x84C1;
    static final int GL_ALPHA_TEST        = 0x0BC0;
    static final int GL_BLEND             = 0x0BE2;
    static final int GL_DEPTH_TEST        = 0x0B71;
    static final int GL_SCISSOR_TEST      = 0x0C11;
    static final int GL_SRC_ALPHA         = 0x0302;
    static final int GL_ONE_MINUS_SRC_ALPHA = 0x0303;
    static final int GL_ONE               = 1;
    static final int GL_GREATER           = 0x0204;
    static final int GL_PROJECTION        = 0x1701;
    static final int GL_MODELVIEW         = 0x1700;
    static final int GL_COLOR_BUFFER_BIT  = 0x00004000;
    static final int GL_DEPTH_BUFFER_BIT  = 0x00000100;
    static final int GL_NO_ERROR          = 0;
    static final int GL_VENDOR            = 0x1F00;
    static final int GL_RENDERER          = 0x1F01;
    static final int GL_VERSION           = 0x1F02;
    static final int GL_EXTENSIONS        = 0x1F03;
    static final int GL_ETC1_RGB8_OES     = 0x8D64;
    static final int GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG = 0x8C00;
    static final int GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG = 0x8C01;
    static final int GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG = 0x8C02;

    // ---- reflective invoker ----------------------------------------------
    private static final HashMap<String, Method> cache = new HashMap<String, Method>();
    private static final HashMap<String, Integer> errors = new HashMap<String, Integer>();

    static boolean has(Object gl, String name, int arity) {
        return find(gl, name, arity, null) != null;
    }

    static Object call(Object gl, String name, Object... a) {
        Method m = find(gl, name, a.length, a);
        if (m == null) {
            bump(name + " missing");
            return null;
        }
        try {
            return m.invoke(gl, a);
        } catch (Throwable t) {
            bump(name + ": " + t.getClass().getSimpleName());
            return null;
        }
    }

    static void bump(String what) {
        Integer n = errors.get(what);
        errors.put(what, Integer.valueOf(n == null ? 1 : n.intValue() + 1));
    }

    static String errorSummary() {
        if (errors.isEmpty()) return "no reflective-call failures";
        StringBuilder sb = new StringBuilder();
        for (String k : errors.keySet())
            sb.append(k).append(" x").append(errors.get(k)).append("; ");
        return sb.toString();
    }

    private static Method find(Object gl, String name, int arity, Object[] args) {
        String key = name + "/" + arity;
        Method m = cache.get(key);
        if (m != null) return m;
        Method[] all = gl.getClass().getMethods();
        Method best = null;
        int bestScore = -1;
        for (int i = 0; i < all.length; i++) {
            Method c = all[i];
            if (!c.getName().equals(name)) continue;
            Class[] p = c.getParameterTypes();
            if (p.length != arity) continue;
            // zero-arity (glGetError/glFinish/glLoadIdentity): no args to score,
            // name+arity match is exact -> 1.  score() returns 0 for p.length==0
            // which failed the old `> 0` test, making every no-arg call "missing".
            int score = (args == null || args.length == 0) ? 1 : score(p, args);
            if (score > bestScore) { bestScore = score; best = c; }
        }
        if (best != null && bestScore >= 0) cache.put(key, best);
        return bestScore >= 0 ? best : null;
    }

    private static int score(Class[] p, Object[] a) {
        int s = 0;
        for (int i = 0; i < p.length; i++) {
            Object o = a[i];
            Class t = p[i];
            if (o == null) { if (t.isPrimitive()) return -1; continue; }
            Class at = o.getClass();
            if (t.isPrimitive()) {
                char k = t.getName().charAt(0);
                boolean ok = (k == 'i' && at == Integer.class)
                          || (k == 'f' && at == Float.class)
                          || (k == 'b' && at == Boolean.class)
                          || (k == 's' && at == Short.class)
                          || (k == 'l' && at == Long.class);
                if (!ok) return -1;
                s += 2;
            } else if (t.isAssignableFrom(at)) {
                s += 1;
            } else {
                return -1;
            }
        }
        return s;
    }

    // ---- texture helpers -------------------------------------------------
    static ByteBuffer rgba(int w, int h) {
        return ByteBuffer.allocateDirect(w * h * 4);
    }

    /** 64x64 RGBA checkerboard, 8px cells, with an identifying corner pixel set. */
    static ByteBuffer makeChecker(int size, int cell) {
        ByteBuffer b = rgba(size, size);
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                int v = (((x / cell) + (y / cell)) & 1) == 0 ? 255 : 24;
                int r = v, g = v, bl = v, al = 255;
                // bottom-left marker (t=0 row): red square, so a vertical flip shows
                if (x < cell && y < cell) { r = 255; g = 0; bl = 0; }
                // top-right marker: green square
                if (x >= size - cell && y >= size - cell) { r = 0; g = 255; bl = 0; }
                // one blue column at x == size/2 reveals horizontal mirroring
                if (x == size / 2) { r = 0; g = 0; bl = 255; }
                b.put((byte) r).put((byte) g).put((byte) bl).put((byte) al);
            }
        }
        b.position(0);
        return b;
    }

    /** Solid RGBA texture: the unit-1 probe for cell A. */
    static ByteBuffer makeSolid(int size, int r, int g, int b) {
        ByteBuffer buf = rgba(size, size);
        for (int i = 0; i < size * size; i++)
            buf.put((byte) r).put((byte) g).put((byte) b).put((byte) 255);
        buf.position(0);
        return buf;
    }

    /** Vertical RGB gradient, used as the second texture unit. */
    static ByteBuffer makeGradient(int w, int h) {
        ByteBuffer b = rgba(w, h);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                int r = (x * 255) / (w - 1);
                int g = (y * 255) / (h - 1);
                int bl = 255 - r;
                b.put((byte) r).put((byte) g).put((byte) bl).put((byte) 255);
            }
        }
        b.position(0);
        return b;
    }

    /**
     * Non-power-of-two target with unambiguous corner colours plus centre cross,
     * so PoT padding, stride, tiling and flip/rotation errors are all visible.
     */
    static ByteBuffer makeCorners(int w, int h) {
        ByteBuffer b = rgba(w, h);
        int m = 24;                       // marker size
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                int r = 40, g = 40, bl = 40, a = 255;
                int cx = x < m ? 0 : x >= w - m ? 1 : -1;
                int cy = y < m ? 0 : y >= h - m ? 1 : -1;
                if (cx >= 0 && cy >= 0) {           // 4 corners
                    r = cx == 0 ? 255 : 0;
                    g = cy == 0 ? 255 : 0;
                    bl = 0;
                } else if (Math.abs(y - h / 2) < 2) {   // horizontal cyan band
                    r = 0; g = 255; bl = 255;
                } else if (Math.abs(x - w / 2) < 2) {   // vertical magenta band
                    r = 255; g = 0; bl = 255;
                } else if (((x / 32) + (y / 32)) % 2 == 0) {
                    r = 90; g = 90; bl = 90;        // 32px grid so PoT padding is obvious
                }
                b.put((byte) r).put((byte) g).put((byte) bl).put((byte) a);
            }
        }
        b.position(0);
        return b;
    }

    /**
     * Synthesised ETC1 image: every 4x4 block is uniform, coloured from a 4-colour
     * macro pattern.  Encoding is "individual mode, table 0, index 0", which is
     * base*17 + 2 — exact shades do not matter, block *placement* does: if the
     * driver's block order is wrong the picture becomes a mosaic / misplaced rows.
     */
    static ByteBuffer makeEtc1(int w, int h) {
        int bw = w / 4, bh = h / 4;
        ByteBuffer b = ByteBuffer.allocateDirect(bw * bh * 8);
        int[] pal = { 0xFFF, 0x0F0, 0x00F, 0x888 };   // 12-bit individual-mode colours
        for (int by = 0; by < bh; by++) {
            for (int bx = 0; bx < bw; bx++) {
                int c = pal[(bx / 4 + by / 4) & 3];
                int r = (c >> 8) & 0xF, g = (c >> 4) & 0xF, bl = c & 0xF;
                int hi = (r << 28) | (r << 24) | (g << 20) | (g << 16) | (bl << 12) | (bl << 8);
                // An ETC1 block is a 64-bit word whose LOW 32 bits are the
                // per-texel modulation indices and whose HIGH 32 bits are the
                // base-colour header (R1R2 in the top byte, then G1G2, B1B2,
                // table1/table2/diff/flip in the bottom byte).  On a
                // little-endian machine that is: 4 index bytes FIRST, header
                // SECOND.  Writing the header first (what this method used to
                // do) makes every decoder read "individual mode, colour 0" and
                // the whole texture samples black - that was the entire
                // "ETC1 decode is broken" finding for cell 7 (reproduced and
                // fixed in test/etctest.c case 1: header-first = black,
                // header-second = correct R/G/B/white pattern).
                b.put((byte) 0).put((byte) 0).put((byte) 0).put((byte) 0); // indices
                b.put((byte) hi).put((byte) (hi >> 8))
                 .put((byte) (hi >> 16)).put((byte) (hi >> 24));          // header
            }
        }
        b.position(0);
        return b;
    }

    // ---- PVRTC1 encoder (port of tmp/pvrtc/enc.py, byte-identical) -------
    // Word layout / twiddle / endpoint packing are copied from the driver's
    // own decoder (shim/pvrtc.c); modulation=0 + mode=0 makes every texel the
    // endpoint-A colour, so solid blocks are exact and only word boundaries
    // blend.  Words are stored in pvrtc_twiddle() (Morton) order, and the
    // pattern is written vertically flipped (screen row r -> file word row
    // words_y-1-r) because the decoder puts file word row words_y-1 at buffer
    // row 0, which GL samples at v=0 = the top of the quad.
    // Verified byte-identical to tmp/pvrtc/enc.py blobs for 64x64 by
    // tmp/pvrj (host javac harness) before shipping.

    private static int pvrTwiddle(int xSize, int ySize, int xPos, int yPos) {
        int minDim = xSize, maxValue = yPos, twiddled = 0;
        int srcBit = 1, dstBit = 1, shift = 0;
        if (ySize < xSize) { minDim = ySize; maxValue = xPos; }
        while (srcBit < minDim) {
            if ((yPos & srcBit) != 0) twiddled |= dstBit;
            if ((xPos & srcBit) != 0) twiddled |= (dstBit << 1);
            srcBit <<= 1; dstBit <<= 2; shift++;
        }
        maxValue >>= shift;
        twiddled |= (maxValue << (2 * shift));
        return twiddled;
    }

    private static int pvrQ5(int v) {
        int q = (v * 31 + 127) / 255;
        return q < 0 ? 0 : (q > 31 ? 31 : q);
    }

    /** Colour of word (wx, wy_screen) - mirrors paint_etc1() at word grain. */
    private static void pvrPatternColor(int w, int h, int wx, int wy,
                                        int wordsX, int wordsY, int ww, int wh,
                                        int[] rgb) {
        int cx = wx * ww + ww / 2;
        int cy = wy * wh + wh / 2;
        int r = 32, g = 32, b = 32;
        if (cx * 3 < w) { r = 200; g = 20; b = 20; }
        else if (cx * 3 < 2 * w) { r = 20; g = 200; b = 20; }
        else { r = 20; g = 20; b = 200; }
        if (cy * 4 < h) { r = 220; g = 220; b = 220; }
        if (wx < 2 && wy < 2) { r = 230; g = 230; b = 30; }
        else if (wx >= wordsX - 2 && wy < 2) { r = 30; g = 230; b = 230; }
        else if (wx < 2 && wy >= wordsY - 2) { r = 230; g = 30; b = 230; }
        else if (wx >= wordsX - 2 && wy >= wordsY - 2) { r = 250; g = 250; b = 250; }
        rgb[0] = r; rgb[1] = g; rgb[2] = b;
    }

    /**
     * PVRTC1 blob for a w*h texture: 4bpp = w*h/2 bytes, 2bpp = w*h/4 bytes.
     * Needs power-of-two dimensions (PVRTC1 requirement).
     */
    static ByteBuffer makePvr(int w, int h, boolean twoBpp) {
        int ww = twoBpp ? 8 : 4;              // word width in texels
        int wh = 4;                           // word height in texels
        int wordsX = w / ww, wordsY = h / wh;
        byte[] buf = new byte[wordsX * wordsY * 8];
        int[] rgb = new int[3];
        for (int wyScreen = 0; wyScreen < wordsY; wyScreen++) {
            for (int wx = 0; wx < wordsX; wx++) {
                int wy = wordsY - 1 - wyScreen;     // stored flipped (see above)
                pvrPatternColor(w, h, wx, wyScreen, wordsX, wordsY, ww, wh, rgb);
                int r5 = pvrQ5(rgb[0]), g5 = pvrQ5(rgb[1]), b5 = pvrQ5(rgb[2]);
                int b4 = b5 >> 1;                   // endpoint A holds blue as 4 bits
                int a16 = 0x8000 | (r5 << 10) | (g5 << 5) | (b4 << 1); // mode bit 0
                int b16 = 0x8000 | (r5 << 10) | (g5 << 5) | b5;
                int colour = (b16 << 16) | a16;
                int off = pvrTwiddle(wordsX, wordsY, wx, wy) * 8;
                // modulation = 0 (LE), colour (LE)
                buf[off] = buf[off + 1] = buf[off + 2] = buf[off + 3] = 0;
                buf[off + 4] = (byte) (colour & 0xff);
                buf[off + 5] = (byte) ((colour >> 8) & 0xff);
                buf[off + 6] = (byte) ((colour >> 16) & 0xff);
                buf[off + 7] = (byte) ((colour >> 24) & 0xff);
            }
        }
        ByteBuffer out = ByteBuffer.allocateDirect(buf.length);
        out.put(buf);
        out.position(0);
        return out;
    }

    // ---- tiny 3x5 font (digits + a few letters) --------------------------
    private static final int[] FONT = {
        // 0: 111 101 101 101 111
        0x7, 0x5, 0x5, 0x5, 0x7,   // 0
        0x2, 0x6, 0x2, 0x2, 0x7,   // 1
        0x7, 0x1, 0x7, 0x4, 0x7,   // 2
        0x7, 0x1, 0x7, 0x1, 0x7,   // 3
        0x5, 0x5, 0x7, 0x1, 0x1,   // 4
        0x7, 0x4, 0x7, 0x1, 0x7,   // 5
        0x7, 0x4, 0x7, 0x5, 0x7,   // 6
        0x7, 0x1, 0x1, 0x1, 0x1,   // 7
        0x7, 0x5, 0x7, 0x5, 0x7,   // 8
        0x7, 0x5, 0x7, 0x1, 0x7,   // 9
        0x7, 0x5, 0x7, 0x5, 0x5,   // A
        0x6, 0x5, 0x6, 0x5, 0x6,   // B
        0x7, 0x4, 0x4, 0x4, 0x7,   // C
        0x6, 0x5, 0x5, 0x5, 0x6,   // D
        0x7, 0x4, 0x7, 0x4, 0x7,   // E
        0x7, 0x4, 0x7, 0x4, 0x4,   // F
    };

    // ---- vertex-array text (replaces immediate mode; GLES 1.1 has no glBegin) --
    // One shared direct buffer: all lit pixel-rects of a string become GL_TRIANGLES
    // (6 vertices / rect, 3 floats / vertex), drawn in a single glDrawArrays.
    private static final FloatBuffer TXT = fbuf(4096 * 3);

    /** Direct float buffer in native byte order (GLImpl JNI reads raw memory). */
    static FloatBuffer fbuf(int floats) {
        return ByteBuffer.allocateDirect(floats * 4)
                .order(ByteOrder.nativeOrder()).asFloatBuffer();
    }

    /** Appends one glyph pixel-rect (two triangles) to TXT; returns advance in px. */
    private static int glyph(char ch, int x, int y, int scale) {
        int idx;
        if (ch >= '0' && ch <= '9') idx = ch - '0';
        else if (ch >= 'A' && ch <= 'F') idx = 10 + (ch - 'A');
        else return 4 * scale;
        for (int row = 0; row < 5; row++) {
            int bits = FONT[idx * 5 + row];
            for (int col = 0; col < 3; col++) {
                if ((bits & (4 >> col)) == 0) continue;
                float px = x + col * scale, py = y + row * scale;
                float qx = px + scale, qy = py + scale;
                // tri 1: TL,TR,BL   tri 2: TR,BR,BL
                TXT.put(px).put(py).put(0);
                TXT.put(qx).put(py).put(0);
                TXT.put(px).put(qy).put(0);
                TXT.put(qx).put(py).put(0);
                TXT.put(qx).put(qy).put(0);
                TXT.put(px).put(qy).put(0);
            }
        }
        return 4 * scale;
    }

    /** Draws a string with the CURRENT color as untextured triangle-list geometry. */
    static void text(Object gl, String s, int x, int y, int scale) {
        call(gl, "glDisable", Integer.valueOf(GL_TEXTURE_2D));
        call(gl, "glDisableClientState", Integer.valueOf(GL_COLOR_ARRAY));
        call(gl, "glDisableClientState", Integer.valueOf(GL_TEXTURE_COORD_ARRAY));
        TXT.position(0);
        int cx = x;
        for (int i = 0; i < s.length(); i++) cx += glyph(s.charAt(i), cx, y, scale);
        int n = TXT.position() / 3;
        if (n == 0) return;
        TXT.position(0);
        call(gl, "glEnableClientState", Integer.valueOf(GL_VERTEX_ARRAY));
        call(gl, "glVertexPointer", Integer.valueOf(3), Integer.valueOf(GL_FLOAT),
                Integer.valueOf(0), TXT);
        call(gl, "glDrawArrays", Integer.valueOf(GL_TRIANGLES), Integer.valueOf(0),
                Integer.valueOf(n));
    }
}
