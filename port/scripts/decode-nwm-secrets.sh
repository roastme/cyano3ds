#!/bin/bash
# decode-nwm-secrets.sh - decode optional Nintendo NWM Wi-Fi firmware secrets.
#
# GitHub Actions secrets are capped at 48 KB, while the four carved NWM blobs
# (~43 KB raw) plus gzip/base64 overhead can exceed that.  Store a gzip-compressed
# tar of the blobs as base64 split across NWM_FW_B64, NWM_FW_B64_1 ..
# NWM_FW_B64_8 (in order; any subset may be empty).  Each part is appended after
# base64 decoding, so the concatenation is one gzip stream:
#
#   tar -czf nwm.tar.gz -C <name>.code.blocks \
#       stub_data.bin stub_code.bin main_type4.bin database.bin [main_type1.bin]
#   base64 -w0 nwm.tar.gz | fold -w 30000     # split into <=48 KB secret parts
#
# If no secret variables are set the script exits 0 without changing anything;
# the release job then builds a documented Wi-Fi-less canary with
# ALLOW_NO_WIFI_FW=1.  Only the known NWM blob filenames are copied out of the
# archive (never paths from the tar).
#
# Usage: bash port/scripts/decode-nwm-secrets.sh
# Env:   NWM_FW_B64[_1.._8], NWM_DIR (default <repo>/firmware/ath6k/AR6002/nwm)

set -euo pipefail

PORT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$PORT/.." && pwd)"
NWM="${NWM_DIR:-$REPO/firmware/ath6k/AR6002/nwm}"

die() { printf 'FATAL: %s\n' "$*" >&2; exit 1; }

parts=()
[ -z "${NWM_FW_B64:-}" ] || parts+=("$NWM_FW_B64")
for i in 1 2 3 4 5 6 7 8; do
	var="NWM_FW_B64_$i"
	v="${!var:-}"
	[ -z "$v" ] || parts+=("$v")
done

if [ "${#parts[@]}" -eq 0 ]; then
	echo "NWM Wi-Fi firmware secrets not set; skipping decode (Wi-Fi-less canary if ALLOW_NO_WIFI_FW=1)"
	exit 0
fi

TMP_BASE="${TMPDIR:-${RUNNER_TEMP:-$REPO/out}}"
mkdir -p "$TMP_BASE"
WORK="$(mktemp -d "$TMP_BASE/nwm-secrets.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
PAYLOAD="$WORK/nwm.tar.gz"
: > "$PAYLOAD"
for p in "${parts[@]}"; do
	printf '%s' "$p" | base64 -d >> "$PAYLOAD" || die "invalid base64 in an NWM firmware secret part"
done

mkdir -p "$WORK/unpack"
tar -xzf "$PAYLOAD" -C "$WORK/unpack" || die "NWM firmware secret payload is not a valid gzip tar"
mkdir -p "$NWM"
for f in stub_data.bin stub_code.bin main_type4.bin database.bin main_type1.bin; do
	[ -f "$WORK/unpack/$f" ] || continue
	install -m 644 "$WORK/unpack/$f" "$NWM/$f"
done
for f in stub_data.bin stub_code.bin main_type4.bin database.bin; do
	[ -s "$NWM/$f" ] || die "decoded NWM firmware is missing $f"
done
echo "NWM Wi-Fi firmware decoded into $NWM"
ls -l "$NWM"
