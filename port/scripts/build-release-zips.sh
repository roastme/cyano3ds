#!/bin/bash
# build-release-zips.sh - stamp and assemble Cyano3DS release/canary zips.
#
# Takes already-built CI artifacts (kernel/loader, CM7 package, CM6 package) and
# produces the two card zips + .sha256 sidecars + SHA256SUMS, preserving the
# exact build/verification sequence that the manual canary-make-zips-*.sh
# scripts used locally.
#
# Usage:
#   build-release-zips.sh --version VER --artifacts DIR [options]
#
# Required:
#   --version VER       version string stamped into both card READMEs and zip
#                       names (e.g. v0.3.0-canary-20261225-abc1234)
#   --artifacts DIR     root with downloaded CI artifacts; directories named
#                       kernel-loader-*, cm7-package-* and cm6-package-* are
#                       discovered one or two levels below DIR (or pass the
#                       three explicit directories below)
#
# Options:
#   --kernel-dir DIR    kernel-loader artifact dir (overrides discovery)
#   --cm7-dir DIR       cm7-package artifact dir (overrides discovery)
#   --cm6-dir DIR       cm6-package artifact dir (overrides discovery)
#   --src DIR           loader source tree for build-installer.sh; default
#                       $SRC (set it or pass --src; must contain firm_linux_loader,
#                       firm_linux_loader-old3ds and .venv-firmtool/bin/firmtool)
#   --out DIR           where the final zips, sidecars, SHA256SUMS and
#                       RELEASE-INFO.txt are written (default <repo>/out)
#   --note-file FILE    release note text to insert into both card READMEs
#   --note TEXT         inline release note text (ignored if --note-file given)
#   --sha SHA           commit SHA mentioned in the default note (default HEAD)
#   --force             allow a non-empty <repo>/out staging directory to be
#                       replaced
#
# Wi-Fi firmware:
#   By default the four Nintendo NWM blobs in $NWM_DIR (or
#   <repo>/firmware/ath6k/AR6002/nwm) are embedded in both initramfs images, and
#   the zips get a "-wifi" tag.  When the blobs are absent, ALLOW_NO_WIFI_FW=1
#   is required (as on GitHub Actions without NWM secrets) and the zips get a
#   "-nowifi" tag; both card READMEs and RELEASE-INFO.txt say explicitly that
#   Wi-Fi will not work.  See docs/BUILD.md step 4 and
#   port/scripts/decode-nwm-secrets.sh.
#
# The build directory is always <repo>/out: mkinitramfs.sh, build-installer.sh
# and mksd.sh read the CM7/CM6 image pair and boot stage from that fixed path.
# Nothing is published (no git tag, no GitHub release, no asset upload).

set -euo pipefail

PORT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$PORT/.." && pwd)"
OUT_BUILD="$REPO/out"

VERSION=""
ART_ROOT=""
ARTK=""
ART7=""
ART6=""
SRC="${SRC:-}"
OUT=""
NOTE=""
NOTE_FILE=""
SHA=""
FORCE=0

die() { printf 'FATAL: %s\n' "$*" >&2; exit 1; }
say() { printf '\n==> %s %s\n' "$(date -u +%FT%TZ)" "$*"; }

while [ "$#" -gt 0 ]; do
	case "$1" in
		--version)    VERSION="${2:-}"; shift 2 ;;
		--artifacts)  ART_ROOT="${2:-}"; shift 2 ;;
		--kernel-dir) ARTK="${2:-}"; shift 2 ;;
		--cm7-dir)    ART7="${2:-}"; shift 2 ;;
		--cm6-dir)    ART6="${2:-}"; shift 2 ;;
		--src)        SRC="${2:-}"; shift 2 ;;
		--out)        OUT="${2:-}"; shift 2 ;;
		--note)       NOTE="${2:-}"; shift 2 ;;
		--note-file)  NOTE_FILE="${2:-}"; shift 2 ;;
		--sha)        SHA="${2:-}"; shift 2 ;;
		--force)      FORCE=1; shift ;;
		-h|--help)    sed -n '2,50p' "$0"; exit 0 ;;
		*)            die "unknown argument: $1" ;;
	esac
