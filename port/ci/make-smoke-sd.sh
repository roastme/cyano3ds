#!/bin/bash
# make-smoke-sd.sh - build or inspect the FAT32 SD image for 3Beans boot smoke.
#
# 3Beans' --sd-folder/--sd-overlay virtual FAT bridge can leave the guest SD
# card undetected (guest /init prints "SD device: none" and powers off at 20 s).
# A real FAT32 image passed with --sd makes the card behave like a physical SD
# card while still using only synthetic boot ROMs (no Nintendo blobs).
#
# Usage:
#   make-smoke-sd.sh --card DIR --img FILE [--mib 1024]
#       Create a FAT32 image from a staged card tree.
#   make-smoke-sd.sh --img FILE --extract DIR
#       Copy guest-written CYANO3DS/ logs and text files back out of the image
#       after emulation (3Beans --sd is a plain file image, so there is no
#       --sd-commit virtual-SD overlay).
#
# Requires: dosfstools (mkfs.vfat) and mtools (mcopy, mdir).

set -euo pipefail

CARD=""
IMG=""
EXTRACT=""
MIB=1024

die() { printf 'FATAL: %s\n' "$*" >&2; exit 1; }
say() { printf '\n==> %s %s\n' "$(date -u +%FT%TZ)" "$*"; }

while [ "$#" -gt 0 ]; do
	case "$1" in
		--card)    CARD="${2:-}"; shift 2 ;;
		--img)     IMG="${2:-}"; shift 2 ;;
		--extract) EXTRACT="${2:-}"; shift 2 ;;
		--mib)     MIB="${2:-}"; shift 2 ;;
		-h|--help) sed -n '2,22p' "$0"; exit 0 ;;
		*)         die "unknown argument: $1" ;;
	esac
done

[ -n "$IMG" ] || die "--img is required"
case "$MIB" in
	''|*[!0-9]*) die "--mib must be a positive integer (got '$MIB')" ;;
esac
[ "$MIB" -gt 0 ] || die "--mib must be a positive integer"
for tool in mkfs.vfat mcopy mdir truncate; do
	command -v "$tool" >/dev/null || die "$tool is required (install dosfstools mtools)"
done

if [ -n "$EXTRACT" ]; then
	[ -f "$IMG" ] || die "SD image not found: $IMG"
	[ -z "$CARD" ] || die "--card and --extract are mutually exclusive"
	mkdir -p "$EXTRACT"
	if mdir -i "$IMG" ::CYANO3DS >/dev/null 2>&1; then
		mcopy -s -o -i "$IMG" ::CYANO3DS "$EXTRACT/"
		say "extracted guest CYANO3DS/ from $(basename "$IMG") into $EXTRACT"
	else
		say "no CYANO3DS/ directory in $(basename "$IMG"); nothing to extract"
	fi
	exit 0
fi

[ -n "$CARD" ] || die "--card or --extract is required"
[ -d "$CARD" ] || die "staged card directory not found: $CARD"
shopt -s nullglob
entries=( "$CARD"/* )
shopt -u nullglob
[ "${#entries[@]}" -gt 0 ] || die "staged card directory is empty: $CARD"

say "create ${MIB} MiB FAT32 SD image $IMG"
rm -f "$IMG"
truncate -s "${MIB}M" "$IMG"
mkfs.vfat -F 32 -n CYANO3DS "$IMG" >/dev/null
mcopy -s -i "$IMG" "${entries[@]}" ::
mdir -i "$IMG" ::CYANO3DS/allow-fat-boot >/dev/null \
	|| die "CYANO3DS/allow-fat-boot missing from $IMG"
say "staged $(basename "$IMG") from $CARD"
