#!/bin/bash
# mksd.sh - assemble the SD card contents for Android on the Nintendo 3DS
#
# This never touches a real SD card: it builds a directory tree that you copy
# to the root of the SD card's FAT32 partition.  Keeping the existing FAT32
# partition means no repartitioning and no data loss - the Android /system and
# /data are ext4 *image files* that Linux mounts through a loop device
# (CONFIG_BLK_DEV_LOOP is enabled in the port's defconfig).
#
# Usage: mksd.sh [out-dir] [--with-android] [--dist=DIR]
#   <out-dir>        default: <repo>/out/sd
#   --with-android   also copy android/system.img and android/data.img
#   --dist=DIR       build dir holding zImage/initramfs/firm (default <repo>/out)
#
# ANDROID_FLAVOR=cm6 stages the Old 3DS card instead: the CM6 image pair from
# out/cm6/android, the CTR device tree and Cyano3DS-CM6.firm.  Its initramfs is
# built separately (ANDROID_FLAVOR=cm6 mkinitramfs.sh out/cm6-dist), so pass
# that directory with --dist.
#
# Resulting layout on the SD card:
#
#   /linux/zImage                   kernel
#   /linux/nintendo3ds_ktr.dtb      New 3DS / New 3DS XL / New 2DS XL
#   /linux/arm9linuxfw.bin          ARM9 firmware (SD + PXI/virtio bridge)
#   /linux/initramfs.cpio.gz        bring-up userspace (max 8 MiB!)
#   /Cyano3DS.firm                pick this in fastboot3DS
#   /android/system.img             Android /system seed (the installer copies it
#                                   into the ext4 partition; FAT-only bring-up
#                                   loops it)
#   /android/data.img               Android /data
#   /ANDROID-3DS-README.txt         these instructions, on the card
#
# The FIRM deliberately keeps the file name `Cyano3DS.firm` so it stands out
# in fastboot3DS' file browser (Boot setup... -> Setup [slot N] -> Select firm).

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
DIST="$REPO/out"
OUT=""
WITH_ANDROID=0

for a in "$@"; do
	case "$a" in
	--with-android) WITH_ANDROID=1 ;;
	--dist=*)       DIST="${a#--dist=}" ;;
	-*)             echo "mksd.sh: unknown option '$a'" >&2; exit 2 ;;
	*)
		if [ -n "$OUT" ]; then
			echo "mksd.sh: only one output directory may be given ('$OUT' and '$a')." >&2
			exit 2
		fi
		OUT="$a"
		;;
	esac
done
OUT="${OUT:-$REPO/out/sd}"

REAL_OUT="$(realpath -m "$OUT")"
REAL_DIST="$(realpath -m "$DIST")"
REAL_REPO="$(realpath -m "$REPO")"

# The first argument is the destination, never the build dir.
if [ "$REAL_OUT" = "$REAL_DIST" ]; then
	echo "mksd.sh: destination '$OUT' is the build output dir ($DIST)." >&2
	echo "         Pass another directory, or omit it to use $REPO/out/sd." >&2
	exit 2
fi

ANDROID_FLAVOR="${ANDROID_FLAVOR:-cm7}"
case "$ANDROID_FLAVOR" in
	gingerbread)
		echo "mksd.sh: ANDROID_FLAVOR=gingerbread is an alias for cm7." >&2
		ANDROID_FLAVOR=cm7
		;;
	froyo)
		echo "mksd.sh: ANDROID_FLAVOR=froyo is an alias for cm6." >&2
		ANDROID_FLAVOR=cm6
		;;
esac
case "$ANDROID_FLAVOR" in
	cm7) ANDROID_NAME="Android 2.3.7 (CyanogenMod 7.2)" ;;
	cm6) ANDROID_NAME="Android 2.2 (CyanogenMod 6)"; CARD_TARGET="Old 3DS / 3DS / 2DS" ;;
	cm9) ANDROID_NAME="Android 4.0.4 (CyanogenMod 9.1)" ;;
	*)
		echo "mksd.sh: unknown ANDROID_FLAVOR '$ANDROID_FLAVOR' (valid: cm6, cm7, cm9)." >&2
		exit 2
		;;
esac
CARD_TARGET="${CARD_TARGET:-Nintendo 3DS}"

# Per-flavor inputs.  CM6 is the Old 3DS: its own image pair, its own device
# tree (CTR) and the CM6 FIRM.  CM9 shares the CM7 card layout and the CM7
# loader: same out/android image pair, same KTR device tree, same FIRM.  The
# kernel and the ARM9 firmware are shared by every flavor.
case "$ANDROID_FLAVOR" in
	cm6)
		IMG_DIR="$REPO/out/cm6/android"
		DTB=nintendo3ds_ctr.dtb
		FIRM="$DIST/Cyano3DS-CM6.firm"
		[ -f "$FIRM" ] || FIRM="$DIST/Cyano3DS.firm"
		;;
	*)
		IMG_DIR="$REPO/out/android"
		DTB=nintendo3ds_ktr.dtb
		FIRM="$DIST/Cyano3DS.firm"
		;;
