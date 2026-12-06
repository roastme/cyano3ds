#!/bin/bash
# build-ate.sh - patch AndroidTerm (ATE) so the landscape soft keyboard appears,
# then sign it with the same key as the baked-in APK and (optionally) bake it
# back into a system image.
#
# Why: the port's two screens are 320x240, so every activity is landscape.
# Android 2.3's InputMethodService.onEvaluateFullscreenMode() returns true in
# landscape unless the editor sets EditorInfo.IME_FLAG_NO_FULLSCREEN, and in
# fullscreen mode onShowInputRequested() ignores the implicit show request -
# so tapping a terminal never shows LatinIME.  ATE never sets the flag; this
# patch ORs it into the EditorInfo it hands to the IMMS.
#
# The APK must be signed by the SAME certificate as the baked one (CM7's
# testkey, SHA1 61:ED:37:7E:85:D3:86:A8:DF:EE:6B:86:4B:D8:5B:0B:FA:A5:AF:81,
# or any key with --key/--cert) or PackageManager drops the package with
# "signatures do not match"/"has no certificates".  Android 2.3's verifier
# only accepts attribute-free PKCS#7 signatures, which is why the signer here
# is signapk_lite.py and not jarsigner (see 2026-12-06a-issue4-term-signature.md).
#
# Usage:
#   port/userland/terminal/build-ate.sh                 # out/AndroidTerm.apk from out/android/system.img
#   port/userland/terminal/build-ate.sh --bake          # ...and replace it in out/android/system.img
#   port/userland/terminal/build-ate.sh --system-img IMG [--bake]
#   port/userland/terminal/build-ate.sh --source-apk APK --out APK
# Env:
#   CM7_IMAGE   ext4 image of the CM7 source tree, for the default testkey
#               (default /mnt/Movies/cc/cm7.img)
#   JAVA        java binary (default: java on PATH)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
OUT_DIR="$ROOT/out"
SYSTEM_IMG="$OUT_DIR/android/system.img"
SOURCE_APK=""
OUT_APK="$OUT_DIR/AndroidTerm.apk"
BAKE=0
KEY=""
CERT=""
CM7_IMAGE="${CM7_IMAGE:-/mnt/Movies/cc/cm7.img}"
JAVA="${JAVA:-java}"

while [ $# -gt 0 ]; do
	case "$1" in
	--system-img) SYSTEM_IMG="$2"; shift 2 ;;
	--source-apk) SOURCE_APK="$2"; shift 2 ;;
	-o|--out) OUT_APK="$2"; shift 2 ;;
	--bake) BAKE=1; shift ;;
	--key) KEY="$2"; shift 2 ;;
	--cert) CERT="$2"; shift 2 ;;
	-h|--help) sed -n '2,30p' "$0"; exit 0 ;;
	*) echo "usage: $0 [--system-img IMG] [--source-apk APK] [-o OUT.apk] [--bake] [--key PEM --cert PEM]" >&2; exit 2 ;;
	esac
done

say() { printf '\n==> %s\n' "$*"; }
die() { echo "error: $*" >&2; exit 1; }

for t in unzip zip openssl python3 debugfs; do
	command -v "$t" >/dev/null || die "$t not found"
done
command -v "$JAVA" >/dev/null || die "java not found (set JAVA=)"
[ -f "$ROOT/tools/smali.jar" ] || die "tools/smali.jar missing (run port/scripts/build-smali-jar.sh)"
[ -f "$ROOT/tools/baksmali.jar" ] || die "tools/baksmali.jar missing (run port/scripts/build-baksmali-jar.sh)"
if [ -z "$KEY" ] && [ -n "$CERT" ] || [ -n "$KEY" ] && [ -z "$CERT" ]; then
	die "--key and --cert go together"
fi

if [ -z "$SOURCE_APK" ]; then
	[ -f "$SYSTEM_IMG" ] || die "no --source-apk and no $SYSTEM_IMG"
	SOURCE_APK="$OUT_DIR/AndroidTerm.orig.apk"
	say "extracting /app/AndroidTerm.apk from $SYSTEM_IMG"
	rm -f "$SOURCE_APK"
	debugfs -R "dump /app/AndroidTerm.apk $SOURCE_APK" "$SYSTEM_IMG" 2>/dev/null
	[ -s "$SOURCE_APK" ] || die "cannot dump /app/AndroidTerm.apk from $SYSTEM_IMG"
fi

B="$(mktemp -d)"
trap 'rm -rf "$B"' EXIT
mkdir -p "$B/apk" "$B/smali" "$(dirname "$OUT_APK")"

