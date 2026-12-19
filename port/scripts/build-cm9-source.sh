#!/bin/bash
# build-cm9-source.sh - package the CyanogenMod 9.1 (Android 4.0.4 / ICS,
#                       API 15) Nintendo 3DS userspace from a CM9 *source
#                       build*.
#
# CM9 is parked: this script does the mechanical packaging cleanup only
# (no new CM9 feature work).  It is verify-only: every device fix lives in
# the source tree (port/scripts/apply-cm9-device.sh and the tracked device
# product under port/userland/device/nintendo3ds-4.0/), and this script
# never edits a built file, jar, APK or image.  It
#
#   1. runs port/scripts/scan-cm-source.py on the CM9 tree (fails closed,
#      with apply-cm9-device.sh instructions, when a source marker/config
#      is missing),
#   2. asserts read-only that the built tree carries the expected parked
#      set (sensors HAL + feature XMLs, build.prop/default.prop values,
#      keylayout, source-build stamp) and that no graphics leftovers
#      (egl.cfg, Adreno blobs) were produced - camera/lights/media
#      requirements are intentionally not asserted for parked CM9,
#   3. optionally overlays explicitly named card APKs/native libs from
#      $APPS_DIR (no default staging directory, never overwriting a file
#      already in the tree),
#   4. packs out/android/system.img (384 MiB ext4) and data.img (256 MiB)
#      under fakeroot with the tree root-owned and xbin/su setuid
#      (chmod 06755 by fakeroot before mke2fs - the tree on disk is not
#      changed),
#   5. stages out/cm9-init/ (init, init.rc, default.prop copied unchanged
#      from the build's root/, plus ueventd.rc when the build produced
#      one) for mkinitramfs.sh ANDROID_FLAVOR=cm9,
#   6. runs port/scripts/verify-system-img.py (flavor cm9) on the packed
#      system image.
#
# Usage:
#   CM9_DIR=/path/to/cm9-src bash port/scripts/build-cm9-source.sh
#   APPS_DIR=/path/to/apks bash port/scripts/build-cm9-source.sh
#   bash port/scripts/build-cm9-source.sh --help
#
# CM9_OUT overrides the output root (default: the repository's out/) for
# testing; SYSTEM_IMG_MB/DATA_IMG_MB override the image sizes.

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${CM9_OUT:-$REPO/out}"
CM9_DIR="${CM9_DIR:-$REPO/../cm9/src}"
TARGET_OUT="$CM9_DIR/out/target/product/nintendo3ds"
SYSDIR="$TARGET_OUT/system"
RAMDISK="$TARGET_OUT/root"
# Explicit-only content overlay.  Unset (the default) stages no card apps.
APPS_DIR="${APPS_DIR:-}"
SYSTEM_IMG_MB="${SYSTEM_IMG_MB:-384}"
DATA_IMG_MB="${DATA_IMG_MB:-256}"

case "${1:-}" in
	--help|-h)
		cat <<'EOF'
usage: bash port/scripts/build-cm9-source.sh [--help]
  CM9_DIR       CM9 source tree (default <repo>/../cm9/src)
  CM9_OUT       output root (default <repo>/out)
  APPS_DIR      explicit card APK/native-lib overlay dir (default: none)
  SYSTEM_IMG_MB system image size in MiB (default 384)
  DATA_IMG_MB   data image size in MiB (default 256)
EOF
		exit 0 ;;
	"") ;;
	*) echo "error: unknown argument '$1' (try --help)" >&2; exit 2 ;;
esac
[ "$#" -le 1 ] || { echo "error: too many arguments (try --help)" >&2; exit 2; }

say() { printf '\n==> %s\n' "$*"; }
die() { echo "error: $*" >&2; exit 1; }

apply_hint() {
	echo "  re-run the source patcher on a freshly synced CM9 tree, then rebuild:" >&2
	echo "    bash port/scripts/apply-cm9-device.sh $CM9_DIR" >&2
	echo "    cd $CM9_DIR && . build/envsetup.sh && lunch cm_nintendo3ds-userdebug && make droidcore -j2" >&2
	echo "  (NOT brunch nintendo3ds - TARGET_NO_KERNEL=true)" >&2
}

for t in fakeroot mke2fs python3 grep file; do
	command -v "$t" >/dev/null || die "$t not found on PATH"
done

