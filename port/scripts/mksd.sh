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
	*)              OUT="$a" ;;
	esac
done
OUT="${OUT:-$REPO/out/sd}"
# The first argument is the destination, never the build dir.
if [ "$(realpath -m "$OUT")" = "$(realpath -m "$DIST")" ]; then
	echo "mksd.sh: destination '$OUT' is the build output dir ($DIST)." >&2
	echo "         Pass another directory, or omit it to use $REPO/out/sd." >&2
	exit 2
fi

ANDROID_FLAVOR="${ANDROID_FLAVOR:-cm7}"
case "$ANDROID_FLAVOR" in
	cm7)         ANDROID_NAME="Android 2.3.7 (CyanogenMod 7.2)" ;;
	gingerbread) ANDROID_NAME="Android 2.3.3 (Gingerbread)" ;;
	froyo)       ANDROID_NAME="Android 2.2 (Froyo)" ;;
	cm6)         ANDROID_NAME="Android 2.2 (CyanogenMod 6)"; CARD_TARGET="Old 3DS / 3DS / 2DS" ;;
	*)           ANDROID_FLAVOR="cm7"; ANDROID_NAME="Android 2.3.7 (CyanogenMod 7.2)" ;;
esac
CARD_TARGET="${CARD_TARGET:-Nintendo 3DS}"

# Per-flavor inputs.  CM6 is the Old 3DS: its own image pair, its own device
# tree (CTR) and the CM6 FIRM.  CM7 uses the out/android image pair, the KTR
# device tree and the standard FIRM.  The kernel and the ARM9 firmware are
# shared by every flavor.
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
	| grep -oE 'Android [0-9]+\.[0-9]+' | sed -n 1p)"
INIT_FLAVOR="${INIT_VER#Android }"
case "$INIT_FLAVOR" in
	2.3*) INIT_FLAVOR=cm7 ;;
	2.2*) INIT_FLAVOR=cm6 ;;
	*)    INIT_FLAVOR="unknown ($DIST/initramfs.cpio.gz)" ;;
esac
for what in FIRM INIT; do
	eval "got=\$${what}_FLAVOR"
	[ "$got" = "$ANDROID_FLAVOR" ] && continue
	echo "mksd.sh: $what flavor is '$got', but ANDROID_FLAVOR=$ANDROID_FLAVOR." >&2
	echo "         Use --dist=out/cm6-dist for CM6 (Old 3DS), --dist=out for CM7." >&2
	echo "         staging $OUT" >&2
	echo "         CM7 card: Cyano3DS.firm + CM7 initramfs; CM6 card: Cyano3DS-CM6.firm + CM6 initramfs." >&2
	exit 2
done

# Clean the trees this script owns before staging into them.  A reused
# $OUT otherwise keeps the other flavor's DTB (which the loader would
# happily boot), stale android images, or a previous build's files next
# to the new ones - and "done" would still print.  Only mksd-managed
# paths are removed; anything else in $OUT (e.g. a copied installer/)
# is untouched.  This runs after every input/flavor check above, so a
# refused staging leaves the previous card tree alone.
case "$(realpath -m "$OUT")" in
	/|"$REPO")
		echo "mksd.sh: refusing to clean '$OUT' (it is not a staging dir)." >&2
		exit 2
		;;
esac
rm -rf "$OUT/linux" "$OUT/android"
rm -f "$OUT/Cyano3DS.firm" "$OUT/ANDROID-3DS-README.txt"

say "creating $OUT"
mkdir -p "$OUT/linux"

cp "$DIST/zImage"                "$OUT/linux/zImage"
cp "$DIST/$DTB"                  "$OUT/linux/$DTB"
cp "$DIST/arm9linuxfw.bin"       "$OUT/linux/arm9linuxfw.bin"
cp "$DIST/initramfs.cpio.gz"     "$OUT/linux/initramfs.cpio.gz"
cp "$FIRM"                     "$OUT/Cyano3DS.firm"

