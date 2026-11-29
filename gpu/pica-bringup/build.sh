#!/bin/bash
# build.sh - build the standalone linux-3ds + PICA200 bring-up FIRM
#
# Produces, in pica/dist/:
#   zImage                     kernel (ctr_pica built in)
#   nintendo3ds_ctr.dtb        Old 3DS / XL / 2DS
#   nintendo3ds_ktr.dtb        New 3DS / XL / 2DS XL
#   initramfs.cpio.gz          busybox + pica-smoke + dbgcon + osk
#   arm9linuxfw.bin            ARM9 SD/PXI bridge (reused, see below)
#   firm_linux_loader.firm     the FIRM payload for fastboot3DS / 3Beans
#   sd.img                     FAT card image with linux/ populated
#
# Everything that the FIRM needs comes from the SD image: the loader only
# reads zImage/dtb/initramfs from the card.
#
# Usage: build.sh [--no-kernel]   (--no-kernel reuses the current zImage)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
KD="$(cd "$HERE/../linux" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT="$HERE/dist"
DIST="$ROOT/out"
CROSS="${CROSS_COMPILE:-arm-linux-gnueabi-}"
JOBS="${JOBS:-$(nproc)}"

say() { printf '\n==> %s\n' "$*"; }
die() { echo "error: $*" >&2; exit 1; }

BUILD_KERNEL=1
[ "${1:-}" = "--no-kernel" ] && BUILD_KERNEL=0

[ -f "$KD/Makefile" ] || die "no kernel tree at $KD"
command -v "${CROSS}gcc" >/dev/null || die "${CROSS}gcc not found"

mkdir -p "$OUT"

# ---------------------------------------------------------------------------
say "kernel config"
# The committed defconfig is the source of truth for the platform; the GPU
# bring-up options are added on top and saved for review.
cd "$KD"
[ -f .config ] || make ARCH=arm CROSS_COMPILE="$CROSS" nintendo3ds_defconfig
./scripts/config \
	--enable CTR_PICA \
	--enable CTR_LCD_FB \
	--enable FB --enable FRAMEBUFFER_CONSOLE \
	--enable FB_CFB_FILLRECT --enable FB_CFB_COPYAREA --enable FB_CFB_IMAGEBLIT \
	--enable DEVMEM
make ARCH=arm CROSS_COMPILE="$CROSS" olddefconfig >/dev/null
grep -q '^CONFIG_CTR_PICA=y' .config || die "CONFIG_CTR_PICA did not stick"
cp .config "$OUT/config.pica"
make ARCH=arm CROSS_COMPILE="$CROSS" savedefconfig >/dev/null
cp defconfig "$OUT/defconfig.pica"
echo "    config saved to $OUT/config.pica and defconfig.pica"

# ---------------------------------------------------------------------------
say "pica-smoke (armel, static)"
"${CROSS}gcc" -O2 -Wall -Wextra -static \
	-I"$KD/drivers/platform/nintendo3ds" \
	-o "$OUT/pica-smoke" "$HERE/pica-smoke.c"
file "$OUT/pica-smoke" | sed 's/^/    /'

# ---------------------------------------------------------------------------
say "initramfs"
IR="$OUT/initramfs"
rm -rf "$IR"
mkdir -p "$IR"/{bin,dev,proc,sys,tmp,mnt,etc}
chmod 0755 "$IR"

# busybox, dbgcon and osk are reused from the existing linux-3ds build; they
# are static armel binaries and rebuilding them is not part of this work.
for f in "$DIST/initramfs/bin/busybox" "$ROOT/dbgcon/dbgcon" "$ROOT/osk/osk"; do
	[ -f "$f" ] || die "missing $f (build the linux-3ds initramfs/osk first)"
done
cp "$DIST/initramfs/bin/busybox" "$IR/bin/busybox"
cp "$ROOT/dbgcon/dbgcon" "$IR/bin/dbgcon"
cp "$ROOT/osk/osk" "$IR/bin/osk"
cp "$OUT/pica-smoke" "$IR/bin/pica-smoke"
# optional: citro3d/NovaGL bring-up binaries from work/gpu-overnight
for extra in "$HERE/../../work/gpu-overnight/out/tri" "$HERE/../../work/gpu-overnight/out/gltest" "$HERE/../../work/gpu-overnight/out/gtex" "$HERE/../../work/gpu-overnight/out/gand"; do
	[ -f "$extra" ] && cp "$extra" "$IR/bin/$(basename "$extra")"
done
cp "$HERE/init" "$IR/init"
chmod 0755 "$IR/init"

for a in sh mount umount ln ls cat echo sleep dmesg tee sync mkdir mknod \
	 chmod chown rm mv cp df stat true false grep tail head cut tr \
	 hexdump dd wc ps free kill pidof poweroff reboot basename dirname \
	 readlink sed test awk date sort nice timeout mountpoint; do
	ln -sf busybox "$IR/bin/$a"
done

( cd "$IR" && find . | cpio -o -H newc --quiet ) > "$OUT/initramfs.cpio"

