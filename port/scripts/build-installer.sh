#!/bin/bash
# build-installer.sh - build the one-shot SD-card installer for Cyano3DS
#
# Usage: build-installer.sh [src-dir] [out-dir]
#        src-dir: set $SRC (or $ARM9FW) or pass as arg 1; out-dir defaults to <repo>/out
#
# Produces <out>/installer/:
#   initramfs.cpio.gz                 the installer /init + busybox + helpers
#   ext4-<MiB>.img.gz                 empty ext4 filesystem, one per offered size
#   ext4.img.gz                       copy of the default (EXT4_MIB) image
#   *.img.gz.idx                      blocked-gzip indexes (parallel inflate)
#   nintendo3ds_{ktr,ctr}.dtb         installer DTBs (all cores, no maxcpus)
#   production-initramfs.cpio.gz      normal Cyano3DS boot stage
#   SHA256SUMS                        card-relative checksums of everything the
#                                     installer reads or writes
#   Cyano3DS-Install.firm             FIRM payload that loads installer/...
#   README.txt
#   Cyano3DS-Install.firm is also copied to <out>/.
#
# The installer FIRM is a copy of firm_linux_loader with INITRAMFS_FILENAME
# changed to "installer/initramfs.cpio.gz" and the DTB filenames pointed at
# installer/nintendo3ds_{ctr,ktr}.dtb - installer copies of the DTBs with
# maxcpus removed, so the installer boots on all cores (2 on Old 3DS, 4 on
# New 3DS) while the normal Android DTBs in linux/ keep their bootargs.  The
# installer copy also gets the CPU1 SGI-EOI fix (patch-firm-loader-smp-eoi.py)
# without which no second core ever answers an IPI.  The normal Cyano3DS.firm
# and linux/initramfs.cpio.gz are not touched.
#
# The ext4 images are blocked (multi-member) gzip with a .idx sidecar, so
# the installer can inflate members in parallel on all cores; the .gz alone
# remains a standard gzip stream for the single-stream fallback path.
#
# Requirements: arm-linux-gnueabi-gcc, arm-none-eabi-gcc, mke2fs, cpio,
#               gzip, firmtool (the venv made by build-loader.sh), and a
#               normal build in <out> (zImage, initramfs, android/system.img).

set -euo pipefail

SRC="${1:-${SRC:-${ARM9FW:-}}}"
[ -n "$SRC" ] || { echo "error: set SRC or pass src-dir as arg 1" >&2; exit 1; }
OUT="${2:-$(cd "$(dirname "$0")/../.." && pwd)/out}"
PORT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$PORT/.." && pwd)"
# Partition/filesystem size.  EXT4_MIB is the default the installer menu
# highlights; EXT4_SIZES lists every size it offers and ships an image for, so
# the user picks the partition size on the console.  The default is per flavor:
# the CM7 system needs ~121 MiB and a useful /data, while CM6's /system is
# ~72 MiB and the Old 3DS is the memory/space-constrained console.
EXT4_MIB="${EXT4_MIB:-}"
EXT4_SIZES="${EXT4_SIZES:-192 256 320 384 512 768 1024}"

