#!/bin/bash
# build-installer.sh - build the one-shot SD-card installer for Cyano3DS
#
# Usage: build-installer.sh [src-dir] [out-dir]
#        defaults: $HOME/p3ds/src  <repo>/out
#
# Produces <out>/installer/:
#   initramfs.cpio.gz                 the installer /init + busybox + ctr-part
#   ext4.img.gz                       empty 2 GiB ext4 filesystem
#   production-initramfs.cpio.gz      normal Cyano3DS boot stage
#   Cyano3DS-Install.firm             FIRM payload that loads installer/...
#   README.txt
#   Cyano3DS-Install.firm is also copied to <out>/.
#
# The installer FIRM is a copy of firm_linux_loader with only
# INITRAMFS_FILENAME changed to "installer/initramfs.cpio.gz".  The normal
# Cyano3DS.firm and linux/initramfs.cpio.gz are not touched.
#
# Requirements: arm-linux-gnueabi-gcc, arm-none-eabi-gcc, mke2fs, cpio,
#               gzip, firmtool (the venv made by build-loader.sh), and a
#               normal build in <out> (zImage, initramfs, android/system.img).

set -euo pipefail

SRC="${1:-$HOME/p3ds/src}"
OUT="${2:-$(cd "$(dirname "$0")/../.." && pwd)/out}"
PORT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$PORT/.." && pwd)"
INST="$OUT/installer"
EXT4_MIB="${EXT4_MIB:-2048}"
INITRAMFS="${INITRAMFS:-$OUT/initramfs.cpio.gz}"

die() { echo "FATAL: $*" >&2; exit 1; }
say() { printf '\n==> %s\n' "$*"; }

[ -f "$OUT/zImage" ] || die "$OUT/zImage is missing (run build-kernel.sh)"
[ -f "$INITRAMFS" ] || die "$INITRAMFS is missing (run mkinitramfs.sh)"
[ -f "$REPO/out/android/system.img" ] || \
	die "$REPO/out/android/system.img is missing (build the CM7 system image)"
[ -f "$PORT/installer/init.sh" ] || die "port/installer/init.sh is missing"
[ -f "$PORT/installer/ctr-part.c" ] || die "port/installer/ctr-part.c is missing"
[ -f "$PORT/installer/install-progress.c" ] || \
	die "port/installer/install-progress.c is missing"
command -v arm-linux-gnueabi-gcc >/dev/null || die "arm-linux-gnueabi-gcc is not on PATH"
command -v mke2fs >/dev/null || die "mke2fs is not on PATH"
command -v cpio >/dev/null || die "cpio is not on PATH"

mkdir -p "$INST"
ROOT="$(mktemp -d)"
trap 'rm -rf "$ROOT"' EXIT
chmod 0755 "$ROOT"
mkdir -p "$ROOT/bin" "$ROOT/dev" "$ROOT/proc" "$ROOT/sys" \
	 "$ROOT/tmp" "$ROOT/mnt/sd" "$ROOT/mnt/ext4" \
	 "$ROOT/mnt/system" "$ROOT/mnt/data"

