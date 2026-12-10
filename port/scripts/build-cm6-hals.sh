#!/bin/bash
# build-cm6-hals.sh - build the Old 3DS HALs (lights, sensors, camera) standalone
#
# CM6 for the Old 3DS is built as a prebuilt system.img, so the three HALs
# that were missing from it are built here against the CM6 source headers
# with the tree's own toolchain, and linked against the bionic libraries from
# an existing CM6 system.img.  This is the Froyo sibling of
# build-lights-hal.sh / build-sensors-hal.sh / build-camera-hal.sh, which
# target CM7.
#
# Output ($OUT, default out/cm6-hals/):
#   lights.ctr.so             /system/lib/hw/lights.ctr.so       (backlight)
#   sensors.ctr.so            /system/lib/hw/sensors.ctr.so      (accel + gyro)
#   libcameraservice.so       /system/lib/libcameraservice.so    (camera HAL)
#
# A full CM6 build gets the two hw modules from device/nintendo/ctr (ctr.mk
# lists lights.ctr / sensors.ctr); libcameraservice.so replaces the framework
# library and is packaged at build time.  For an existing image, see
# install-cm6-hals.sh.
#
# Usage:
#   CM6_DIR=/path/to/cm6/src bash port/scripts/build-cm6-hals.sh
#   SYSTEM_IMG=/path/to/system.img bash port/scripts/build-cm6-hals.sh
#   bash port/scripts/build-cm6-hals.sh -o /tmp/hals

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$REPO/out/cm6-hals"
SYSTEM_IMG="${SYSTEM_IMG:-$REPO/out/cm6/android/system.img}"

for d in "${CM6_DIR:-}" "$REPO/../cm6/src" "/mnt/Movies/cc/cm6-mnt/src"; do
	[ -n "$d" ] || continue
	[ -d "$d/hardware/libhardware/include/hardware" ] && CM6_DIR="$d" && break
done
[ -n "${CM6_DIR:-}" ] || {
	echo "error: no CM6 source tree found (set CM6_DIR=)" >&2
	exit 1; }

TC="$CM6_DIR/prebuilt/linux-x86/toolchain/arm-eabi-4.4.0"
CC="$TC/bin/arm-eabi-gcc"
CXX="$TC/bin/arm-eabi-g++"
[ -x "$CC" ] || { echo "error: missing $CC" >&2; exit 1; }
[ -x "$CXX" ] || { echo "error: missing $CXX" >&2; exit 1; }

while [ $# -gt 0 ]; do
	case "$1" in
	-o) OUT="$2"; shift 2 ;;
	*)  echo "usage: $0 [-o outdir]" >&2; exit 1 ;;
	esac
done

say() { printf '\n==> %s\n' "$*"; }
need() { [ -f "$1" ] || { echo "error: missing $1" >&2; exit 1; }; }

mkdir -p "$OUT"
OBJ="$OUT/obj"
LIBS="$OUT/libs"
mkdir -p "$OBJ" "$LIBS"

say "bionic libraries from $SYSTEM_IMG"
need "$SYSTEM_IMG"
for l in libui libutils libbinder liblog libcutils libmedia libcamera_client \
	 libsurfaceflinger_client libjpeg libc libstdc++ libm libdl; do
	[ -s "$LIBS/$l.so" ] && continue
	debugfs -R "dump /lib/$l.so $LIBS/$l.so" "$SYSTEM_IMG" >/dev/null 2>&1
	[ -s "$LIBS/$l.so" ] || {
		echo "error: system.img has no /lib/$l.so" >&2
		exit 1; }
done

# ---------------------------------------------------------------------------
# Froyo's bionic <new> lacks the extern "C++" block that Gingerbread added,
# and GCC 4.4 outside the platform build then treats operator new as a C
# function.  Use a copy with the block around the declarations.
# ---------------------------------------------------------------------------
SHIM="$OUT/froyo-include"
if [ ! -f "$SHIM/new" ]; then
	rm -rf "$SHIM"
	cp -a "$CM6_DIR/bionic/libstdc++/include" "$SHIM"
	python3 - "$SHIM/new" <<'PY'
import pathlib, sys
p = pathlib.Path(sys.argv[1])
s = p.read_text()
marker = "void* operator new(std::size_t);"
if 'extern "C++"' not in s:
    s = s.replace(marker, 'extern "C++" {\n' + marker, 1)
    s = s.replace("\n#endif // __NEW__", "\n}  // extern C++\n\n#endif // __NEW__")