# Android flavor.  CM6 is the Old 3DS (CTR): its own system image, initramfs,
# old-3DS loader (always nintendo3ds_ctr.dtb) and output names, so a CM6
# installer directory never mixes with the CM7 one.
ANDROID_FLAVOR="${ANDROID_FLAVOR:-cm7}"
case "$ANDROID_FLAVOR" in
	cm6)
		ANDROID_NAME="Android 2.2 (CyanogenMod 6)"
		INST="$OUT/cm6-installer"
		INITRAMFS="${INITRAMFS:-$OUT/cm6-dist/initramfs.cpio.gz}"
		SYSTEM_IMG="$OUT/cm6/android/system.img"
		SYSTEM_HINT="build the CM6 system image (build-cm6-source.sh)"
		LOADER="$SRC/firm_linux_loader-old3ds"
		LOADER_HINT="run build-loader.sh (it builds the old-3DS loader by default)"
		BUILD="$SRC/firm_linux_loader-old3ds-installer"
		INSTALL_FIRM="$OUT/Cyano3DS-Install-CM6.firm"
		EXT4_MIB="${EXT4_MIB:-384}"
		;;
	*)
		ANDROID_FLAVOR=cm7
		ANDROID_NAME="Android 2.3.7 (CyanogenMod 7.2)"
		INST="$OUT/installer"
		INITRAMFS="${INITRAMFS:-$OUT/initramfs.cpio.gz}"
		SYSTEM_IMG="$OUT/android/system.img"
		SYSTEM_HINT="build the CM7 system image"
		LOADER="$SRC/firm_linux_loader"
		LOADER_HINT="run build-loader.sh"
		BUILD="$SRC/firm_linux_loader-installer"
		INSTALL_FIRM="$OUT/Cyano3DS-Install.firm"
		EXT4_MIB="${EXT4_MIB:-512}"
		;;
esac

die() { echo "FATAL: $*" >&2; exit 1; }
say() { printf '\n==> %s\n' "$*"; }

case "$EXT4_MIB" in
	''|*[!0-9]*) die "EXT4_MIB must be a number of MiB (got '$EXT4_MIB')" ;;
esac
[ "$EXT4_MIB" -ge 192 ] && [ "$EXT4_MIB" -le 65536 ] || \
	die "EXT4_MIB=$EXT4_MIB is outside the supported 192..65536 MiB"

# Normalise EXT4_SIZES: numbers only, in range, no duplicates, and always
# contains the default (otherwise the menu could not offer it).
NORM=""
for S in $EXT4_SIZES; do
	case "$S" in
		''|*[!0-9]*) die "EXT4_SIZES must be MiB numbers (got '$S')" ;;
	esac
	[ "$S" -ge 192 ] && [ "$S" -le 65536 ] || \
		die "EXT4_SIZES=$S is outside the supported 192..65536 MiB"
	case " $NORM " in *" $S "*) continue ;; esac
	NORM="$NORM $S"
done
case " $NORM " in *" $EXT4_MIB "*) ;; *) NORM="$EXT4_MIB $NORM" ;; esac
EXT4_SIZES="${NORM# }"

[ -f "$OUT/zImage" ] || die "$OUT/zImage is missing (run build-kernel.sh)"
[ -f "$INITRAMFS" ] || die "$INITRAMFS is missing (run mkinitramfs.sh)"
[ -f "$SYSTEM_IMG" ] || die "$SYSTEM_IMG is missing ($SYSTEM_HINT)"
[ -f "$PORT/installer/init.sh" ] || die "port/installer/init.sh is missing"
[ -f "$PORT/installer/ctr-part.c" ] || die "port/installer/ctr-part.c is missing"
[ -f "$PORT/installer/install-progress.c" ] || \
	die "port/installer/install-progress.c is missing"
[ -f "$PORT/installer/install-menu.c" ] || \
	die "port/installer/install-menu.c is missing"
[ -f "$PORT/installer/partmgr.c" ] || \
	die "port/installer/partmgr.c is missing"
command -v arm-linux-gnueabi-gcc >/dev/null || die "arm-linux-gnueabi-gcc is not on PATH"
command -v mke2fs >/dev/null || die "mke2fs is not on PATH"
command -v cpio >/dev/null || die "cpio is not on PATH"
[ -x "$PORT/../tools/busybox-armel" ] || \
	die "$PORT/../tools/busybox-armel is missing (run mkinitramfs.sh first; it builds the static busybox)"

mkdir -p "$INST"
ROOT="$(mktemp -d)"
trap 'rm -rf "$ROOT"' EXIT
chmod 0755 "$ROOT"
mkdir -p "$ROOT/bin" "$ROOT/dev" "$ROOT/proc" "$ROOT/sys" \
	 "$ROOT/tmp" "$ROOT/mnt/sd" "$ROOT/mnt/ext4" \
	 "$ROOT/mnt/system" "$ROOT/mnt/data"