say "unpacking $SOURCE_APK"
unzip -q "$SOURCE_APK" -d "$B/apk"
rm -rf "$B/apk/META-INF"

say "disassembling classes.dex"
"$JAVA" -jar "$ROOT/tools/baksmali.jar" disassemble "$B/apk/classes.dex" -o "$B/smali"

say "applying the IME_FLAG_NO_FULLSCREEN patch"
EV="$B/smali/jackpal/androidterm2/EmulatorView.smali"
# The assembled dex carries no comments, so detect the instruction itself.
if grep -q 'const/high16 v2, -0x80000000' "$EV" && grep -q 'imeOptions' "$EV"; then
	echo "    already patched"
else
	(cd "$B/smali" && patch -p0 -N --no-backup-if-mismatch < "$HERE/EmulatorView-ime-nofullscreen.patch") \
		|| die "could not apply the IME patch (source APK changed?)"
fi

say "assembling classes.dex"
"$JAVA" -jar "$ROOT/tools/smali.jar" assemble "$B/smali" -o "$B/apk/classes.dex"
rm -rf "$B/check"
"$JAVA" -jar "$ROOT/tools/baksmali.jar" disassemble "$B/apk/classes.dex" -o "$B/check"
grep -q "const/high16 v2, -0x80000000" "$B/check/jackpal/androidterm2/EmulatorView.smali" \
	|| die "assembled dex does not carry IME_FLAG_NO_FULLSCREEN"

say "signing with the baked-in APK's key"
if [ -z "$KEY" ]; then
	# The CM7 tree keeps the platform keys; dump them out of the source image.
	[ -f "$CM7_IMAGE" ] || die "CM7_IMAGE ($CM7_IMAGE) missing; pass --key/--cert"
	KEY="$B/testkey.pem"
	CERT="$B/testkey.x509.pem"
	debugfs -R "dump /cm7-src/build/target/product/security/testkey.pk8 $B/testkey.pk8" "$CM7_IMAGE" 2>/dev/null
	debugfs -R "dump /cm7-src/build/target/product/security/testkey.x509.pem $CERT" "$CM7_IMAGE" 2>/dev/null
	[ -s "$B/testkey.pk8" ] && [ -s "$CERT" ] || die "cannot dump testkey from $CM7_IMAGE"
	openssl pkcs8 -inform DER -nocrypt -in "$B/testkey.pk8" -out "$KEY" 2>/dev/null
fi
# Refuse to change the signing identity of a system APK: PackageManager would
# ignore the package ("signatures do not match") and wipe its data.
orig_fp="$(unzip -p "$SOURCE_APK" 'META-INF/*.RSA' 2>/dev/null | openssl pkcs7 -inform DER -print_certs -outform PEM 2>/dev/null | openssl x509 -noout -fingerprint -sha1 2>/dev/null | cut -d= -f2)"
new_fp="$(openssl x509 -in "$CERT" -noout -fingerprint -sha1 2>/dev/null | cut -d= -f2)"
if [ -n "$orig_fp" ] && [ "$orig_fp" != "$new_fp" ]; then
	die "signing key $new_fp differs from the APK's $orig_fp (use the baked-in key)"
fi

(cd "$B/apk" && rm -f "$B/unsigned.apk" && zip -q -r -X "$B/unsigned.apk" .)
python3 "$HERE/signapk_lite.py" "$B/unsigned.apk" "$OUT_APK" "$CERT" "$KEY" CERT
echo "    $OUT_APK ($(stat -c%s "$OUT_APK") bytes, sha1 $(sha1sum "$OUT_APK" | cut -d' ' -f1))"

if [ "$BAKE" = 1 ]; then
	[ -f "$SYSTEM_IMG" ] || die "no system image to bake into ($SYSTEM_IMG)"
	[ -f "$SYSTEM_IMG.bak-ate" ] || cp -f "$SYSTEM_IMG" "$SYSTEM_IMG.bak-ate"
	say "baking into $SYSTEM_IMG (backup: .bak-ate)"
	debugfs -w -R "rm /app/AndroidTerm.apk" "$SYSTEM_IMG" >/dev/null 2>&1 || true
	debugfs -w -R "write $OUT_APK /app/AndroidTerm.apk" "$SYSTEM_IMG" >/dev/null
	for kv in "uid 1001" "gid 1001" "mode 0100644"; do
		debugfs -w -R "sif /app/AndroidTerm.apk $kv" "$SYSTEM_IMG" >/dev/null 2>&1
	done
	e2fsck -fn "$SYSTEM_IMG" >/dev/null 2>&1 || true
	echo "    baked"
fi
