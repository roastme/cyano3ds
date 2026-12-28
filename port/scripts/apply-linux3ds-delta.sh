#!/bin/bash
# apply-linux3ds-delta.sh - install the linux-3ds platform port into a vanilla
#                           kernel tree (the base Cyano3DS builds on)
#
# Usage: apply-linux3ds-delta.sh [kernel-tree]
#        (or set KERNEL_TREE / KD; defaults to CWD)
#
# The Cyano3DS kernel is vanilla Linux 5.11.22 (tag v5.11.22) plus two layers:
#
#   1. the linux-3ds platform port (arch/arm/mach-ctr, the 13 drivers in
#      drivers/platform/nintendo3ds, the DTS files, nintendo3ds_defconfig and
#      a handful of hooks in arch/arm/Kconfig, arch/arm/Makefile,
#      arch/arm/boot/dts/Makefile, arch/arm/kernel/smp.c,
#      drivers/mfd/simple-mfd-i2c.c, drivers/platform/{Kconfig,Makefile},
#      MAINTAINERS) -- installed by THIS script from
#      port/kernel/patches/linux-3ds-port-5.11-rc2.delta.patch;
#   2. the Cyano3DS overlay -- installed by apply-kernel-port.sh.
#
# Order matters: this script, then apply-kernel-port.sh, then build-kernel.sh.
# The patch is the linux-3ds tree (master 7071ec29f) diffed against its real
# base, v5.11-rc2; it applies to pristine 5.11.22 with a single offset and no
# rejects (no 3-way merge, no blob lookup needed).
#
# It is idempotent: a tree that already has the port is left alone.

set -euo pipefail

if [ "$#" -gt 0 ]; then
	KD="$1"
elif [ -n "${KERNEL_TREE:-}" ]; then
	KD="$KERNEL_TREE"
elif [ -n "${KD:-}" ]; then
	:
else
	KD="."
fi
PORT="$(cd "$(dirname "$0")/.." && pwd)"   # <repo>/port
. "$PORT/pins.sh"
PATCH="$PORT/kernel/patches/linux-3ds-port-5.11-rc2.delta.patch"

say() { printf '\n==> %s\n' "$*"; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }

[ -f "$KD/Makefile" ] || die "no kernel tree at $KD"
[ -f "$PATCH" ] || die "missing $PATCH"
verify_sha256 "$PATCH" "$LINUX3DS_DELTA_PATCH_SHA256" "linux-3ds delta patch" \
	|| die "the delta patch does not match the pinned SHA-256 in port/pins.sh"

# Marker: a file the delta adds and nothing else creates.
if [ -f "$KD/drivers/platform/nintendo3ds/ctr_gpio.c" ] &&
   [ -f "$KD/arch/arm/mach-ctr/main_ctr.c" ]; then
	say "linux-3ds port already present in $KD"
	cd "$KD"
	make -s kernelversion 2>/dev/null | sed 's/^/    kernel: /' || true
	exit 0
fi

say "1/2 checking the base version"
cd "$KD"
base="$(make -s kernelversion 2>/dev/null || true)"
case "$base" in
5.11.22|5.11.22-*)
	;;
*)
	printf '    warning: kernel reports "%s", expected 5.11.22\n' "$base" >&2
	printf '    the delta is a 5.11-rc2 -> 5.11.22 patch and may not apply\n' >&2
	;;
esac

say "2/2 applying the linux-3ds platform delta"
patch -p1 --forward --batch --no-backup-if-mismatch \
	--fuzz=0 < "$PATCH" 2>&1 | sed 's/^/    /'

say "done - now run apply-kernel-port.sh $KD"
