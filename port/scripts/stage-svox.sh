#!/bin/bash
# stage-svox.sh - stage AOSP's svox into a CM7.2 tree.
#
# The CyanogenMod fork of external/svox is not on GitHub (DMCA takedown),
# so the gb-release-7.2 sync excludes it (see cm7-local-manifests/remove-broken.xml).
# CM7's build still needs external/svox, so this stages the AOSP source at the
# android-2.3.7_r1 tag in its place — the same source CM7.2 was released against.
#
# Run this AFTER repo sync and cleanup-cm7-tree.sh, and BEFORE the build.
#
# Usage:  bash port/scripts/stage-svox.sh [CM7_DIR]
#         CM7_DIR=/path/to/cm7 bash port/scripts/stage-svox.sh
#         (or set CM7_DIR / CM_DIR; defaults to CWD)

set -euo pipefail

if [ "$#" -gt 0 ]; then
	CM7_DIR="$1"
elif [ -n "${CM7_DIR:-}" ]; then
	:
else
	CM7_DIR="${CM_DIR:-.}"
fi
DEST="$CM7_DIR/external/svox"

say() { printf '\n==> %s\n' "$*"; }

[ -d "$CM7_DIR/build" ] || {
	echo "no CyanogenMod tree at $CM7_DIR" >&2
	exit 1
}

if [ -d "$DEST" ]; then
	echo "    $DEST already present — leaving it"
	exit 0
fi

say "cloning AOSP platform/external/svox (android-2.3.7_r1) into external/svox"
git clone --quiet --depth 1 --branch android-2.3.7_r1 \
	https://android.googlesource.com/platform/external/svox "$DEST"

say "done"