esac

say() { printf '\n==> %s\n' "$*"; }
need() { [ -f "$1" ] || { echo "missing $1 (run the build scripts first)" >&2; exit 1; }; }
pkg_hint() {
	case "$ANDROID_FLAVOR" in
		cm6) echo "bash port/scripts/cm6-rootless.sh port build package" ;;
		cm9) echo "bash port/scripts/cm9-rootless.sh package" ;;
		*)   echo "bash port/scripts/cm7-rootless.sh package" ;;
	esac
}

need "$DIST/zImage"
need "$DIST/$DTB"
need "$DIST/arm9linuxfw.bin"
need "$DIST/initramfs.cpio.gz"
need "$FIRM"

# Flavor self-check.  A mix-up here is invisible until boot: the CM6 loader
# patch forces linux/nintendo3ds_ctr.dtb (128 MB, one 268 MHz core) even on a
# New 3DS, so a CM7 card staged with Cyano3DS-CM6.firm boots, crawls and looks
# frozen on a real console.  The flavor is recorded in two places, so both
# are compared against the request instead of trusting the file names.
if grep -aq 'linux/nintendo3ds_ktr.dtb' "$FIRM"; then
	FIRM_FLAVOR=cm7
else
	FIRM_FLAVOR=cm6
fi
INIT_VER="$(zcat "$DIST/initramfs.cpio.gz" 2>/dev/null \
	| cpio -i --to-stdout init 2>/dev/null \
	| grep -oE 'Android [0-9]+\.[0-9]+' | sed -n 1p || true)"
if [ -z "$INIT_VER" ]; then
	echo "mksd.sh: cannot determine the Android flavor: $DIST/initramfs.cpio.gz has no 'Android X.Y' marker in its /init." >&2
	echo "         Rebuild the initramfs with mkinitramfs.sh (ANDROID_FLAVOR=cm6|cm7|cm9)." >&2
	exit 2
fi
INIT_FLAVOR="${INIT_VER#Android }"
case "$INIT_FLAVOR" in
	4.0*) INIT_FLAVOR=cm9 ;;
	2.3*) INIT_FLAVOR=cm7 ;;
	2.2*) INIT_FLAVOR=cm6 ;;
	*)    INIT_FLAVOR="unknown ($DIST/initramfs.cpio.gz)" ;;
esac
for what in FIRM INIT; do
	eval "got=\$${what}_FLAVOR"
	# CM9 boots on the CM7 loader (same FIRM, same KTR device tree), so a
	# CM9 card legitimately carries the CM7-marked FIRM: only the initramfs
	# distinguishes it.
	if [ "$what" = FIRM ] && [ "$ANDROID_FLAVOR" = cm9 ]; then
		[ "$got" = cm7 ] && continue
	fi
	[ "$got" = "$ANDROID_FLAVOR" ] && continue
	echo "mksd.sh: $what flavor is '$got', but ANDROID_FLAVOR=$ANDROID_FLAVOR." >&2
	echo "         Use --dist=out/cm6-dist for CM6 (Old 3DS), --dist=out for CM7." >&2
	echo "         staging $OUT" >&2
	echo "         CM7 card: Cyano3DS.firm + CM7 initramfs; CM6 card: Cyano3DS-CM6.firm + CM6 initramfs;" >&2
	echo "         CM9 card: Cyano3DS.firm + an ANDROID_FLAVOR=cm9 initramfs (out/cm9-dist)." >&2
	exit 2
done

REAL_IMG_DIR="$(realpath -m "$IMG_DIR")"

# Verify-only gate: a real system image must be a verified Cyano3DS
# source-built image (su mode/owner, source-build stamp, HALs, markers)
# before anything is staged.  Old/prebuilt/unpatched images fail closed
# here - rebuild them from source (apply-cm*-device.sh + make + the
# build-cm*-source.sh packaging step); there is no image patching anymore.
# An intentionally empty ALLOW_EMPTY_ANDROID=1 placeholder is the one
# exception: when no system.img exists there is nothing to verify, and
# the staging loop below writes the empty placeholder instead.  A real,
# unmarked or bogus system.img file is always verified and refused on
# failure - this runs before the clean below, so a refused staging
# leaves the previous card tree alone.
if [ -f "$IMG_DIR/system.img" ]; then
	echo "==> verifying $IMG_DIR/system.img (read-only, flavor $ANDROID_FLAVOR)"
	python3 "$REPO/port/scripts/verify-system-img.py" "$ANDROID_FLAVOR" "$IMG_DIR/system.img" || {
		echo "mksd.sh: refusing to stage an unverified system image." >&2
		echo "         Rebuild from source: run apply-cm${ANDROID_FLAVOR#cm}-device.sh" >&2
		echo "         on a freshly synced tree, rebuild with make, then run the" >&2
		echo "         build-cm${ANDROID_FLAVOR#cm}-source.sh packaging step." >&2
		exit 1
	}
