#!/bin/bash
# build.sh - build libGLES_pica.so (Android EGL 1.4 + GLES1.1, PICA200).
#
# Phase 5 layout (no NovaGL/citro3d trees, no gpu-overnight paths):
#   egl_pica.cpp           EGL entry points (this dir)
#   linux_gles_backend.*   gles1::GpuBackend over citrogx::device (this dir)
#   android_compat.c       bionic/glibc shims (this dir)
#   ../gles1/*.cpp         GLES1.1 frontend (gles1_api/emit/context/tex/tev)
#   ../codecs/pvrtc.c      PVRTC decoder referenced by gles1
#   ../citrogx_linux/device_linux.cpp   /dev/pica device backend
#
# Modes:
#   ./build.sh              ARM cross build (arm-linux-gnueabi-g++),
#                           output out/libGLES_pica.so + ABI audit.
#   ./build.sh --host-check x86_64 syntax/link check (no /dev/pica
#                           needed; the .so loads but EGL stays inert
#                           returning EGL_FALSE), output out/host/.
#
# Env knobs:
#   CROSS_COMPILE           prefix for the cross toolchain (default
#                           arm-linux-gnueabi-)
#   ANDLIBS                 dir with bionic stub libs (-landroid -llog
#                           -lc -lm -ldl) for the ARM link (default
#                           /tmp/andlibs for compat with the old build;
#                           set explicitly in CI).
#   OUT_SO                  output path override (ARM mode)
#   HOST_OUT                host-check output dir override
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
GPU="$(cd "$HERE/.." && pwd)"
ROOT="$(cd "$GPU/../.." && pwd)"
OUT="${OUT:-$GPU/out}"

MODE="arm"
if [ "${1:-}" = "--host-check" ]; then
    MODE="host"
fi

# -fno-rtti/-fno-exceptions are load-bearing: the .so must not leak
# C++ runtime symbols (see the audit below + libGLES_pica.map).
COMMON_CXX=(-O2 -g -fPIC -std=c++20 -fno-rtti -fno-exceptions
            -fno-strict-aliasing -fvisibility=hidden -fno-stack-protector
            -Wall -Wextra -Wno-unused-parameter
            -I"$HERE" -I"$GPU/gles1" -I"$GPU/citrogx/src"
            -I"$GPU/citrogx/include" -I"$GPU/citrogx_linux"
            -I"$ROOT/port/kernel/include/uapi" -pthread)
COMMON_C=(-O2 -g -fPIC -std=gnu11 -fno-strict-aliasing
          -fvisibility=hidden -fno-stack-protector -Wall -Wextra
          -Wno-unused-parameter -pthread)

SOURCES_CXX=(
    "$HERE/egl_pica.cpp"
    "$HERE/linux_gles_backend.cpp"
    "$GPU/gles1/gles1_api.cpp"
    "$GPU/gles1/gles1_emit.cpp"
    "$GPU/gles1/gles1_context.cpp"
    "$GPU/gles1/gles1_tex.cpp"
    "$GPU/gles1/gles1_tev.cpp"
    "$GPU/citrogx_linux/device_linux.cpp"
)
SOURCES_C=(
    "$HERE/android_compat.c"
    "$GPU/codecs/pvrtc.c"
)