[ -d "$RAMDISK" ] || die "missing build ramdisk directory: $RAMDISK"
[ -f "$RAMDISK/init" ] && [ -f "$RAMDISK/init.rc" ] && [ -f "$RAMDISK/default.prop" ] || \
	die "missing build ramdisk: $RAMDISK/{init,init.rc,default.prop}"
[ -d "$SYSDIR/framework" ] || {
	echo "missing source-build tree: $SYSDIR" >&2
	apply_hint
	exit 1; }

# ---------------------------------------------------------------------------
say "1/6  source markers: scan-cm-source.py $CM9_DIR cm9"
# ---------------------------------------------------------------------------
mkdir -p "$OUT"
if [ ! -f "$REPO/port/scripts/scan-cm-source.py" ]; then
	echo "error: port/scripts/scan-cm-source.py is missing; cannot verify source markers" >&2
	apply_hint
	exit 1
fi
if ! python3 "$REPO/port/scripts/scan-cm-source.py" --tar "$OUT/cm9-source-scan.tar" "$CM9_DIR" cm9; then
	echo "error: source-marker scan failed for $CM9_DIR" >&2
	apply_hint
	exit 1
fi

# ---------------------------------------------------------------------------
say "2/6  read-only assertions on the built tree (parked CM9 set)"
# ---------------------------------------------------------------------------
missing=""
for f in \
	lib/libEGL.so \
	lib/egl/libGLES_android.so \
	lib/hw/gralloc.default.so \
	lib/hw/sensors.nintendo3ds.so \
	etc/permissions/android.hardware.sensor.accelerometer.xml \
	etc/permissions/android.hardware.sensor.gyroscope.xml \
	etc/cyano3ds-source-build \
	usr/keylayout/qwerty.kl \
	xbin/su ; do
	[ -e "$SYSDIR/$f" ] || missing="$missing $f"
done
for f in lib/egl/egl.cfg \
	lib/egl/libEGL_adreno200.so \
	lib/egl/libGLESv1_CM_adreno200.so \
	lib/egl/libGLESv2_adreno200.so \
	lib/egl/libq3dtools_adreno200.so \
	lib/hw/gralloc.cooper.so \
	lib/hw/copybit.cooper.so \
	lib/hw/lights.cooper.so ; do
	if [ -e "$SYSDIR/$f" ]; then
		missing="$missing $f(unexpected-graphics-leftover)"
	fi
done
if [ -n "$missing" ]; then
	echo "error: the built system tree is missing/unexpected:$missing" >&2
	echo "  the device product/source patches are not applied (or were not rebuilt):" >&2
	apply_hint
	exit 1
fi
echo "    sensors HAL, feature XMLs, stamp present; no graphics leftovers"

grep -q '^key 15[[:space:]]\+TAB' "$SYSDIR/usr/keylayout/qwerty.kl" \
	&& grep -q '^key 217[[:space:]]\+SEARCH' "$SYSDIR/usr/keylayout/qwerty.kl" || {
	echo "error: usr/keylayout/qwerty.kl lacks 'key 15 TAB'/'key 217 SEARCH'" >&2
	apply_hint
	exit 1; }
for kv in \
	"ro.sf.lcd_density=120" \
	"ro.opengles.version=65536" \
	"ro.hardware=nintendo3ds" \
	"ro.board.platform=nintendo3ds" \
	"dalvik.vm.heapsize=48m" \
	"dalvik.vm.heapgrowthlimit=32m" \
	"dalvik.vm.dexopt-data-only=1" ; do
	grep -q "^$kv\$" "$SYSDIR/build.prop" || {
		echo "error: build.prop lacks $kv (device product not rebuilt?)" >&2
		apply_hint
		exit 1; }
	grep -q "^$kv\$" "$RAMDISK/default.prop" || {
		echo "error: default.prop lacks $kv (ADDITIONAL_DEFAULT_PROPERTIES not rebuilt?)" >&2
		apply_hint
		exit 1; }
done
grep -Eq '\[3ds\]|Android-3DS port additions' "$RAMDISK/init.rc" || {
	echo "error: init.rc carries no [3ds] source patch marker" >&2
	apply_hint
	exit 1; }
echo "    build.prop/default.prop values, keylayout and init.rc markers present"
grep -E "^(ro.product.device|ro.sf.lcd_density|ro.opengles.version|ro.hardware|ro.board.platform|dalvik.vm.heapsize|dalvik.vm.dexopt-data-only)=" \
	"$SYSDIR/build.prop" | sed 's/^/    /' || true