if [ "$WITH_ANDROID" = 1 ] || [ -f "$IMG_DIR/system.img" ]; then
	say "Android disk images"
	mkdir -p "$OUT/android"
	# Fix su in the image we are about to stage (and in the build output
	# itself), so cards, release bundles and the installer all carry it.
	# Every image patch below is fatal on failure: each one fixes a
	# boot-loop, a SIGSEGV or a similarly card-breaking defect, and
	# staging the unpatched image anyway only moves the failure to the
	# console, where "done" already said everything was fine.
	if [ -f "$IMG_DIR/system.img" ]; then
		bash "$REPO/port/scripts/fix-su.sh" "$IMG_DIR/system.img" || {
			echo "mksd.sh: FAILED to fix su in $IMG_DIR/system.img;" >&2
			echo "         refusing to stage a card with a broken su." >&2
			exit 1
		}
	fi
	# installd's dexopt child must run as root: a non-root dexopt dies with
	# SIGSEGV on this port (installd logs status=0x000b), which makes every
	# "install an APK from inside Android" fail.  The source build gets the
	# same change from fix-cm7-installd-dexopt-root.py; this patches an image
	# that was built before that.  Fatal: staging a card whose dexopt
	# SIGSEGVs is not usable.
	if [ -f "$IMG_DIR/system.img" ]; then
		bash "$REPO/port/scripts/fix-installd.sh" "$IMG_DIR/system.img" || {
			echo "mksd.sh: FAILED to patch installd in $IMG_DIR/system.img;" >&2
			echo "         refusing to stage a card whose dexopt SIGSEGVs." >&2
			exit 1
		}
	fi
	# CM7-only image fixes: ThrottleService + ThemeManager gid.
	if [ "$ANDROID_FLAVOR" = cm7 ] && [ -f "$IMG_DIR/system.img" ]; then
		# ThrottleService: getSubscriberId() must not kill system_server after
		# a restart (SecurityException while the phone process is starting).
		# Source builds get fix-cm7-throttle.py via apply-cm7-device.sh; this
		# patches an image built before that.  Fatal, like installd above:
		# an unpatched ThrottleService crash-loops system_server.
		python3 "$REPO/port/scripts/fix-throttle-services.py" "$IMG_DIR/system.img" || {
			echo "mksd.sh: FAILED to patch services.jar ThrottleService;" >&2
			echo "         refusing to stage a card that may crash-loop." >&2
			exit 1
		}
		# ThemeManager gid: platform.xml's ACCESS_DRM_THEME group must be the
		# numeric 1300, not the nonexistent "theme_manager" (gid -1 made every
		# thememanager zygote child abort in setgroups()).  Source builds get
		# fix-cm7-theme-manager-gid.py; this patches an image built before it.
		# Fatal: an unpatched gid aborts thememanager on every APK install.
		python3 "$REPO/port/scripts/fix-platform-xml-gid.py" "$IMG_DIR/system.img" || {
			echo "mksd.sh: FAILED to patch platform.xml theme gid;" >&2
			echo "         refusing to stage a card with a broken ThemeManager." >&2
			exit 1
		}
	fi
	# CM6 landscape keyboard: Froyo's InputMethodService refuses the implicit
	# keyboard request in fullscreen landscape, so no IME opens in Terminal,
	# Contacts or any other text field.  Patches framework.jar in place
	# (idempotent).
	if [ "$ANDROID_FLAVOR" = cm6 ] && [ -f "$IMG_DIR/system.img" ]; then
		python3 "$REPO/port/scripts/fix-cm6-ime-fullscreen.py" "$IMG_DIR/system.img" || {
			echo "mksd.sh: FAILED to patch CM6 framework.jar IME fullscreen;" >&2
			echo "         refusing to stage a card with no landscape keyboard." >&2
			exit 1
		}
	fi
	for img in system data; do
		src="$IMG_DIR/$img.img"
		if [ -f "$src" ]; then
			cp "$src" "$OUT/android/$img.img"
		elif [ "${ALLOW_EMPTY_ANDROID:-0}" = 1 ]; then
			# Empty images boot to a blank /system.  Only for testing the card layout.
			# Always recreated fresh: a placeholder left from an earlier
			# run must never be mistaken for (or survive as) this run's.
			echo "    WARNING: $src missing, writing an EMPTY $img.img (ALLOW_EMPTY_ANDROID=1)" >&2
			truncate -s 192M "$OUT/android/$img.img"
			mkfs.ext4 -q -L "$img" -F "$OUT/android/$img.img"
		else
			echo "mksd.sh: $src is missing: no Android image to put on the card." >&2
			echo "         Build it with: bash port/scripts/cm7-rootless.sh package" >&2
			echo "         (or set ALLOW_EMPTY_ANDROID=1 to stage an empty placeholder)." >&2
			exit 1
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

say "done"
find "$OUT" -type f | sort | while read -r f; do
	printf '  %-45s %8s bytes\n' "${f#$OUT/}" "$(stat -c%s "$f")"
done