say "installer initramfs"
# The installer /init is shared by both flavors; the default size and the list
# of offered sizes are the only build-time substitutions (the same values used
# for the ext4-*.img.gz files, so a menu entry can never point at a missing
# or differently sized image).
sed -e "s/@@EXT4_MIB@@/$EXT4_MIB/g" \
    -e "s/@@EXT4_SIZES@@/$EXT4_SIZES/g" \
    "$PORT/installer/init.sh" > "$ROOT/init"
chmod 0755 "$ROOT/init"
grep -q '@@EXT4' "$ROOT/init" && die "installer init.sh still has @@EXT4 placeholders"
grep -q "EXT4_MIB=$EXT4_MIB" "$ROOT/init" || die "installer init.sh has the wrong EXT4_MIB"
grep -q "EXT4_SIZES=\"$EXT4_SIZES\"" "$ROOT/init" || \
	die "installer init.sh has the wrong EXT4_SIZES"
install -m 0755 "$PORT/../tools/busybox-armel" "$ROOT/bin/busybox"
# busybox is a multi-call binary; the installer needs these applets.  Keep the
# list explicit: a symlink to a missing applet fails at the worst moment.
for a in sh ash mount umount mkdir cat echo sleep sync poweroff reboot \
	 partprobe mknod blockdev gzip gunzip dd cp mv rm chmod chown \
	 date uname test [ ls kill sha256sum awk cut tr wc grep sed stat head tail; do
	ln -sf busybox "$ROOT/bin/$a"
done
arm-linux-gnueabi-gcc -static -Os -s -Wall -Wextra \
	-o "$ROOT/bin/ctr-part" "$PORT/installer/ctr-part.c"
chmod 0755 "$ROOT/bin/ctr-part"
# Progress/zero-skip writer for the long steps (see install-progress.c).
arm-linux-gnueabi-gcc -static -Os -s -Wall -Wextra \
	-o "$ROOT/bin/install-progress" "$PORT/installer/install-progress.c"
chmod 0755 "$ROOT/bin/install-progress"
# Console prompts: size chooser, boot mode, partition-manager menu and
# destructive-action confirmations (see install-menu.c).
arm-linux-gnueabi-gcc -static -Os -s -Wall -Wextra \
	-o "$ROOT/bin/install-menu" "$PORT/installer/install-menu.c"
chmod 0755 "$ROOT/bin/install-menu"
# Partition-manager inspection and FAT32 restore helper (see partmgr.c).
arm-linux-gnueabi-gcc -static -Os -s -Wall -Wextra \
	-o "$ROOT/bin/partmgr" "$PORT/installer/partmgr.c"
chmod 0755 "$ROOT/bin/partmgr"

( cd "$ROOT" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 ) \
	> "$INST/initramfs.cpio.gz"
SZ=$(stat -c%s "$INST/initramfs.cpio.gz")
[ "$SZ" -lt $((8 * 1024 * 1024)) ] || \
	die "installer initramfs is ${SZ} bytes; firm_linux_loader only reserves 8 MiB"

say "empty ext4 filesystems (${EXT4_SIZES} MiB; default ${EXT4_MIB})"
rm -f "$INST"/ext4*.img "$INST"/ext4*.img.gz "$INST"/ext4*.img.gz.idx "$INST/SHA256SUMS"
for S in $EXT4_SIZES; do
	IMG="$INST/ext4-$S.img"
	truncate -s "${S}M" "$IMG"
	# Linux 5.11 (the port's kernel) does not know orphan_file/metadata_csum_seed.
	# Keep the image 32-bit and conservative so it also mounts on older kernels.
	mke2fs -q -t ext4 -F -L CYANO3DS -m 0 -b 4096 \
		-O ^orphan_file,^metadata_csum_seed,^64bit "$IMG"
	# Blocked gzip: independent members + index, inflatable in parallel on
	# the installer cores.  Still one valid .gz stream (see blocked-gzip.py).
	python3 "$PORT/scripts/blocked-gzip.py" "$IMG" \
		"$INST/ext4-$S.img.gz" "$INST/ext4-$S.img.gz.idx"
	rm -f "$IMG"
done
# Backwards compatibility with an /init or a card flag that names ext4.img.gz:
# a copy of the default, not a symlink (FAT has no symlinks).
cp "$INST/ext4-$EXT4_MIB.img.gz" "$INST/ext4.img.gz"
cp "$INST/ext4-$EXT4_MIB.img.gz.idx" "$INST/ext4.img.gz.idx"
cp "$INITRAMFS" "$INST/production-initramfs.cpio.gz"

# ---------------------------------------------------------------------------
# Installer DTBs: copies of the built DTBs with maxcpus removed from
# /chosen/bootargs, so the installer FIRM boots every core the SCU reports
# (the kernel is already SMP-capable; busybox/glibc need no TLS work).  The
# normal linux/*.dtb are left exactly as build-kernel.sh produced them, so
# the Android fallback (pre-rebuild image, maxcpus=1) is unaffected.  Ship
# both families: the loader picks by console, and a card made for one model
# may be moved to the other.
# ---------------------------------------------------------------------------
say "installer DTBs (all cores; maxcpus removed)"
command -v fdtput >/dev/null || \
	die "fdtput is not on PATH (apt: device-tree-compiler) - needed for the installer DTBs"
for t in ktr ctr; do
	[ -f "$OUT/nintendo3ds_$t.dtb" ] || \
		die "$OUT/nintendo3ds_$t.dtb is missing (run build-kernel.sh)"
	cp "$OUT/nintendo3ds_$t.dtb" "$INST/nintendo3ds_$t.dtb"
	fdtput -t s "$INST/nintendo3ds_$t.dtb" /chosen bootargs \
		"fbcon=rotate:1 fbcon=font:VGA8x8 consoleblank=0" || \
		die "fdtput failed on $INST/nintendo3ds_$t.dtb"
done

# ---------------------------------------------------------------------------
# Checksums.  Paths are relative to the card root, so the installer can run
# `sha256sum` on exactly the file the user put there.  This catches a corrupt
# copy and - more often - a card assembled from two different releases (a new
# ext4 image with an old system.img, or a stale zImage next to the new one).
# ---------------------------------------------------------------------------
say "checksums (SHA256SUMS)"
SUMS="$INST/SHA256SUMS"
: > "$SUMS"
add_sum()
{
	[ -f "$2" ] || return 0
	printf '%s  %s\n' "$(sha256sum "$2" | cut -d' ' -f1)" "$1" >> "$SUMS"
}
for S in $EXT4_SIZES; do
	add_sum "installer/ext4-$S.img.gz" "$INST/ext4-$S.img.gz"
	add_sum "installer/ext4-$S.img.gz.idx" "$INST/ext4-$S.img.gz.idx"
done
add_sum installer/ext4.img.gz "$INST/ext4.img.gz"
add_sum installer/ext4.img.gz.idx "$INST/ext4.img.gz.idx"
add_sum installer/nintendo3ds_ktr.dtb "$INST/nintendo3ds_ktr.dtb"
add_sum installer/nintendo3ds_ctr.dtb "$INST/nintendo3ds_ctr.dtb"
add_sum installer/production-initramfs.cpio.gz \
	"$INST/production-initramfs.cpio.gz"
add_sum android/system.img "$SYSTEM_IMG"
add_sum android/data.img "$(dirname "$SYSTEM_IMG")/data.img"
add_sum linux/zImage "$OUT/zImage"
case "$ANDROID_FLAVOR" in
	cm6) add_sum linux/nintendo3ds_ctr.dtb "$OUT/nintendo3ds_ctr.dtb" ;;
	*)   add_sum linux/nintendo3ds_ktr.dtb "$OUT/nintendo3ds_ktr.dtb" ;;