audit() {
    local so="$1"
    echo "--- ABI audit: $so"
    # DT_NEEDED must not pull libstdc++/libgcc_s (static hygiene).
    # Host-check links against the system C++ runtime by design
    # (syntax/link proof only); the ARM build uses -nostdlib++ and
    # must stay clean. Enforce only there.
    if [ "$MODE" = "arm" ]; then
        echo "ARM DT_NEEDED:"
        readelf -d "$so" | grep NEEDED || true
        if readelf -d "$so" | grep -E "NEEDED.*(libstdc|libgcc_s|libsupc|libc\.so\.6|libm\.so\.6|libdl\.so\.2|libpthread|ld-linux)"; then
            echo "FAIL: $so depends on glibc or C++ runtime (expected Bionic sonames only)" >&2
            return 1
        fi
        local bad_undef
        bad_undef="$(nm -D --undefined-only "$so" | grep -E '(GLIBC_|__tls_get_addr|time64|_chk($|@)|__isoc23_|__isoc99_|_Z)' || true)"
        if [ -n "$bad_undef" ]; then
            echo "FAIL: $so has Bionic-incompatible undefined symbols:" >&2
            echo "$bad_undef" >&2
            return 1
        fi
    fi
    if [ "$MODE" = "host" ]; then
        echo "note: host-check NEEDED (informational; ARM build forbids these):"
        readelf -d "$so" | grep NEEDED || true
    fi
    # Exported dynamic symbols must be egl*/gl* only (version script
    # + hidden visibility). __cxa*/_Z* would mean a C++ leak.
    # Note: __cxa_atexit/__cxa_finalize (glibc runtime glue) and the
    # weak _ZGTt* transaction clones always appear in dynamic symbol
    # tables; they are not exported definitions. Fail only on DEFINED
    # (T/D/B) C++ symbols, which would be a real leak. __gxx_personality
    # as a definition likewise.
    local leaked
    leaked="$(nm -D --defined-only "$so" | grep -E ' [TDB] (_Z|__cxa|__gxx_personality)' || true)"
    if [ -n "$leaked" ]; then
        echo "FAIL: C++ symbols leaked from $so:" >&2
        echo "$leaked" >&2
        return 1
    fi
    local exported egl_n gl_n
    exported="$(nm -D --defined-only "$so" | awk '$2=="T"||$2=="D"||$2=="B"{print $3}')"
    if grep -vE '^(egl|gl)' <<<"$exported" >/dev/null; then
        echo "FAIL: non-EGL/GL symbols defined/exported from $so:" >&2
        grep -vE '^(egl|gl)' <<<"$exported" >&2
        return 1
    fi
    egl_n="$(grep -c '^egl' <<<"$exported" || true)"
    gl_n="$(grep -c '^gl' <<<"$exported" || true)"
    if [ "$egl_n" -eq 0 ] || [ "$gl_n" -eq 0 ]; then
        echo "FAIL: $so exports egl*=$egl_n gl*=$gl_n (both must be non-zero)" >&2
        return 1
    fi
    echo "audit ok: $egl_n egl* + $gl_n gl* exports, no C++ leak"
}