fi

# Pre-check both image inputs before anything destructive happens.  A
# missing data.img (or a failed verification above) must not wipe the
# previous card tree and leave a half-staged directory behind.
NEED_ANDROID=0
if [ "$WITH_ANDROID" = 1 ] || [ -f "$IMG_DIR/system.img" ]; then
	NEED_ANDROID=1
fi
if [ "$NEED_ANDROID" = 1 ]; then
	for img in system data; do
		src="$IMG_DIR/$img.img"
		[ -f "$src" ] && continue
		if [ "${ALLOW_EMPTY_ANDROID:-0}" = 1 ]; then
			continue
		fi
		echo "mksd.sh: $src is missing: no Android image to put on the card." >&2
		echo "         Rebuild from source after apply-cm*-device.sh, then package:" >&2
		echo "           $(pkg_hint)" >&2
		echo "         (or set ALLOW_EMPTY_ANDROID=1 to stage a test-only empty placeholder)." >&2
		exit 1
	done
fi

# Refuse destinations that are build output directories or that contain
# one.  Otherwise `mksd.sh out` or `mksd.sh out/cm6` would delete
# out/android or out/cm6/android - the packed CM7/CM6 images - and replace
# them with card staging.  A valid staging destination is either empty, a
# previous mksd staging directory (README or partial-run marker), or one
# of the other non-build card/release trees under out/.
refuse_dest() {
	echo "mksd.sh: refusing to clean '$OUT': $1" >&2
	exit 2
}
case "$REAL_OUT" in
	/|"$REAL_REPO"|"$REAL_REPO/out"|"$REAL_REPO/out/cm6"|"$REAL_REPO/out/cm7"|"$REAL_REPO/out/cm9"|"$REAL_REPO/out/android"|"$REAL_REPO/out/linux")
		refuse_dest "it is a build output directory, not a card staging dir" ;;
