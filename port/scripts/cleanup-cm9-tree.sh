#!/bin/bash
# cleanup-cm9-tree.sh - remove only the stale CM9 (ICS 4.0.4) tree state that
#                      can actually break the cm_nintendo3ds product config.
#
# Fork of cleanup-cm7-tree.sh, narrowed to what is present in this ics checkout:
#
#   * build/core/config.mk:134 globs device/*/$(TARGET_DEVICE)/BoardConfig.mk;
#     only a SECOND nintendo3ds device directory could collide with ours.
#     device/generic, device/google, device/sample and device/ti are normal
#     AOSP trees and are kept (CM7's blanket deletion would be wrong here).
#   * ICS has no vendor/cyanogen/ and no vendor/cm/products/.  The product is
#     registered by device/nintendo/nintendo3ds/AndroidProducts.mk and the
#     vendor/cm/config/*.mk files are inherited by cm_nintendo3ds.mk, so there
#     is no vendor product list to trim; deleting those files breaks the build.
#   * vendor/cm/vendorsetup.sh fetches the whole CyanogenMod hudson combo list
#     from the network.  Those combos do not describe this tree; keep only
#     cm_nintendo3ds-userdebug (apply-cm9-device.sh appends it).
#   * vendor/cm/config/common.mk's missing Term.apk is fixed by
#     apply-cm9-device.sh; this script must not duplicate that patch.
#
# Usage:
#   bash port/scripts/cleanup-cm9-tree.sh [--dry-run] [CM9_DIR]
#   CM9_DIR=$HOME/cm9/cm9-mnt/cm9-src bash port/scripts/cleanup-cm9-tree.sh --dry-run
#
# Run after `repo sync` and before `apply-cm9-device.sh`.  --dry-run prints
# every intended change without touching the tree.  Ordinary runs are
# idempotent.  This script never writes to the device tree itself.

set -euo pipefail

CM9_DIR="${CM9_DIR:-$HOME/cm9/cm9-mnt/cm9-src}"
DRY=0

for arg in "$@"; do
	case "$arg" in
		--dry-run) DRY=1 ;;
		--help|-h)
			cat <<'EOF'
usage: bash port/scripts/cleanup-cm9-tree.sh [--dry-run] [CM9_DIR]
  --dry-run  print intended changes, change nothing
  CM9_DIR    ICS source tree (default $HOME/cm9/cm9-mnt/cm9-src)
EOF
			exit 0 ;;
		-*) echo "error: unknown option '$arg' (try --help)" >&2; exit 2 ;;
		*) CM9_DIR="$arg" ;;
	esac
done

if [ ! -d "$CM9_DIR/device" ] || [ ! -d "$CM9_DIR/vendor/cm" ]; then
	echo "error: $CM9_DIR is not a CM9 (ICS) tree (device/ or vendor/cm/ missing)" >&2
	exit 1
fi
cd "$CM9_DIR"

say() { printf '\n==> %s\n' "$*"; }
die() { echo "error: $*" >&2; exit 1; }

act() {	# act <command> [args...] - honour --dry-run
	if [ "$DRY" -eq 1 ]; then
		echo "    [dry-run] $*"
	else
		"$@"
	fi
}

say "1/4  device trees colliding with device/nintendo/nintendo3ds"
# config.mk:134 resolves TARGET_DEVICE with device/*/nintendo3ds/BoardConfig.mk.
# Only a duplicate in another vendor tree can change which BoardConfig wins.
collisions=0
for d in device/*/nintendo3ds/; do
	[ -d "$d" ] || continue
	case "$d" in
		device/nintendo/nintendo3ds/)
			echo "    keep $d (ours)" ;;
		*)
			echo "    stale duplicate: $d"
			act rm -rf "$d"
			collisions=$((collisions+1))
			;;
	esac
done
[ "$collisions" -eq 0 ] && echo "    nothing to do (no other nintendo3ds device tree)"

say "2/4  vendor product lists"
# No vendor/cm/products/ and no vendor/cyanogen/ exist in the ics tree.
# cm_nintendo3ds.mk inherits common_full_phone.mk, which inherits common.mk;
# common.mk includes themes_common.mk and cm_audio.mk.  Leave all of them.
for f in common.mk common_full_phone.mk themes_common.mk cm_audio.mk; do
	[ -f "vendor/cm/config/$f" ] || die "vendor/cm/config/$f is missing - fix the tree before continuing"
done
echo "    nothing to do (products live in device/*/AndroidProducts.mk; keep vendor/cm/config/*.mk)"

say "3/4  vendor/cm/vendorsetup.sh lunch combos"
VS="vendor/cm/vendorsetup.sh"
if [ -f "$VS" ]; then
	want='add_lunch_combo cm_nintendo3ds-userdebug'
	# The hudson loop adds an indented `add_lunch_combo $combo` line too, so
	# count all call sites, not just lines starting at column 1.
	n=$(grep -c 'add_lunch_combo ' "$VS" || true)
	if [ "$n" -eq 1 ] && grep -qx "$want" "$VS"; then
		echo "    nothing to do (only $want)"
	else
		echo "    found $n literal add_lunch_combo line(s) plus the hudson wget loop"
		if [ "$DRY" -eq 1 ]; then
			echo "    [dry-run] replace $VS with:"
			echo "        $want"
		else
			tmp="$VS.cm9-tmp"
			printf '%s\n' "$want" > "$tmp"
			mv "$tmp" "$VS"
			echo "    trimmed $VS"
		fi
	fi
else
	echo "    nothing to do (no $VS)"
fi

say "4/4  vendor/cm/config/common.mk Term.apk prebuilt"
# apply-cm9-device.sh already drops the Term.apk + libjackpal copy lines.
# Warn if they reappear rather than applying a second, competing patch.
if grep -q 'Term\.apk:system/app/Term\.apk' vendor/cm/config/common.mk; then
	echo "    Term.apk copy line is back: run apply-cm9-device.sh (not duplicated here)"
else
	echo "    nothing to do (already patched by apply-cm9-device.sh)"
fi

if [ "$DRY" -eq 1 ]; then
	echo
	echo "==> dry run finished: no files changed"
else
	echo
	echo "==> done.  Now run: bash port/scripts/apply-cm9-device.sh $CM9_DIR"
fi