done

[ -n "$VERSION" ] || die "--version is required"
case "$VERSION" in
	*[!A-Za-z0-9._+-]*) die "--version must contain only [A-Za-z0-9._+-] (got '$VERSION')" ;;
esac
[ -n "$ART_ROOT$ARTK$ART7$ART6" ] || die "--artifacts or --kernel-dir/--cm7-dir/--cm6-dir is required"

find_artifact() {
	local root="$1" pattern="$2" d
	[ -d "$root" ] || return 0
	local -a matches=()
	shopt -s nullglob
	matches=( "$root"/"$pattern"* "$root"/*/"$pattern"* )
	shopt -u nullglob
	for d in "${matches[@]}"; do
		[ -d "$d" ] && printf '%s\n' "$d" && return 0
	done
}

if [ -n "$ART_ROOT" ]; then
	[ -d "$ART_ROOT" ] || die "--artifacts dir not found: $ART_ROOT"
	ARTK="${ARTK:-$(find_artifact "$ART_ROOT" kernel-loader-)}"
	ART7="${ART7:-$(find_artifact "$ART_ROOT" cm7-package-)}"
	ART6="${ART6:-$(find_artifact "$ART_ROOT" cm6-package-)}"
fi
for pair in "KERNEL:$ARTK" "CM7:$ART7" "CM6:$ART6"; do
	what="${pair%%:*}"
	dir="${pair#*:}"
	[ -n "$dir" ] || die "$what artifact directory not found under ${ART_ROOT:-<none>}"
	[ -d "$dir" ] || die "$what artifact directory is not a directory: $dir"
done

OUT="${OUT:-$OUT_BUILD}"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"

if [ -z "$SHA" ]; then
	SHA="$(git -C "$REPO" rev-parse HEAD 2>/dev/null || echo unknown)"
fi
if [ -n "$NOTE_FILE" ]; then
	[ -f "$NOTE_FILE" ] || die "--note-file not found: $NOTE_FILE"
	NOTE="$(cat "$NOTE_FILE")"
fi

# ---------------------------------------------------------------------------
if [ -z "$SRC" ]; then
	die "set SRC or pass --src DIR (loader source tree for build-installer.sh)"
fi
say "artifact dirs"
printf '  kernel: %s\n  cm7:    %s\n  cm6:    %s\n' "$ARTK" "$ART7" "$ART6"

say "verify CI package checksums and system images"
( cd "$ART7" && sha256sum -c SHA256SUMS )
( cd "$ART6" && sha256sum -c SHA256SUMS )
python3 "$PORT/scripts/verify-system-img.py" cm7 "$ART7/android/system.img"
python3 "$PORT/scripts/verify-system-img.py" cm6 "$ART6/android/system.img"
for f in zImage nintendo3ds_ktr.dtb nintendo3ds_ctr.dtb \
         arm9linuxfw.bin Cyano3DS.firm Cyano3DS-CM6.firm; do
	[ -s "$ARTK/$f" ] || die "kernel artifact missing or empty: $ARTK/$f"
done
for f in android/system.img android/data.img \
         cm7-init/init cm7-init/init.rc cm7-init/default.prop cm7-init/adbd; do
	[ -s "$ART7/$f" ] || die "CM7 package artifact missing or empty: $ART7/$f"
done
for f in android/system.img android/data.img \
         cm6-init/init cm6-init/init.rc cm6-init/default.prop; do
	[ -s "$ART6/$f" ] || die "CM6 package artifact missing or empty: $ART6/$f"
done

# ---------------------------------------------------------------------------
# Wi-Fi firmware decision: embed real NWM blobs when available, otherwise
# require ALLOW_NO_WIFI_FW=1 and label every output as a Wi-Fi-less canary.
# ---------------------------------------------------------------------------
NWM="${NWM_DIR:-$REPO/firmware/ath6k/AR6002/nwm}"
NWM_FILES=(stub_data.bin stub_code.bin main_type4.bin database.bin)
HAVE_WIFI_FW=1
for f in "${NWM_FILES[@]}"; do
	[ -s "$NWM/$f" ] || HAVE_WIFI_FW=0
done
if [ "$HAVE_WIFI_FW" = 1 ]; then
	WIFI_TAG=wifi
	WIFI_NOTE="Wi-Fi firmware: Nintendo NWM blobs embedded in /lib/firmware/ath6k/AR6002/nwm/ (Wi-Fi capable build)."
else
	[ "${ALLOW_NO_WIFI_FW:-0}" = 1 ] || die \
		"NWM Wi-Fi blobs missing from $NWM; set ALLOW_NO_WIFI_FW=1 for a documented Wi-Fi-less canary, or decode the NWM secrets with port/scripts/decode-nwm-secrets.sh (see docs/BUILD.md step 4)."
	WIFI_TAG=nowifi
	WIFI_NOTE="Wi-Fi firmware: NONE (ALLOW_NO_WIFI_FW=1). This is a Wi-Fi-less canary: no Nintendo NWM blobs were available at build time, so Wi-Fi will NOT work. Do not use this build if you need wireless networking."
	echo "WARNING: $WIFI_NOTE" >&2
fi
say "build variant: $WIFI_TAG ($VERSION)"

# ---------------------------------------------------------------------------
say "populate clean build tree $OUT_BUILD"
if [ -e "$OUT_BUILD" ] && [ -n "$(ls -A -- "$OUT_BUILD" 2>/dev/null)" ]; then
	[ "$FORCE" = 1 ] || die \
		"$OUT_BUILD is non-empty; pass --force to replace it (mkinitramfs.sh, build-installer.sh and mksd.sh read the fixed <repo>/out path)"
fi
rm -rf "$OUT_BUILD"
mkdir -p "$OUT_BUILD/android" "$OUT_BUILD/cm7-init" \
         "$OUT_BUILD/cm6/android" "$OUT_BUILD/cm6-init" "$OUT_BUILD/cm6-dist"
cp "$ART7/android/system.img" "$ART7/android/data.img" "$OUT_BUILD/android/"
cp "$ART7/cm7-init/init" "$ART7/cm7-init/init.rc" "$ART7/cm7-init/default.prop" \
   "$ART7/cm7-init/adbd" "$OUT_BUILD/cm7-init/"
cp "$ART6/android/system.img" "$ART6/android/data.img" "$OUT_BUILD/cm6/android/"
cp "$ART6/cm6-init/init" "$ART6/cm6-init/init.rc" "$ART6/cm6-init/default.prop" \
   "$OUT_BUILD/cm6-init/"
# actions/download-artifact@v4 does not preserve Unix execute bits, so the
# Android init/adbd arrive 0644 and mkinitramfs.sh refuses them (-x).
chmod 0755 "$OUT_BUILD/cm7-init/init" "$OUT_BUILD/cm7-init/adbd" "$OUT_BUILD/cm6-init/init"
cp "$ARTK"/*.dtb "$ARTK/zImage" "$ARTK/arm9linuxfw.bin" \
   "$ARTK/Cyano3DS.firm" "$ARTK/Cyano3DS-CM6.firm" "$OUT_BUILD/"

[ -d "$SRC/firm_linux_loader" ] || die "loader source tree missing: $SRC/firm_linux_loader (run port/scripts/build-loader.sh \"$SRC\" <temp-out>)"
[ -d "$SRC/firm_linux_loader-old3ds" ] || die "old-3DS loader source tree missing: $SRC/firm_linux_loader-old3ds"
[ -x "$SRC/.venv-firmtool/bin/firmtool" ] || die "firmtool missing: $SRC/.venv-firmtool/bin/firmtool"

cd "$REPO"

# ---------------------------------------------------------------------------
say "build CM7 initramfs"
if [ "$HAVE_WIFI_FW" = 0 ]; then
	ALLOW_NO_WIFI_FW=1 bash port/scripts/mkinitramfs.sh "$OUT_BUILD"
else
	bash port/scripts/mkinitramfs.sh "$OUT_BUILD"
fi

say "build CM6 initramfs"
cp "$OUT_BUILD/zImage" "$OUT_BUILD/nintendo3ds_ctr.dtb" \
   "$OUT_BUILD/arm9linuxfw.bin" "$OUT_BUILD/Cyano3DS-CM6.firm" "$OUT_BUILD/cm6-dist/"
if [ "$HAVE_WIFI_FW" = 0 ]; then
	ALLOW_NO_WIFI_FW=1 ANDROID_FLAVOR=cm6 bash port/scripts/mkinitramfs.sh "$OUT_BUILD/cm6-dist"
else
	ANDROID_FLAVOR=cm6 bash port/scripts/mkinitramfs.sh "$OUT_BUILD/cm6-dist"
fi

say "build CM7 installer"
bash port/scripts/build-installer.sh "$SRC" "$OUT_BUILD"

say "build CM6 installer"
ANDROID_FLAVOR=cm6 bash port/scripts/build-installer.sh "$SRC" "$OUT_BUILD"

say "stage card trees (mksd)"
rm -rf "$OUT_BUILD/sd" "$OUT_BUILD/sd-cm6"
bash port/scripts/mksd.sh "$OUT_BUILD/sd" --with-android
ANDROID_FLAVOR=cm6 bash port/scripts/mksd.sh "$OUT_BUILD/sd-cm6" \
	--with-android --dist="$OUT_BUILD/cm6-dist"

# ---------------------------------------------------------------------------
say "assemble release trees with installer + docs"
REL7="$OUT_BUILD/release-cm7"
REL6="$OUT_BUILD/release-cm6"
rm -rf "$REL7" "$REL6"
mkdir -p "$REL7" "$REL6"
cp -a "$OUT_BUILD/sd/." "$REL7/"
cp -a "$OUT_BUILD/installer" "$REL7/installer"
cp "$OUT_BUILD/Cyano3DS-Install.firm" "$REL7/Cyano3DS-Install.firm"
cp COPYING LICENSE NOTICE "$REL7/"

cp -a "$OUT_BUILD/sd-cm6/." "$REL6/"
cp -a "$OUT_BUILD/cm6-installer" "$REL6/installer"
cp "$OUT_BUILD/Cyano3DS-Install-CM6.firm" "$REL6/Cyano3DS-Install-CM6.firm"
cp COPYING LICENSE NOTICE "$REL6/"

stamp_readme() {
	local f="$1"
	python3 - "$f" "$VERSION" "$SHA" "$WIFI_TAG" "$WIFI_NOTE" "$NOTE" <<'PY'
import re, sys
p, ver, sha, tag, wifi_note, note = sys.argv[1:7]
s = open(p, encoding="utf-8").read()
s, n = re.subn(r"(?m)^Build: Cyano3DS .*$", f"Build: Cyano3DS {ver}", s, count=1)
assert n == 1, f"Build line not found in {p}"
lines = [f"Build variant: {tag}", wifi_note]
if note.strip():
    lines.append(note.strip())
lines.append(f"CI source commit: {sha}.")
block = "\n".join(lines) + "\n"
marker = f"Build: Cyano3DS {ver}\n\n"
assert marker in s, f"Build line marker not found in {p}"
s = s.replace(marker, marker + block, 1)
open(p, "w", encoding="utf-8").write(s)
PY
}
stamp_readme "$REL7/ANDROID-3DS-README.txt"
stamp_readme "$REL6/ANDROID-3DS-README.txt"

# ---------------------------------------------------------------------------
say "pre-zip verification"
cmp "$REL7/Cyano3DS-Install.firm" "$REL7/installer/Cyano3DS-Install.firm"
cmp "$REL6/Cyano3DS-Install-CM6.firm" "$REL6/installer/Cyano3DS-Install.firm"
cmp "$REL7/linux/initramfs.cpio.gz" "$REL7/installer/production-initramfs.cpio.gz"
cmp "$REL6/linux/initramfs.cpio.gz" "$REL6/installer/production-initramfs.cpio.gz"
( cd "$REL7" && sha256sum -c installer/SHA256SUMS )
( cd "$REL6" && sha256sum -c installer/SHA256SUMS )
# Flavor marker checks inside the packed initramfs (CM7 has 2 camera blocks, CM6 1).
c7="$(cd "$REL7" && zcat linux/initramfs.cpio.gz \
      | cpio -i --to-stdout etc/media_profiles.xml 2>/dev/null \
      | grep -c '<CamcorderProfiles' || true)"
c6="$(cd "$REL6" && zcat linux/initramfs.cpio.gz \
      | cpio -i --to-stdout etc/media_profiles.xml 2>/dev/null \
      | grep -c '<CamcorderProfiles' || true)"
printf '  media_profiles CamcorderProfiles: cm7=%s cm6=%s\n' "$c7" "$c6"
[ "$c7" -eq 2 ] && [ "$c6" -eq 1 ] || die "packed initramfs flavor marker check failed (expected cm7=2 cm6=1, got cm7=$c7 cm6=$c6)"
grep -q "Build: Cyano3DS $VERSION" "$REL7/ANDROID-3DS-README.txt"
grep -q "Build: Cyano3DS $VERSION" "$REL6/ANDROID-3DS-README.txt"
grep -q "Build variant: $WIFI_TAG" "$REL7/ANDROID-3DS-README.txt"
grep -q "Build variant: $WIFI_TAG" "$REL6/ANDROID-3DS-README.txt"

# ---------------------------------------------------------------------------
say "create zips"
ZIP7="Cyano3DS-CM7-${VERSION}-${WIFI_TAG}.zip"
ZIP6="Cyano3DS-CM6-${VERSION}-${WIFI_TAG}.zip"
rm -f "$OUT/$ZIP7" "$OUT/$ZIP6" "$OUT/$ZIP7.sha256" "$OUT/$ZIP6.sha256"
( cd "$REL7" && zip -q -r -X -9 "$OUT/$ZIP7" . )
( cd "$REL6" && zip -q -r -X -9 "$OUT/$ZIP6" . )
( cd "$OUT" && sha256sum "$ZIP7" > "$ZIP7.sha256" && sha256sum "$ZIP6" > "$ZIP6.sha256" )
cat "$OUT/$ZIP7.sha256" "$OUT/$ZIP6.sha256" > "$OUT/SHA256SUMS"
{
	printf 'Version: %s\n' "$VERSION"
	printf 'Build variant: %s\n' "$WIFI_TAG"
	printf 'Wi-Fi: %s\n' "$WIFI_NOTE"
	printf 'Commit: %s\n' "$SHA"
	printf 'Built (UTC): %s\n' "$(date -u +%FT%TZ)"
	if [ -n "$NOTE" ]; then printf '\n%s\n' "$NOTE"; fi
} > "$OUT/RELEASE-INFO.txt"

say "final verification"
for z in "$ZIP7" "$ZIP6"; do
	unzip -tq "$OUT/$z"
done
( cd "$OUT" && sha256sum -c "$ZIP7.sha256" && sha256sum -c "$ZIP6.sha256" \
  && sha256sum -c SHA256SUMS )
ls -l "$OUT/$ZIP7" "$OUT/$ZIP7.sha256" "$OUT/$ZIP6" "$OUT/$ZIP6.sha256" \
      "$OUT/SHA256SUMS" "$OUT/RELEASE-INFO.txt"
say "DONE"