esac
for protected in "$REAL_DIST" "$REAL_IMG_DIR"; do
	case "$protected/" in
		"$REAL_OUT"/*)
			refuse_dest "it contains the build output directory $protected" ;;
	esac
done
if [ -e "$OUT" ]; then
	[ -d "$OUT" ] || refuse_dest "it exists and is not a directory"
	if [ ! -e "$OUT/.mksd-card" ] && [ ! -f "$OUT/ANDROID-3DS-README.txt" ]; then
		if [ -n "$(ls -A -- "$OUT" 2>/dev/null || true)" ]; then
			refuse_dest "it is non-empty and is not a previous mksd.sh staging directory"
		fi
	fi
fi

# Clean the trees this script owns before staging into them.  A reused
# $OUT otherwise keeps the other flavor's DTB (which the loader would
# happily boot), stale android images, or a previous build's files next
# to the new ones - and "done" would still print.  Only mksd-managed
# files are removed; anything else in $OUT (e.g. a copied installer/ or
# runtime android/{apklib,data}) is untouched.  This runs after every
# input/flavor check above, so a refused staging leaves the previous card
# tree alone.
rm -rf "$OUT/linux"
rm -f "$OUT/android/system.img" "$OUT/android/data.img"
rmdir "$OUT/android" 2>/dev/null || true
rm -f "$OUT/Cyano3DS.firm" "$OUT/ANDROID-3DS-README.txt"

say "creating $OUT"
mkdir -p "$OUT/linux"
: > "$OUT/.mksd-card"

cp "$DIST/zImage"                "$OUT/linux/zImage"
cp "$DIST/$DTB"                  "$OUT/linux/$DTB"
cp "$DIST/arm9linuxfw.bin"       "$OUT/linux/arm9linuxfw.bin"
cp "$DIST/initramfs.cpio.gz"     "$OUT/linux/initramfs.cpio.gz"
cp "$FIRM"                     "$OUT/Cyano3DS.firm"

if [ "$NEED_ANDROID" = 1 ]; then
	say "Android disk images"
	mkdir -p "$OUT/android"
	# Images are staged exactly as packaged.  The system image was already
	# verified read-only before the clean/staging steps below (see the
	# verify-system-img.py call near the flavor checks); this script never
	# modifies a built image.
	# (No image patching here: every fix is a source patch applied by
	# apply-cm*-device.sh before `make`, or a tracked device-product file.
	# An image that fails verification above is refused, never repaired.)
	for img in system data; do
		src="$IMG_DIR/$img.img"
		if [ -f "$src" ]; then
			cp "$src" "$OUT/android/$img.img"
		else
			# Empty images boot to a blank /system.  Test-only placeholder for
			# exercising the card layout: it is NOT a verified source-built
			# image and must never be treated as one (verify-system-img.py
			# would reject it).  Always recreated fresh: a placeholder left
			# from an earlier run must never be mistaken for (or survive
			# as) this run's.
			echo "    WARNING: $src missing, writing a test-only EMPTY $img.img placeholder (ALLOW_EMPTY_ANDROID=1; not a verified source-built image)" >&2
			truncate -s 192M "$OUT/android/$img.img"
			mkfs.ext4 -q -L "$img" -F "$OUT/android/$img.img"
		fi
	done
	ls -lh "$OUT/android" | sed 's/^/  /'
fi

# The build this card came from, so a bug report can name it.
VERSION="$(git -C "$REPO" describe --tags --always --dirty 2>/dev/null || echo unknown)"

cat > "$OUT/ANDROID-3DS-README.txt" <<TXT
$ANDROID_NAME on the $CARD_TARGET - SD card contents
=========================================================

Build: Cyano3DS $VERSION

Files here are loaded by firm_linux_loader (Cyano3DS.firm) from this card.

To boot it from fastboot3DS:
  1. Power on holding HOME to enter the fastboot3DS menu.
  2. Either
       "Boot setup..." -> "Setup [slot N]..." -> "Select [slot N] firm"
         and pick /Cyano3DS.firm, then optionally
         "Set [slot N] keycombo" (hold the keys for 3 seconds), or
     simply
       "Boot from file..." -> /Cyano3DS.firm
  3. Press B twice and choose "Continue boot".
  4. Hold HOME at power-on if you want the menu back; select any other slot
     (for example your Luma3DS boot.firm) to return to the normal system.

BEFORE THE FIRST BOOT: RUN THE INSTALLER
  This release boots Android only from the ext4 partition on the card.
  * Copy the release's installer/ directory here and Cyano3DS-Install.firm
    (CM6: Cyano3DS-Install-CM6.firm) as well.
  * Boot that installer FIRM once.  It asks how much space Android should
    get (192..1024 MiB; 384 on CM6, 512 on CM7), asks A = install / B =
    cancel (no key also cancels), and whether to check SHA256SUMS (A =
    check, B = skip), makes the partition, writes /system and /data and
    powers off.
  * Then boot Cyano3DS.firm normally.
  A card without the partition stops on the TOP screen with these steps.
  For bring-up only, a file CYANO3DS/allow-fat-boot keeps the old FAT-only
  boot, where /data is RAM and is lost on power-off.

What you should see
  * both screens go glitchy for a few seconds - this is normal;
  * the TOP screen becomes the Linux console;
  * the BOTTOM screen is black while the framework starts (its first frame
    usually arrives 1-3 minutes into the first boot);
  * the TOP screen counts the packages as system_server scans them;
  * finally the Android launcher (Launcher2/ADW) appears on the BOTTOM screen.

  A boot with \`ctr_lcd_fb.debug=1\` on the kernel command line paints the
  display self-test card on the bottom screen instead of leaving it black.

FIRST BOOT
  * The first boot takes ~2-3 minutes on a 3DS (the framework dexopt + the
    PackageManager scan).  The screen is mostly idle/black during that time.
  * Do NOT power off while the TOP screen keeps counting.  When the count
    stops and "PowerManagerService: system ready!" appears, the launcher is
    about to show.  A card file CYANO3DS/BOOT-OK.txt is written then.
  * The dexopt result is now cached on the card (android/dalvik.tar), so
    later boots skip it and are much faster.
  * On a card installed with the ext4 partition, /data survives reboots and
    the boot re-dexopt is skipped once installd carries the dexopt-root
    patch: Android then optimizes only the apps that changed.  To force the
    old full pass (for example when chasing a boot problem), create an empty
    file CYANO3DS/predexopt on the card.

The boot log is written to CYANO3DS/ on this card (init.log, kmsg.log,
android-log.txt, late-diag.txt, ...).

Safety
  * This does not modify the NAND. It only boots a payload from the SD card.
  * Make a NAND backup first anyway (fastboot3DS: "Miscellaneous..." ->
    "Backup NAND").
  * Keep a slot pointing at your normal boot.firm so you can always get back.
TXT

rm -f "$OUT/.mksd-card"
say "done"
find "$OUT" -type f | sort | while read -r f; do
	printf '  %-45s %8s bytes\n' "${f#$OUT/}" "$(stat -c%s "$f")"
done