p.write_text(s)
PY
fi

GCCINC="$($CC -print-file-name=include)"
CFLAGS=(
	-c -fPIC -O2 -Wall -Wno-unused-parameter
	-fno-short-enums -nostdinc -nostdlib
	-isystem "$GCCINC"
	-I"$CM6_DIR/hardware/libhardware/include"
	-I"$CM6_DIR/system/core/include"
	-I"$CM6_DIR/bionic/libc/include"
	-I"$CM6_DIR/bionic/libc/arch-arm/include"
	-I"$CM6_DIR/bionic/libc/kernel/common"
	-I"$CM6_DIR/bionic/libc/kernel/arch-arm"
	-I"$CM6_DIR/bionic/libm/include"
)
CXXFLAGS=(
	-c -fPIC -O2 -g0
	-fno-short-enums -fno-exceptions -fno-rtti -fno-threadsafe-statics
	-fno-stack-protector -fno-strict-aliasing -ffunction-sections
	-fvisibility-inlines-hidden -std=gnu++98
	-nostdinc -nostdinc++ -nostdlib
	-isystem "$GCCINC"
	-include "$CM6_DIR/system/core/include/arch/linux-arm/AndroidConfig.h"
	-I"$CM6_DIR/system/core/include/arch/linux-arm"
	-I"$CM6_DIR/frameworks/base/include"
	-I"$CM6_DIR/system/core/include"
	-I"$CM6_DIR/hardware/libhardware/include"
	-I"$CM6_DIR/external/jpeg"
	-I"$REPO/port/userland/camera"
	-isystem "$CM6_DIR/bionic/libc/arch-arm/include"
	-isystem "$CM6_DIR/bionic/libc/include"
	-isystem "$SHIM"
	-isystem "$CM6_DIR/bionic/libc/kernel/common"
	-isystem "$CM6_DIR/bionic/libc/kernel/arch-arm"
	-isystem "$CM6_DIR/bionic/libm/include"
	-isystem "$CM6_DIR/bionic/libm/include/arch/arm"
	-march=armv6 -mfpu=vfp -mfloat-abi=softfp -marm
	-DANDROID -DNDEBUG -DLOG_NDEBUG=1 -DN3DS_FROYO
	-Wno-psabi -Wno-deprecated -Wno-write-strings -Wno-attributes
)

say "lights.ctr.so"
# The CM6 source tree has the file copied by apply-cm6-device.sh; fall back to
# the tracked CM7 source so this also works on a tree that was not re-applied.
LIGHTS="$CM6_DIR/device/nintendo/ctr/lights/lights.c"
[ -f "$LIGHTS" ] || LIGHTS="$REPO/port/userland/device/nintendo3ds/lights/lights.c"
"$CC" "${CFLAGS[@]}" -o "$OBJ/lights.o" "$LIGHTS"
"$CC" -shared -nostdlib -Wl,--hash-style=sysv \
	-o "$OUT/lights.ctr.so" "$OBJ/lights.o" \
	-L"$LIBS" -llog -lc

say "sensors.ctr.so"
"$CC" "${CFLAGS[@]}" \
	-o "$OBJ/sensors.o" \
	"$REPO/port/userland/device-cm6/ctr/sensors/sensors_nintendo3ds.c"
"$CC" -shared -nostdlib -Wl,--hash-style=sysv \
	-o "$OUT/sensors.ctr.so" "$OBJ/sensors.o" \
	-L"$LIBS" -llog -lcutils -lm -lc \
	"$($CC -march=armv6 -print-libgcc-file-name)"

say "Froyo CameraService.cpp (RGB565 preview patch)"
python3 - "$CM6_DIR/frameworks/base/camera/libcameraservice/CameraService.cpp" \
	"$OBJ/CameraService.cpp" <<'PY'
import pathlib, sys
src = pathlib.Path(sys.argv[1]).read_text()
old = ("    // don't use a hardcoded format here\n"
       "    ISurface::BufferHeap buffers(w, h, w, h,\n"
       "                                 HAL_PIXEL_FORMAT_YCrCb_420_SP,\n")