# ---------------------------------------------------------------------------
say "3/6  explicit APPS_DIR content overlay (optional)"
# ---------------------------------------------------------------------------
if [ -n "$APPS_DIR" ]; then
	[ -d "$APPS_DIR" ] || die "APPS_DIR is set but is not a directory: $APPS_DIR"
	mkdir -p "$SYSDIR/app" "$SYSDIR/lib"
	n=0
	for apk in "$APPS_DIR"/*.apk; do
		[ -f "$apk" ] || continue
		b=$(basename "$apk")
		[ -e "$SYSDIR/app/$b" ] && die "APPS_DIR overlay would overwrite existing app/$b (refusing to rewrite a built binary)"
		cp -f "$apk" "$SYSDIR/app/$b"
		chmod 0644 "$SYSDIR/app/$b"
		printf '    app/%-24s %8s bytes\n' "$b" "$(stat -c%s "$apk")"
		n=$((n+1))
	done
	m=0
	for so in "$APPS_DIR"/*.so; do
		[ -f "$so" ] || continue
		b=$(basename "$so")
		case "$b" in
			libEGL.so|libGLESv1_CM.so|libGLESv2.so)
				echo "    (skip $b - system graphics library)"; continue ;;
		esac
		[ -e "$SYSDIR/lib/$b" ] && die "APPS_DIR overlay would overwrite existing lib/$b (refusing to rewrite a built binary)"
		cp -f "$so" "$SYSDIR/lib/$b"
		chmod 0644 "$SYSDIR/lib/$b"
		printf '    lib/%-24s %8s bytes\n' "$b" "$(stat -c%s "$so")"
		m=$((m+1))
	done
	echo "    installed $n APK(s) and $m native lib(s) as system apps"
else
	echo "    APPS_DIR unset; no card apps overlaid"
fi

# ---------------------------------------------------------------------------
say "4/6  packing /system and /data"
# ---------------------------------------------------------------------------
mkdir -p "$OUT/android"
rm -f "$OUT/android/system.img" "$OUT/android/data.img"

# mke2fs -d copies each file's owner/mode from the tree.  fakeroot makes the
# tree look root-owned so su can be setuid 06755 in the image; the tree
# itself is unchanged.
fakeroot -- sh -c '
	chown -R 0:0 "$1"
	chmod 06755 "$1/xbin/su"
	mke2fs -q -t ext4 -O ^has_journal -b 4096 -L system -d "$1" "$2" "$3"
' sh "$SYSDIR" "$OUT/android/system.img" "${SYSTEM_IMG_MB}M"
printf '%-40s %s\n' "system.img" "$(du -h "$OUT/android/system.img" | cut -f1)"

mke2fs -q -t ext4 -O ^has_journal -b 4096 -L data -F \
	"$OUT/android/data.img" "${DATA_IMG_MB}M"
printf '%-40s %s\n' "data.img" "$(du -h "$OUT/android/data.img" | cut -f1)"

# ---------------------------------------------------------------------------
say "5/6  stage ICS boot files in $OUT/cm9-init/ (copied unchanged)"
# ---------------------------------------------------------------------------
STAGE="$OUT/cm9-init"
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp "$RAMDISK/init" "$STAGE/init"
cp "$RAMDISK/init.rc" "$STAGE/init.rc"
cp "$RAMDISK/default.prop" "$STAGE/default.prop"
# Copied unchanged: the staged boot files must be byte-identical to the
# build's root/ (no binary or text patching at packaging time).
cmp "$RAMDISK/init" "$STAGE/init"
cmp "$RAMDISK/init.rc" "$STAGE/init.rc"
cmp "$RAMDISK/default.prop" "$STAGE/default.prop"
if [ -f "$RAMDISK/ueventd.rc" ]; then
	cp "$RAMDISK/ueventd.rc" "$STAGE/ueventd.rc"
	cmp "$RAMDISK/ueventd.rc" "$STAGE/ueventd.rc"
else
	echo "    ueventd.rc: not present in root/ (port initramfs handles /dev)"
fi
file "$STAGE/init" | sed 's/^/    /'
ls -l "$STAGE" | sed 's/^/    /'

# ---------------------------------------------------------------------------
say "6/6  verify packed system image (read-only)"
# ---------------------------------------------------------------------------
python3 "$REPO/port/scripts/verify-system-img.py" cm9 "$OUT/android/system.img"

echo
echo "==> done: $OUT/android/{system.img,data.img} and $OUT/cm9-init/"
echo "    (mkinitramfs.sh ANDROID_FLAVOR=cm9 consumes $OUT/cm9-init/)"