esac
cat "$SUMS" | sed 's/^/  /'

say "installer FIRM"
[ -d "$LOADER" ] || die "$LOADER is missing ($LOADER_HINT)"
export PATH="$SRC/.venv-firmtool/bin:$PATH"
command -v firmtool >/dev/null || die "firmtool is not on PATH (run build-loader.sh)"
command -v arm-none-eabi-gcc >/dev/null || die "arm-none-eabi-gcc is not on PATH"
# A relocated Debian toolchain does not find its newlib specs from the
# configured /usr prefix.  Point -B at the specs.
CCDIR="$(dirname "$(command -v arm-none-eabi-gcc)")"
NEWLIB="$CCDIR/../lib/arm-none-eabi/newlib"
[ -f "$NEWLIB/nano.specs" ] || die "cannot find nano.specs under $NEWLIB"
export CC="arm-none-eabi-gcc -B$NEWLIB"
rm -rf "$BUILD"
cp -a "$LOADER" "$BUILD"
sed -i 's|^#define INITRAMFS_FILENAME.*|#define INITRAMFS_FILENAME   "installer/initramfs.cpio.gz"|' \
	"$BUILD/common/linux_config.h"
grep -q '"installer/initramfs.cpio.gz"' "$BUILD/common/linux_config.h" || \
	die "could not patch the installer initramfs path"