new = ("""    /* N3DS_CAMERA_RGB565 (Cyano3DS, after Android3DS/Octoblimp): without a
     * copybit HAL, SurfaceFlinger draws preview buffers through libagl,
     * which shows YCbCr_420_SP as a grey luminance texture.  The 3DS camera
     * HAL delivers RGB565 and says so in the preview-format parameter. */
    int n3dsFormat = HAL_PIXEL_FORMAT_YCrCb_420_SP;
    const char *n3dsPreviewFormat = params.getPreviewFormat();
    if (n3dsPreviewFormat != NULL &&
        !strcmp(n3dsPreviewFormat, CameraParameters::PIXEL_FORMAT_RGB565))
        n3dsFormat = HAL_PIXEL_FORMAT_RGB_565;

    ISurface::BufferHeap buffers(w, h, w, h,
                                 n3dsFormat,
""")
if new not in src:
    if old not in src:
        sys.exit("build-cm6-hals: Froyo registerPreviewBuffers pattern not found")
    src = src.replace(old, new, 1)
pathlib.Path(sys.argv[2]).write_text(src)
PY
# The tracked CameraService.h belongs to Gingerbread; use Froyo's next to
# the patched .cpp so the quoted include resolves locally.
cp "$CM6_DIR/frameworks/base/camera/libcameraservice/CameraService.h" "$OBJ/"

say "libcameraservice.so (HAL + Froyo CameraService)"
"$CXX" "${CXXFLAGS[@]}" -o "$OBJ/CameraService.o" "$OBJ/CameraService.cpp"
"$CXX" "${CXXFLAGS[@]}" -o "$OBJ/CameraHardwareN3ds.o" \
	"$REPO/port/userland/camera/CameraHardwareN3ds.cpp"
printf 'void *__dso_handle __attribute__((visibility("hidden"))) = &__dso_handle;\n' \
	> "$OBJ/dso_handle.c"
"$CC" -march=armv6 -marm -fpic -fno-short-enums -c "$OBJ/dso_handle.c" \
	-o "$OBJ/dso_handle.o"
"$CXX" -nostdlib -shared -Wl,-soname,libcameraservice.so \
	-Wl,--hash-style=sysv -Wl,-Bsymbolic -Wl,--gc-sections \
	-Wl,-z,noexecstack -Wl,--no-undefined -Wl,--build-id=none \
	"$OBJ/CameraService.o" "$OBJ/CameraHardwareN3ds.o" "$OBJ/dso_handle.o" \
	-L"$LIBS" -lui -lutils -lbinder -llog -lcutils -lmedia -lcamera_client \
	-lsurfaceflinger_client -ljpeg -lc -lstdc++ -lm -ldl \
	"$($CC -march=armv6 -print-libgcc-file-name)" \
	-o "$OUT/libcameraservice.so"
"$CXX" -print-prog-name=strip >/dev/null 2>&1 || true
"$TC/bin/arm-eabi-strip" --strip-unneeded "$OUT/libcameraservice.so" \
	"$OUT/lights.ctr.so" "$OUT/sensors.ctr.so"

# ---------------------------------------------------------------------------
# Checks: hw_get_module() dlsyms HMI for the two hw modules, and an undefined
# symbol bionic cannot resolve is a crash on first call.
# ---------------------------------------------------------------------------
fail=0
for m in lights.ctr sensors.ctr; do
	readelf -W --dyn-syms "$OUT/$m.so" | grep -q " HMI$" ||
		{ echo "error: $m.so has no HMI symbol" >&2; fail=1; }
done
"$TC/bin/arm-eabi-strip" --strip-debug "$OUT/libcameraservice.so" 2>/dev/null || true

: > "$OUT/syms.txt"
for l in "$LIBS"/*.so; do
	readelf -W --dyn-syms "$l" 2>/dev/null | awk '$7!="UND" && $8!="" {print $8}' >> "$OUT/syms.txt" || true
done
sort -u -o "$OUT/syms.txt" "$OUT/syms.txt"
for m in lights.ctr sensors.ctr libcameraservice; do
	for s in $(readelf -W --dyn-syms "$OUT/$m.so" |
		   awk '$7=="UND"{print $8}' | sort -u); do
		grep -qxF "$s" "$OUT/syms.txt" ||
			{ echo "error: $m.so: unresolved symbol $s" >&2; fail=1; }
	done
done
[ "$fail" = 0 ] || exit 1

for f in lights.ctr sensors.ctr libcameraservice; do
	printf '%-28s %8s bytes  md5 %s\n' "$f.so" \
		"$(stat -c%s "$OUT/$f.so")" \
		"$(md5sum "$OUT/$f.so" | cut -d' ' -f1)"
done