say "installer initramfs"
install -m 0755 "$PORT/installer/init.sh" "$ROOT/init"
install -m 0755 "$PORT/../tools/busybox-armel" "$ROOT/bin/busybox"
# busybox is a multi-call binary; the installer needs these applets.  Keep the
# list explicit: a symlink to a missing applet fails at the worst moment.
for a in sh ash mount umount mkdir cat echo sleep sync poweroff reboot \
	 partprobe mknod blockdev gzip gunzip dd cp mv rm chmod chown \
	 date uname test [ ls kill; do
	ln -sf busybox "$ROOT/bin/$a"
done
arm-linux-gnueabi-gcc -static -Os -s -Wall -Wextra \
	-o "$ROOT/bin/ctr-part" "$PORT/installer/ctr-part.c"
chmod 0755 "$ROOT/bin/ctr-part"
# Progress/zero-skip writer for the long steps (see install-progress.c).
arm-linux-gnueabi-gcc -static -Os -s -Wall -Wextra \
	-o "$ROOT/bin/install-progress" "$PORT/installer/install-progress.c"
chmod 0755 "$ROOT/bin/install-progress"

( cd "$ROOT" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 ) \
	> "$INST/initramfs.cpio.gz"
SZ=$(stat -c%s "$INST/initramfs.cpio.gz")
[ "$SZ" -lt $((8 * 1024 * 1024)) ] || \
	die "installer initramfs is ${SZ} bytes; firm_linux_loader only reserves 8 MiB"

say "empty ext4 filesystem (${EXT4_MIB} MiB)"
rm -f "$INST/ext4.img" "$INST/ext4.img.gz"
truncate -s "${EXT4_MIB}M" "$INST/ext4.img"
# Linux 5.11 (the port's kernel) does not know orphan_file/metadata_csum_seed.
# Keep the image 32-bit and conservative so it also mounts on older kernels.
mke2fs -q -t ext4 -F -L CYANO3DS -m 0 -b 4096 \
	-O ^orphan_file,^metadata_csum_seed,^64bit "$INST/ext4.img"
gzip -9 -c "$INST/ext4.img" > "$INST/ext4.img.gz"
rm -f "$INST/ext4.img"
cp "$INITRAMFS" "$INST/production-initramfs.cpio.gz"

say "installer FIRM"
LOADER="$SRC/firm_linux_loader"
[ -d "$LOADER" ] || die "$LOADER is missing (run build-loader.sh once)"
export PATH="$SRC/.venv-firmtool/bin:$HOME/p3ds/local/usr/bin:$PATH"
command -v firmtool >/dev/null || die "firmtool is not on PATH (run build-loader.sh)"
command -v arm-none-eabi-gcc >/dev/null || die "arm-none-eabi-gcc is not on PATH"
# A relocated Debian toolchain (as under $HOME/p3ds/local/usr) does not find
# its newlib specs from the configured /usr prefix.  Point -B at the specs.
CCDIR="$(dirname "$(command -v arm-none-eabi-gcc)")"
NEWLIB="$CCDIR/../lib/arm-none-eabi/newlib"
[ -f "$NEWLIB/nano.specs" ] || die "cannot find nano.specs under $NEWLIB"
export CC="arm-none-eabi-gcc -B$NEWLIB"
BUILD="$SRC/firm_linux_loader-installer"
rm -rf "$BUILD"
cp -a "$LOADER" "$BUILD"
sed -i 's|^#define INITRAMFS_FILENAME.*|#define INITRAMFS_FILENAME   "installer/initramfs.cpio.gz"|' \
	"$BUILD/common/linux_config.h"
grep -q '"installer/initramfs.cpio.gz"' "$BUILD/common/linux_config.h" || \
	die "could not patch the installer initramfs path"
make -C "$BUILD" clean >/dev/null 2>&1 || true
make -C "$BUILD"
[ -f "$BUILD/firm_linux_loader.firm" ] || die "installer FIRM was not produced"
cp "$BUILD/firm_linux_loader.firm" "$INST/Cyano3DS-Install.firm"
cp "$INST/Cyano3DS-Install.firm" "$OUT/Cyano3DS-Install.firm"

cat > "$INST/README.txt" <<'TXT'
Cyano3DS SD-card installer
==========================

Copy this whole `installer/` directory and `Cyano3DS-Install.firm` to the root
of the SD card's FAT32 partition.  Keep the normal `Cyano3DS.firm`, `linux/`
and `android/` directories in place.

Boot `Cyano3DS-Install.firm` once from fastboot3DS (Boot from file..., or make
a temporary boot slot).  The top screen shows the installer log.

The top screen shows step 1/5 .. 5/5 and a live line for the two long steps
(`ext4 42% 861M/2048M 8M/s eta 2m10s`, then `system 61% 37/61M eta 12s`), so a
silent screen means
a real hang, and the eta is measured from the average rate.  The whole thing
takes a few minutes, not half an hour.

The installer:
  * shrinks the FAT32 partition in place (it never moves file data) and adds
    a 2 GiB ext4 partition after it;
  * writes an empty ext4 filesystem there (only the ~8 MiB that is not zero;
    create CYANO3DS/install-full-write on the card to write every byte);
  * copies android/system.img into /system and creates /data;
  * installs this directory's production-initramfs.cpio.gz as
    linux/initramfs.cpio.gz;
  * powers off.

Then boot the normal `Cyano3DS.firm`.  On later boots /data is the ext4
partition, so settings and installed apps survive a power cut.  The FAT
partition stays first, so the 3DS and fastboot3DS still see it as the SD card.

A re-run keeps /data and refreshes /system.  The installer refuses to shrink
if a file lives in the part that would be cut off, or if less than 512 MiB
would remain free on FAT; free space and run it again.

Log: CYANO3DS/install.log on the FAT partition.
TXT

say "done"
find "$INST" -maxdepth 1 -type f -printf '  %-36f %10s bytes\n' | sort