# Installer DTBs (all cores) live next to the installer initramfs, not in
# linux/, so the production Android bootargs are untouched.
sed -i 's|"linux/nintendo3ds_ctr.dtb"|"installer/nintendo3ds_ctr.dtb"|' \
	"$BUILD/common/linux_config.h"
sed -i 's|"linux/nintendo3ds_ktr.dtb"|"installer/nintendo3ds_ktr.dtb"|' \
	"$BUILD/common/linux_config.h"
grep -q '"installer/nintendo3ds_ktr.dtb"' "$BUILD/common/linux_config.h" || \
	die "could not patch the installer DTB path"
# CPU1 SGI EOI: without it the secondaries never answer IPIs (no SMP at all).
python3 "$PORT/scripts/patch-firm-loader-smp-eoi.py" "$BUILD"
make -C "$BUILD" clean >/dev/null 2>&1 || true
make -C "$BUILD"
[ -f "$BUILD/firm_linux_loader.firm" ] || die "installer FIRM was not produced"
cp "$BUILD/firm_linux_loader.firm" "$INST/Cyano3DS-Install.firm"
cp "$INST/Cyano3DS-Install.firm" "$INSTALL_FIRM"

cat > "$INST/README.txt" <<TXT
Cyano3DS SD-card installer - $ANDROID_NAME
==========================================================