if [ "$MODE" = "host" ]; then
    HOST_OUT="${HOST_OUT:-$OUT/host}"
    mkdir -p "$HOST_OUT/obj"
    CXX="${CXX:-g++}"
    CC="${CC:-gcc}"
    OBJ=()
    for f in "${SOURCES_CXX[@]}"; do
        b="$(echo "${f#"$GPU/"}" | tr '/' '_' | sed 's/\.cpp$/.o/')"
        echo "CXX(host) $f"
        if [ "$f" = "$GPU/gles1/gles1_api.cpp" ]; then
            # gles1_api.cpp defines the exported gl* entry points
            # without visibility annotations (the version script
            # still localizes everything non-egl/gl), so this TU
            # alone is compiled with default visibility; all other
            # TUs stay hidden.
            "$CXX" "${COMMON_CXX[@]}" -fvisibility=default -c "$f" -o "$HOST_OUT/obj/$b"
        else
            "$CXX" "${COMMON_CXX[@]}" -c "$f" -o "$HOST_OUT/obj/$b"
        fi
        OBJ+=("$HOST_OUT/obj/$b")
    done
    for f in "${SOURCES_C[@]}"; do
        b="$(echo "${f#"$GPU/"}" | tr '/' '_' | sed 's/\.c$/.o/')"
        echo "CC(host) $f"
        "$CC" "${COMMON_C[@]}" -c "$f" -o "$HOST_OUT/obj/$b"
        OBJ+=("$HOST_OUT/obj/$b")
    done
    SO="$HOST_OUT/libGLES_pica.so"
    echo "LINK(host) $SO"
    "$CXX" -shared -o "$SO" "${OBJ[@]}" -pthread \
        -static-libstdc++ -static-libgcc \
        -Wl,--version-script="$HERE/libGLES_pica.map" \
        -Wl,-Bsymbolic-functions -Wl,--hash-style=sysv \
        -Wl,-z,max-page-size=4096 -Wl,--build-id=none -ldl
    audit "$SO"
    echo "built $SO (host-check: load-only, /dev/pica absent => inert)"
    exit 0
fi

# --- ARM cross build -------------------------------------------------
CROSS="${CROSS_COMPILE:-arm-linux-gnueabi-}"
CXX="${CROSS}g++"
CC="${CROSS}gcc"
if ! command -v "$CXX" >/dev/null 2>&1; then
    echo "FAIL: $CXX not found (set CROSS_COMPILE or install the ARM GCC 13 toolchain)" >&2
    exit 1
fi
ANDLIBS="${ANDLIBS:-/tmp/andlibs}"
ARM_FLAGS=(-march=armv6k -mtune=mpcore -mfloat-abi=softfp -mfpu=vfp
           -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
           -D_TIME_BITS=32 -D_FILE_OFFSET_BITS=32)
OUT_SO="${OUT_SO:-$OUT/libGLES_pica.so}"
mkdir -p "$OUT/andobj"
OBJ=()
for f in "${SOURCES_CXX[@]}"; do
    b="$(echo "${f#"$GPU/"}" | tr '/' '_' | sed 's/\.cpp$/.o/')"
    echo "CXX $f"
    if [ "$f" = "$GPU/gles1/gles1_api.cpp" ]; then
        # See the host-check loop: default visibility for the gl*
        # entry-point TU only; the version script localizes the rest.
        "$CXX" "${COMMON_CXX[@]}" "${ARM_FLAGS[@]}" -fvisibility=default -c "$f" -o "$OUT/andobj/$b"
    else
        "$CXX" "${COMMON_CXX[@]}" "${ARM_FLAGS[@]}" -c "$f" -o "$OUT/andobj/$b"
    fi
    OBJ+=("$OUT/andobj/$b")
done
for f in "${SOURCES_C[@]}"; do
    b="$(echo "${f#"$GPU/"}" | tr '/' '_' | sed 's/\.c$/.o/')"
    echo "CC $f"
    "$CC" "${COMMON_C[@]}" "${ARM_FLAGS[@]}" -c "$f" -o "$OUT/andobj/$b"
    OBJ+=("$OUT/andobj/$b")
done

echo "LINK $OUT_SO"
STUB_LINK_FLAGS=()
if [ "${BIONIC_STUB_LINK:-0}" = "1" ]; then
    STUB_LINK_FLAGS=(-Wl,--unresolved-symbols=ignore-in-object-files)
fi
"$CXX" -shared -o "$OUT_SO" "${OBJ[@]}" "${ARM_FLAGS[@]}" \
    -nodefaultlibs \
    -Wl,-Bsymbolic-functions \
    -L"$ANDLIBS" -Wl,-rpath-link,"$ANDLIBS" -Wl,--hash-style=sysv \
    -Wl,--version-script="$HERE/libGLES_pica.map" \
    -Wl,-z,max-page-size=4096 -Wl,--build-id=none \
    "${STUB_LINK_FLAGS[@]}" \
    -Wl,--no-as-needed -lc -lm -ldl -landroid -llog -Wl,--as-needed -lgcc
audit "$OUT_SO"
echo "built $OUT_SO"
echo "install: cp egl.cfg lib/egl/ (alongside) and libGLES_pica.so -> lib/egl/libGLES_pica.so"
