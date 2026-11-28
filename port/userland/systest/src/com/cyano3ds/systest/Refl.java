package com.cyano3ds.systest;

import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * The escape hatch for members that are newer than API 8 (or whose constant value
 * is not worth betting the app on): looked up by name at runtime, never linked.
 * A missing member returns the caller's default instead of a NoSuchFieldError.
 */
final class Refl {

    static int intConst(String className, String field, int def) {
        try {
            Field f = Class.forName(className).getField(field);
            return f.getInt(null);
        } catch (Throwable t) {
            return def;
        }
    }

    static String strConst(String className, String field, String def) {
        try {
            Field f = Class.forName(className).getField(field);
            Object v = f.get(null);
            return v == null ? def : v.toString();
        } catch (Throwable t) {
            return def;
        }
    }

    static int staticInt(String className, String method, int def) {
        try {
            Method m = Class.forName(className).getMethod(method);
            Object v = m.invoke(null);
            return v instanceof Integer ? ((Integer) v).intValue() : def;
        } catch (Throwable t) {
            return def;
        }
    }

    static int callInt(Object o, String method, int def) {
        try {
            Method m = o.getClass().getMethod(method);
            Object v = m.invoke(o);
            return v instanceof Integer ? ((Integer) v).intValue() : def;
        } catch (Throwable t) {
            return def;
        }
    }

    static Object call(Object o, String method) {
        try {
            Method m = o.getClass().getMethod(method);
            return m.invoke(o);
        } catch (Throwable t) {
            return null;
        }
    }
}
