#!/bin/bash
# Build the Android EGL+GLES vendor library for Cyano3DS (bionic ABI).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT="$ROOT/out"
ANDLIBS="${ANDLIBS:-/tmp/andlibs}"
CROSS="${CROSS_COMPILE:-arm-linux-gnueabi-}"
CC="${CROSS}gcc"

CFLAGS=(-O2 -g -fPIC -march=armv6k -mtune=mpcore -mfloat-abi=softfp -mfpu=vfp
        -std=gnu11 -fno-strict-aliasing -fno-common -fno-stack-protector
        -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -D_GNU_SOURCE \
        -D_TIME_BITS=32 -D_FILE_OFFSET_BITS=32
        -I"$ROOT/include" -I"$ROOT/shim" -I"$ROOT/vendor/citro3d"
        -I"$ROOT/vendor/nova-include" -I"$ROOT/vendor/nova-src" -I"$ROOT/out/generated"
        -include stddef.h -include 3ds.h
        -DNOVAGL_ANDROID=1 -DNOVA_SCREEN_W=320 -DNOVA_SCREEN_H=240
        -DNOVAGL_NO_SPLASHSCREEN=1 -DNOVAGL_FRAME_BUFFERS=1 -DNOVAGL_APP_SURFACE=0)

# Optional knobs (no effect on the default build):
#   DIAG=1          compile the per-draw state log (NOVAGL_DRAW_DIAG).  It writes
#                   "DR ..." lines into the texture log - bound texture per unit,
#                   texenv modes, blend/depth/alpha, colour-mask bits.
#   TEXLOG_PATH=P   texture-log destination (default: AB's app files dir).  Use
#                   /sdcard/nova-tex.log for apps that cannot write AB's dir.
#   OUT_SO=P        output path (default out/libGLES_pica.so)
[ -n "${DIAG:-}" ] && CFLAGS+=(-DNOVAGL_DRAW_DIAG=1)
[ -n "${TEXLOG_PATH:-}" ] && CFLAGS+=("-DNOVA_TEXLOG_PATH=\"$TEXLOG_PATH\"")
OUT_SO="${OUT_SO:-$OUT/libGLES_pica.so}"

mkdir -p "$OUT/andobj"
OBJ=()
for f in "$ROOT"/shim/shim.c "$ROOT"/shim/gpu.c "$ROOT"/shim/shbin.c \
         "$ROOT"/shim/shaderProgram.c "$ROOT"/shim/nova_stubs.c "$ROOT"/shim/pvrtc.c \
         "$HERE"/egl_pica.c "$HERE"/android_compat.c \
         "$ROOT"/vendor/citro3d/*.c "$ROOT"/vendor/citro3d/maths/*.c \
         "$ROOT"/vendor/nova-src/*.c; do
    case "$f" in *nova_glfw.c|*nova-src/egl.c|*citro3d/tex3ds.c) continue;; esac
    b="$(echo "${f#"$ROOT/"}" | tr '/' '_' | sed 's/\.c$/.o/')"
    "$CC" "${CFLAGS[@]}" -c "$f" -o "$OUT/andobj/$b"
    OBJ+=("$OUT/andobj/$b")
done

"$CC" -shared -o "$OUT_SO" "${OBJ[@]}" \
    -Wl,-Bsymbolic-functions \
    -L"$ANDLIBS" -Wl,-rpath-link,"$ANDLIBS" -Wl,--hash-style=sysv \
    -Wl,-z,max-page-size=4096 -Wl,--build-id=none -lc -lm -ldl -landroid -llog -lgcc
echo "built $OUT_SO"
