#!/bin/bash
# build-camera-hal.sh - build CM7's libcameraservice.so with the 3DS camera HAL
#
# CM7 for this port was built with USE_CAMERA_STUB, so its libcameraservice.so
# has CameraHardwareStub (the fake checkerboard camera) compiled in.  This
# rebuilds the library from the tracked CameraService.cpp (Gingerbread, with
# the N3DS_CAMERA_RGB565 patch) and CameraHardwareN3ds.cpp, using the CM7
# source tree's headers and prebuilt toolchain, and links it against the
# bionic libraries of the card's system.img.
#
# Output: $OUT/libcameraservice.so.  Install it as CYANO3DS/libcameraservice.so
# on the card (the initramfs bind-mounts card .so files over /system/lib), or
# bake it into system.img (see install-system-hals.sh).
#
# Usage: CM7_DIR=/path/to/cm7-src build-camera-hal.sh [SYSTEM_IMG] [OUT_DIR]

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$REPO/port/userland/camera"
OUT="${2:-$REPO/out/camera-hal}"
SYSIMG="${1:-${SYSIMG:-$REPO/out/android/system.img}}"

for d in "${CM7_DIR:-}" "$HOME/p3ds/cm7" "$HOME/p3ds/cm7/cm7-src" \
	 "/mnt/Movies/cc/cm7-mnt/cm7-src"; do
	[ -n "$d" ] || continue
	[ -d "$d/frameworks/base/include/camera" ] && CM7_DIR="$d" && break
done
[ -n "${CM7_DIR:-}" ] || {
	echo "error: no CM7 source tree found (set CM7_DIR=)" >&2
	exit 1; }

TC="$CM7_DIR/prebuilt/linux-x86/toolchain/arm-eabi-4.4.3"
CC="$TC/bin/arm-eabi-gcc"
CXX="$TC/bin/arm-eabi-g++"
[ -x "$CC" ] && [ -x "$CXX" ] || {
	echo "error: missing $TC/bin/arm-eabi-{gcc,g++}" >&2
	exit 1; }
[ -f "$SYSIMG" ] || {
	echo "usage: $0 SYSTEM_IMG [OUT_DIR]  (the card's android/system.img)" >&2
	exit 1; }

say() { printf '\n==> %s\n' "$*"; }
mkdir -p "$OUT"

say "bionic libraries from $SYSIMG"
LIBS="$OUT/syslibs"
mkdir -p "$LIBS"
for l in libui libutils libbinder liblog libcutils libmedia libcamera_client \
	 libsurfaceflinger_client libjpeg libc libstdc++ libm libdl; do
	[ -s "$LIBS/$l.so" ] && continue
	debugfs -R "dump /lib/$l.so $LIBS/$l.so" "$SYSIMG" >/dev/null 2>&1
	[ -s "$LIBS/$l.so" ] || {
		echo "error: system.img has no /lib/$l.so" >&2
		exit 1; }
done

GCCINC="$($CC -print-file-name=include)"
CXXFLAGS=(
	-c -fpic -O2 -g0
	-fno-short-enums -fno-exceptions -fno-rtti -fno-threadsafe-statics
	-fno-stack-protector -fno-strict-aliasing -ffunction-sections
	-fvisibility-inlines-hidden -std=gnu++98
	-nostdinc -nostdinc++ -nostdlib
	-isystem "$GCCINC"
	-include "$CM7_DIR/system/core/include/arch/linux-arm/AndroidConfig.h"
	-I "$CM7_DIR/system/core/include/arch/linux-arm"
	-I "$SRC"
	-I "$CM7_DIR/frameworks/base/include"
	-I "$CM7_DIR/system/core/include"
	-I "$CM7_DIR/hardware/libhardware/include"
	-I "$CM7_DIR/external/jpeg"
	-I "$CM7_DIR/frameworks/base/services/camera/libcameraservice"
	-isystem "$CM7_DIR/bionic/libc/arch-arm/include"
	-isystem "$CM7_DIR/bionic/libc/include"
	-isystem "$CM7_DIR/bionic/libstdc++/include"
	-isystem "$CM7_DIR/bionic/libc/kernel/common"
	-isystem "$CM7_DIR/bionic/libc/kernel/arch-arm"
	-isystem "$CM7_DIR/bionic/libm/include"
	-isystem "$CM7_DIR/bionic/libm/include/arch/arm"
	-march=armv6 -mfpu=vfp -mfloat-abi=softfp -marm
	-DANDROID -DNDEBUG -DLOG_NDEBUG=1
	-Wno-psabi -Wno-deprecated -Wno-write-strings -Wno-attributes
)

OBJ="$OUT/obj"
mkdir -p "$OBJ"
for src in CameraService.cpp CameraHardwareN3ds.cpp; do
	say "CXX $src"
	"$CXX" "${CXXFLAGS[@]}" -c "$SRC/$src" -o "$OBJ/${src%.cpp}.o"
done
# __dso_handle normally comes from Gingerbread's crtbegin_so.o
printf 'void *__dso_handle __attribute__((visibility("hidden"))) = &__dso_handle;\n' \
	> "$OBJ/dso_handle.c"
"$CC" -march=armv6 -marm -fpic -fno-short-enums -c "$OBJ/dso_handle.c" \
	-o "$OBJ/dso_handle.o"

say "LD libcameraservice.so"
"$CXX" -nostdlib -shared -Wl,-soname,libcameraservice.so \
	-Wl,--hash-style=sysv -Wl,-Bsymbolic -Wl,--gc-sections \
	-Wl,-z,noexecstack -Wl,--no-undefined -Wl,--build-id=none \
	"$OBJ/CameraService.o" "$OBJ/CameraHardwareN3ds.o" "$OBJ/dso_handle.o" \
	-L"$LIBS" -lui -lutils -lbinder -llog -lcutils -lmedia -lcamera_client \
	-lsurfaceflinger_client -ljpeg -lc -lstdc++ -lm -ldl \
	"$($CC -march=armv6 -print-libgcc-file-name)" \
	-o "$OUT/libcameraservice.so"
"$TC/bin/arm-eabi-strip" --strip-unneeded "$OUT/libcameraservice.so"

# The Camera app loads the HAL through CameraService, so a missing symbol is a
# camera crash at first use.  Check every dynamic import against the image.
: > "$OUT/syms.txt"
for l in "$LIBS"/*.so; do
	nm -D --defined-only -j "$l" 2>/dev/null >> "$OUT/syms.txt" || true
done
sort -u -o "$OUT/syms.txt" "$OUT/syms.txt"
fail=0
for s in $(readelf -W --dyn-syms "$OUT/libcameraservice.so" |
	   awk '$7=="UND"{print $8}' | sort -u); do
	grep -qxF "$s" "$OUT/syms.txt" ||
		{ echo "error: unresolved symbol $s" >&2; fail=1; }
done
[ "$fail" = 0 ] || exit 1

printf '%-28s %8s bytes  md5 %s\n' libcameraservice.so \
	"$(stat -c%s "$OUT/libcameraservice.so")" \
	"$(md5sum "$OUT/libcameraservice.so" | cut -d' ' -f1)"