# /init runs before devtmpfs is mounted, so a bare cpio has no /dev/console at
# all: the kernel's console_on_rootfs() then fails, registers ttynull and
# (5,1) swallows every byte userspace writes to the console -- the init runs
# completely blind.  gen_init_cpio can emit device nodes from a list, which
# cpio(1) cannot do without root.
GI="$KD/usr/gen_init_cpio"
if [ -x "$GI" ]; then
	cat > "$OUT/devnodes.list" <<-'EOF'
		dir /dev 0755 0 0
		nod /dev/console 0600 0 0 c 5 1
		nod /dev/null 0666 0 0 c 1 3
		nod /dev/tty 0666 0 0 c 5 0
		nod /dev/tty0 0600 0 0 c 4 0
	EOF
	"$GI" "$OUT/devnodes.list" >> "$OUT/initramfs.cpio"
else
	echo "    WARNING: no usr/gen_init_cpio, /dev/console will be missing"
fi
gzip -9 < "$OUT/initramfs.cpio" > "$OUT/initramfs.cpio.gz"
rm -f "$OUT/initramfs.cpio"
ls -l "$OUT/initramfs.cpio.gz" | sed 's/^/    /'

# ---------------------------------------------------------------------------
# The initramfs is embedded in the zImage, not fetched through the loader.
#
# firm_linux_loader copies linux/initramfs.cpio.gz to 0x27800000 and the DTS
# hardcodes the window as 0x27800000-0x28000000 (8 MiB), but the archive is
# only ~1.9 MiB.  The kernel therefore unwraps whatever boot11 left in the
# remaining 6 MiB: harmless zeros under 3Beans, non-zero FCRAM garbage on a
# console.  unpack_to_rootfs() then reports "junk at the end of compressed
# archive", and because /init is the last cpio entry it can be the one file
# that never gets written -- the box dead-ends in
#     Kernel panic - not syncing: No working init found. Try passing init=.
# With the archive inside the zImage that failure mode is gone entirely, and
# the DT initrd window is dropped below so the garbage is never touched.
if [ "$BUILD_KERNEL" = 1 ]; then
	./scripts/config --set-str INITRAMFS_SOURCE "$OUT/initramfs.cpio.gz"
	make ARCH=arm CROSS_COMPILE="$CROSS" olddefconfig >/dev/null
	grep -q '^CONFIG_INITRAMFS_SOURCE=' .config || die "INITRAMFS_SOURCE did not stick"
	say "kernel build (initramfs embedded)"
	make ARCH=arm CROSS_COMPILE="$CROSS" -j"$JOBS" zImage dtbs 2>&1 |
		grep -v -e 'orphan section' -e 'missing .note.GNU-stack' \
			-e 'deprecated and will be removed' -e 'RWX permissions' || true
fi

ZIMAGE="$KD/arch/arm/boot/zImage"
[ -f "$ZIMAGE" ] || die "no $ZIMAGE"
cp "$ZIMAGE" "$OUT/zImage"
cp "$KD/arch/arm/boot/dts/nintendo3ds_ctr.dtb" "$OUT/"
cp "$KD/arch/arm/boot/dts/nintendo3ds_ktr.dtb" "$OUT/"

# Drop the 8 MiB initrd window from our copies of the dtbs (the kernel-tree
# dts files are shared with the Android port, which still needs it).
for d in "$OUT"/nintendo3ds_*.dtb; do
	if command -v fdtput >/dev/null; then
		fdtput -d "$d" /chosen linux,initrd-start 2>/dev/null
		fdtput -d "$d" /chosen linux,initrd-end   2>/dev/null
	else
		echo "    WARNING: fdtput missing, initrd window left in $d"
	fi
done

# ---------------------------------------------------------------------------
say "loader firmware"
# firm_linux_loader/arm9linuxfw need arm-none-eabi-gcc + firmtool; reuse the
# known-good binaries from the last linux-3ds build instead of rebuilding.
cp "$DIST/arm9linuxfw.bin" "$OUT/"
cp "$DIST/firm_linux_loader.firm" "$OUT/"
ls -l "$OUT/firm_linux_loader.firm" "$OUT/arm9linuxfw.bin" | sed 's/^/    /'

# ---------------------------------------------------------------------------
say "SD card image"
SDIMG="$OUT/sd.img"
rm -f "$SDIMG"
dd if=/dev/zero of="$SDIMG" bs=1M count=160 status=none
mkfs.vfat -F 32 -n PICA3DS "$SDIMG" >/dev/null
mmd -i "$SDIMG" ::/linux
mcopy -i "$SDIMG" "$OUT/zImage" ::/linux/zImage
mcopy -i "$SDIMG" "$OUT/nintendo3ds_ctr.dtb" ::/linux/nintendo3ds_ctr.dtb
mcopy -i "$SDIMG" "$OUT/nintendo3ds_ktr.dtb" ::/linux/nintendo3ds_ktr.dtb
mcopy -i "$SDIMG" "$OUT/arm9linuxfw.bin" ::/linux/arm9linuxfw.bin
mcopy -i "$SDIMG" "$OUT/initramfs.cpio.gz" ::/linux/initramfs.cpio.gz
mmd -i "$SDIMG" ::/PICA
printf '%s\n' "${STAGE:-1}" > "$OUT/stage.txt"
mcopy -i "$SDIMG" "$OUT/stage.txt" ::/PICA/stage
mdir -i "$SDIMG" -/ :: | sed 's/^/    /'

say "done: $OUT"
