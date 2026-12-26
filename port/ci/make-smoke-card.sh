#!/bin/bash
# make-smoke-card.sh - stage a canary release zip as a bootable CI SD card tree.
#
# Usage: make-smoke-card.sh --zip-dir DIR --flavor cm7|cm6 --out DIR
#
# The canary artifact from a "Canary zips" run holds both flavor zips plus
# SHA256SUMS. This script verifies the checksums, extracts the requested flavor,
# checks that its FIRM/initramfs match the flavor, and adds the two documented
# bring-up flags (CYANO3DS/allow-fat-boot and CYANO3DS/nopredexopt) so 3Beans
# can boot the card without an ext4 partition or a multi-hour first-boot dexopt.

set -euo pipefail

ZIP_DIR=""
FLAVOR=""
OUT=""

die() { printf 'FATAL: %s\n' "$*" >&2; exit 1; }
say() { printf '\n==> %s %s\n' "$(date -u +%FT%TZ)" "$*"; }

while [ "$#" -gt 0 ]; do
	case "$1" in
		--zip-dir) ZIP_DIR="${2:-}"; shift 2 ;;
		--flavor)  FLAVOR="${2:-}"; shift 2 ;;
		--out)     OUT="${2:-}"; shift 2 ;;
		-h|--help) sed -n '2,15p' "$0"; exit 0 ;;
		*)         die "unknown argument: $1" ;;
	esac
done

[ -n "$ZIP_DIR" ] && [ -d "$ZIP_DIR" ] || die "--zip-dir must be an existing directory"
case "$FLAVOR" in
	cm7) UPPER=CM7; ANDROID_VER='Android 2\.3'; DTB=nintendo3ds_ktr.dtb ;;
	cm6) UPPER=CM6; ANDROID_VER='Android 2\.2'; DTB=nintendo3ds_ctr.dtb ;;
	*)   die "--flavor must be cm7 or cm6 (got '${FLAVOR:-}')" ;;
esac
[ -n "$OUT" ] || die "--out is required"

say "verify canary artifact checksums"
( cd "$ZIP_DIR" && sha256sum -c SHA256SUMS ) \
	|| die "canary artifact SHA256SUMS verification failed"

shopt -s nullglob
zips=( "$ZIP_DIR/Cyano3DS-${UPPER}-"*.zip )
shopt -u nullglob
[ "${#zips[@]}" -eq 1 ] || die "expected one Cyano3DS-${UPPER}-*.zip in $ZIP_DIR, found ${#zips[@]}"
ZIP="${zips[0]}"
say "extract $(basename "$ZIP")"

rm -rf "$OUT"
mkdir -p "$OUT/CYANO3DS"
unzip -q "$ZIP" -d "$OUT"

for f in Cyano3DS.firm linux/zImage linux/initramfs.cpio.gz \
         "linux/$DTB" linux/arm9linuxfw.bin \
         android/system.img android/data.img; do
	[ -s "$OUT/$f" ] || die "canary zip is missing $f"
done

# Same FIRM/initramfs flavor consistency check as port/scripts/mksd.sh.
if grep -aq "linux/$DTB" "$OUT/Cyano3DS.firm"; then
	:
else
	die "$OUT/Cyano3DS.firm does not reference linux/$DTB (wrong flavor FIRM)"
fi
INIT_VER="$(zcat "$OUT/linux/initramfs.cpio.gz" 2>/dev/null \
	| cpio -i --to-stdout init 2>/dev/null \
	| grep -oE 'Android [0-9]+\.[0-9]+' | sed -n 1p || true)"
printf '%s' "$INIT_VER" | grep -qE "^${ANDROID_VER}$" \
	|| die "packed initramfs is '$INIT_VER', expected $ANDROID_VER for $FLAVOR"

# Bring-up flags for the emulator: FAT-only /data and skip the cold pre-dexopt
# pass. Neither flag is part of a release zip; they are created only here.
: > "$OUT/CYANO3DS/allow-fat-boot"
: > "$OUT/CYANO3DS/nopredexopt"

say "staged $FLAVOR card in $OUT (firm + DTB + $INIT_VER verified)"