Copy this whole directory to the root of the SD card's FAT32 partition as
\`installer/\` (rename it if your build output called it cm6-installer), and
copy the installer FIRM next to it.  Keep the normal Cyano3DS FIRM, \`linux/\`
and \`android/\` directories in place.

  CM7 (New 3DS):  \`Cyano3DS-Install.firm\`
  CM6 (Old 3DS):  \`Cyano3DS-Install-CM6.firm\`

Boot that installer FIRM once from fastboot3DS (Boot from file..., or make a
temporary boot slot).  The top screen shows the installer log.

The installer FIRM loads installer/nintendo3ds_{ktr,ctr}.dtb - copies of the
device trees with maxcpus removed - so the installer itself runs on all
cores (2 on Old 3DS, 4 on New 3DS; look for "Brought up 2/4 CPUs" in the
kernel log).  The normal linux/*.dtb used by Cyano3DS.firm are not changed
by the installer.  The ext4 images are parallel-decompressed member by
member on those cores.

Before anything on the card is touched, the installer lists the ext4 sizes it
ships (${EXT4_SIZES} MiB; default ${EXT4_MIB}) and asks which one to use:

  UP/DOWN   choose a size     (D-pad; LEFT/RIGHT work too)
  A         use the highlighted size
  B         use the default (${EXT4_MIB} MiB)
  no key    the default after 30 seconds

It then shows the chosen size and asks whether to install at all:

  A         install (repartition the card)
  B         cancel - nothing on the card is changed
  no key    also cancels after 30 seconds

Choose with care: A on that question is the only step that repartitions the
card, and a timeout deliberately does not go ahead.  A re-run (ext4 partition
already present) asks "Update Android on this card?" and says that /system is
refreshed while /data is kept.  Automation can skip the question with a file
CYANO3DS/install-yes.

Smaller leaves more FAT32 space for games and photos and less room for apps
and settings; larger is the other way round.  To skip the size prompt
(automation, or a fixed-size card) put the number in CYANO3DS/install-size,
e.g. "512".

The top screen shows numbered steps (5 on a fresh card, 4 when re-running an
installed one) and a live line for the two long steps
(\`ext4 42% 161M/${EXT4_MIB}M 8M/s eta 2m10s\`, then \`system 61% 37/61M eta 12s\`), so a
silent screen means
a real hang, and the eta is measured from the average rate.  The whole thing
takes a few minutes, not half an hour.

Before partitioning, the installer asks whether to check the card against
installer/SHA256SUMS (A = check, B = skip, no key = check):

  A         verify the release files
  B         skip (faster; bring-up cards only)

The check reads the chosen ext4 image, production-initramfs.cpio.gz,
android/system.img and, when the release has them, android/data.img,
linux/zImage and the device tree.  On the 268 MHz ARM11 hashing system.img
alone is the slowest step, hence the question.  A mismatch stops the install
before the card is changed, which usually means the card was put together from
two different releases.  The checksums detect a bad copy, not tampering.  A
card that must not ask (automation, deliberately modified bring-up images) can
skip the check with a file CYANO3DS/install-skip-verify.

The installer:
  * shrinks the FAT32 partition in place (it never moves file data) and adds
    the chosen ext4 partition after it;
  * writes the matching ext4 filesystem there (only the blocks that are not
    zero; create CYANO3DS/install-full-write on the card to write every byte);
  * copies android/system.img into /system and creates /data;
  * installs this directory's production-initramfs.cpio.gz as
    linux/initramfs.cpio.gz;
  * powers off.

Then boot the normal Cyano3DS FIRM.  On later boots /data is the ext4
partition, so settings and installed apps survive a power cut.  The FAT
partition stays first, so the 3DS and fastboot3DS still see it as the SD card.

This release boots Android only from that ext4 partition: without it the top
screen explains how to run the installer and powers off (the old FAT-image
boot is still available for bring-up with a file CYANO3DS/allow-fat-boot, but
/data is RAM there and is lost on power-off).

A re-run keeps /data and refreshes /system.  The installer refuses to shrink
if a file lives in the part that would be cut off, or if less than 512 MiB
would remain free on FAT; free space and run it again.

Partition manager: press B at the first prompt ("Boot which mode?") or put an
empty CYANO3DS/partition-manager file on the card to enter it directly.  It
prints the card size, MBR entries, FAT32 free space, ext4 size/usage and the
read-only ext4 check result, then offers:

  Verify card checksums       check every file in installer/SHA256SUMS
  Refresh /system             update /system, keep /data (the normal update path)
  Check ext4 (read-only)      superblock + group descriptors; nothing written
  Wipe / reformat ext4        erase /system and /data, reinstall both
  Recreate ext4 at size       choose a shipped size, delete + recreate ext4
  Delete ext4 partition      remove ext4 and restore FAT32 to the full card
  Power off

UP/DOWN choose, A runs the highlighted action, B or a timeout exits.  Every
destructive action asks for its own A confirmation and times out to "cancel".
Data-preserving ext4 grow/shrink is not supported: wipe, recreate and delete
lose /data.  The on-device check is read-only; for a full e2fsck -fn / -fy,
copy the card or partition 2 to a PC.  Log: CYANO3DS/partmgr.log.

Log: CYANO3DS/install.log on the FAT partition.
TXT

say "done"
find "$INST" -maxdepth 1 -type f -printf '  %-36f %10s bytes\n' | sort
