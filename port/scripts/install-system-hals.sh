#!/bin/bash
# install-system-hals.sh - put the camera, lights and sensors HALs into a
#                          prebuilt system.img
#
# The release images are built as ext4 files and then shipped as they are, so
# a HAL that only exists in the source tree never reaches a freshly installed
# card.  This writes the standalone-built libraries and
# /etc/media_profiles.xml straight into the ext4 image (debugfs).
#
# NOTE: MediaProfiles opens the absolute path /etc/media_profiles.xml, and on
# this port "/" is the initramfs (the image is bind-mounted at /system), so
# mkinitramfs.sh installs the same file into the initramfs' /etc.  The copy
# written here is what a chrooted or system-as-root build reads; keep them in
# step by editing port/userland/device/nintendo3ds/media_profiles.xml only.
#
# Usage:
#   FLAVOR=cm7 bash port/scripts/install-system-hals.sh out/android/system.img
#   FLAVOR=cm6 bash port/scripts/install-system-hals.sh out/cm6/android/system.img
#   FLAVOR=cm6 HAL_DIR=/tmp/hals bash port/scripts/install-system-hals.sh IMG
#
# The image is backed up once as system.img.bak-pre-hals.  e2fsck -fn runs
# afterwards; on an unclean image run e2fsck -fy before booting it.

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
FLAVOR="${FLAVOR:-cm7}"
IMG="${1:-}"
[ -n "$IMG" ] && [ -f "$IMG" ] || {
	echo "usage: FLAVOR=cm7|cm6 $0 SYSTEM_IMG" >&2
	exit 1; }

case "$FLAVOR" in
	cm7)
		HAL_DIR="${HAL_DIR:-$REPO/out/camera-hal}"
		PERM_DIR="$REPO/port/userland/device/nintendo3ds"
		FILES=(
			"$HAL_DIR/libcameraservice.so /lib/libcameraservice.so 0100644"
		)
		;;
	cm6)
		HAL_DIR="${HAL_DIR:-$REPO/out/cm6-hals}"
		PERM_DIR="$REPO/port/userland/device-cm6/ctr"
		FILES=(
			"$HAL_DIR/lights.ctr.so /lib/hw/lights.ctr.so 0100644"
			"$HAL_DIR/sensors.ctr.so /lib/hw/sensors.ctr.so 0100644"
			"$HAL_DIR/libcameraservice.so /lib/libcameraservice.so 0100644"
		)
		;;
	*) echo "unknown FLAVOR=$FLAVOR (cm7 or cm6)" >&2; exit 2 ;;
esac

MEDIA="$REPO/port/userland/device/nintendo3ds/media_profiles.xml"
FILES+=("$MEDIA /etc/media_profiles.xml 0100644")

# The accelerometer/gyroscope feature files are what PackageManager (and so
# Market, the launcher's sensor widgets and most games) uses to decide whether
# the device *has* those sensors: without them the HAL loads and the data
# reaches sensor apps, but android.hardware.sensor.accelerometer/gyroscope is
# false and the apps hide the feature.  A source build copies them through
# PRODUCT_COPY_FILES; the prebuilt release images this script fixes up were
# packed before that, and the boot selftest catches it with
# "FAIL feature file android.hardware.sensor.*.xml".
for f in accelerometer gyroscope; do
	FILES+=("$PERM_DIR/android.hardware.sensor.$f.xml /etc/permissions/android.hardware.sensor.$f.xml 0100644")
done

for f in "${FILES[@]}"; do
	set -- $f
	[ -f "$1" ] || {
		echo "error: $1 missing (build the HALs first)" >&2
		exit 1; }
done

if [ ! -f "$IMG.bak-pre-hals" ]; then
	echo "==> backup $IMG -> $IMG.bak-pre-hals"
	cp "$IMG" "$IMG.bak-pre-hals"
fi

for f in "${FILES[@]}"; do
	set -- $f
	src="$1" dst="$2" mode="$3"
	echo "==> $dst"
	debugfs -w -R "rm $dst" "$IMG" >/dev/null 2>&1 || true
	debugfs -w -R "write $src $dst" "$IMG" >/dev/null
	debugfs -w -R "sif $dst mode $mode" "$IMG" >/dev/null
	debugfs -w -R "sif $dst uid 1001" "$IMG" >/dev/null
	debugfs -w -R "sif $dst gid 1001" "$IMG" >/dev/null
done

echo "==> e2fsck -fn $IMG"
if ! e2fsck -fn "$IMG" >/dev/null 2>&1; then
	echo "    warning: e2fsck reports errors (pre-existing image state or the" >&2
	echo "             backup copy); run e2fsck -fy on the image before use." >&2
fi
for f in "${FILES[@]}"; do
	set -- $f
	printf '    %-36s %s bytes\n' "$2" "$(stat -c%s "$1")"
done
