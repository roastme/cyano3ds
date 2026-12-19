#!/bin/bash
# Build the 3DS-side Wi-Fi profile exporter from tracked sources.
#
# Shape: GPL-3.0-only separate program (mere aggregation). This script fetches
# reanimus/firmftp at ONE pinned commit, fetches only the submodules pinned by
# that commit, applies our GPL-3.0-only patch and builds. No firmftp source is
# stored in this repository and no GPL-2.0 file of Cyano3DS is changed by it.
#
# Usage: build.sh [output-dir]        (default: out/wifi-export)
# Env:   DEVKITPRO/DEVKITARM          (devkitARM GCC 16.1 + binutils 2.46)
#        WIFI_EXPORT_BUILD            (scratch dir, default <repo>/../wifi/build-firm)
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$DIR/../../.." && pwd)"
PIN="$(tr -d '[:space:]' < "$DIR/pinned-commit")"
PATCH="$DIR/firmftp-wifi-export.patch"
OUT="${1:-$ROOT/out/wifi-export}"
BUILD="${WIFI_EXPORT_BUILD:-$ROOT/../wifi/build-firm}"

# devkitPro prefix; override with the usual DEVKITPRO/DEVKITARM environment.
DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
DEVKITARM="${DEVKITARM:-$DEVKITPRO/devkitARM}"
export DEVKITPRO DEVKITARM
export PATH="$DEVKITARM/bin:$DEVKITPRO/tools/bin:$PATH"
[ -f "$DEVKITARM/base_rules" ] || { echo "FATAL: DEVKITARM/base_rules missing at $DEVKITARM" >&2; exit 1; }
"$DEVKITARM/bin/arm-none-eabi-gcc" --version | head -1

mkdir -p "$BUILD"
SRC="$BUILD/firmftp"
if [ ! -d "$SRC/.git" ]; then
	echo "==> fetching firmftp at pinned commit $PIN"
	git init -q "$SRC"
	git -C "$SRC" remote add origin https://github.com/reanimus/firmftp.git
	git -C "$SRC" fetch -q --depth 1 origin "$PIN"
	git -C "$SRC" checkout -q --detach FETCH_HEAD
fi
HEAD_SHA="$(git -C "$SRC" rev-parse HEAD)"
[ "$HEAD_SHA" = "$PIN" ] || { echo "FATAL: fetched $HEAD_SHA, expected $PIN" >&2; exit 1; }

echo "==> submodules pinned by $PIN (only the ones the patched payload uses)"
SUBS="upstream/ctr_firm_builder upstream/dma330as upstream/libn3ds"
git -C "$SRC" submodule update --init --recursive --depth 1 -- $SUBS \
	|| git -C "$SRC" submodule update --init --recursive -- $SUBS

echo "==> applying $PATCH"
if git -C "$SRC" apply --check --reverse "$PATCH" 2>/dev/null; then
	echo "    patch already present"
elif git -C "$SRC" apply --check "$PATCH"; then
	git -C "$SRC" apply "$PATCH"
else
	echo "FATAL: patch neither applied nor already applied" >&2
	exit 1
fi

echo "==> generated library copies"
make -C "$SRC" deps

echo "==> pinned host helpers"
mkdir -p "$SRC/build/ci-tools"
make -C "$SRC/upstream/ctr_firm_builder"
mv -f "$SRC/upstream/ctr_firm_builder/firm_builder" "$SRC/build/ci-tools/firm_builder"
make -C "$SRC/upstream/dma330as" VERS_STRING=v0.0.0-61a8748 VERS_MAJOR=0 VERS_MINOR=0
export PATH="$SRC/build/ci-tools:$SRC/upstream/dma330as:$PATH"

echo "==> build (release, offline)"
python3 "$SRC/tools/build.py" build --mode release

FIRM="$SRC/build/release/firmftp.firm"
[ -s "$FIRM" ] || { echo "FATAL: no FIRM at $FIRM" >&2; exit 1; }
mkdir -p "$OUT"
cp -f "$FIRM" "$OUT/wifi-export.firm"
cp -f "$SRC/build/release/verified.json" "$OUT/wifi-export-verified.json"

echo
echo "==> artifact: $OUT/wifi-export.firm"
stat -c '    bytes=%s' "$OUT/wifi-export.firm"
md5sum "$OUT/wifi-export.firm" | sed 's/^/    md5=/'
sha256sum "$OUT/wifi-export.firm" | sed 's/^/    sha256=/'
echo "==> source offer (GPL-3.0-only):"
echo "    reanimus/firmftp @ $PIN + port/firm/wifi-export/firmftp-wifi-export.patch"
echo "    If you redistribute this .firm, offer that commit and patch (or an"
echo "    equivalent written offer) so a recipient can rebuild the source."
