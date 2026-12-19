#!/bin/bash
# build-ate.sh - patch AndroidTerm (ATE) so the landscape soft keyboard
# appears, and sign the result.  Output-only development tool: it reads an
# explicitly given source APK, writes one patched APK to --out, and never
# touches any disk image.
#
# The port's two screens are 320x240, so every activity is landscape.
# Android 2.3's InputMethodService.onEvaluateFullscreenMode() returns true in
# landscape unless the editor sets EditorInfo.IME_FLAG_NO_FULLSCREEN, and in
# fullscreen mode onShowInputRequested() ignores the implicit show request -
# so tapping a terminal never shows LatinIME.  ATE never sets the flag; this
# patch ORs it into the EditorInfo it hands to the IMMS.
#
# The APK must be signed by the SAME certificate as the source APK (pass the
# matching --key/--cert taken from your own build tree) or PackageManager
# drops the package with "signatures do not match"/"has no certificates".
# Android 2.3's verifier only accepts attribute-free PKCS#7 signatures, which
# is why the signer here is signapk_lite.py and not jarsigner.
#
# Signing keys are never extracted from an image by this script: --key and
# --cert are required explicit inputs (for example the testkey from the
# build/target/product/security/ directory of your own source build).
#
# Usage:
#   port/userland/terminal/build-ate.sh --source-apk APK --out APK --key PEM --cert PEM
# Env:
#   JAVA        java binary (default: java on PATH)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
OUT_DIR="$ROOT/out"
SOURCE_APK=""
OUT_APK="$OUT_DIR/AndroidTerm.apk"
KEY=""
CERT=""
JAVA="${JAVA:-java}"

usage() {
	cat <<'EOF'
usage: build-ate.sh --source-apk APK --key PEM --cert PEM [-o OUT.apk]

  --source-apk APK   input AndroidTerm.apk (explicit; never read from an image)
  -o, --out APK      output APK (default: <repo>/out/AndroidTerm.apk)
  --key PEM          signing key (explicit input, e.g. your build's testkey.pem)
  --cert PEM         signing certificate (explicit input, e.g. testkey.x509.pem)
  -h, --help         this text

Output-only: writes the single patched APK named by --out and nothing else.
EOF
}

while [ $# -gt 0 ]; do
	case "$1" in
	--source-apk) SOURCE_APK="$2"; shift 2 ;;
	-o|--out) OUT_APK="$2"; shift 2 ;;
	--key) KEY="$2"; shift 2 ;;
	--cert) CERT="$2"; shift 2 ;;
	-h|--help) usage; exit 0 ;;
	*) echo "usage: $0 --source-apk APK --key PEM --cert PEM [-o OUT.apk] (try --help)" >&2; exit 2 ;;
	esac
done

say() { printf '\n==> %s\n' "$*"; }
die() { echo "error: $*" >&2; exit 1; }

[ -n "$SOURCE_APK" ] || die "no --source-apk (this tool never reads an APK from an image)"
[ -f "$SOURCE_APK" ] || die "source APK not found: $SOURCE_APK"
if [ -z "$KEY" ] || [ -z "$CERT" ]; then
	die "--key and --cert are required (explicit inputs from your own build tree)"
fi
[ -f "$KEY" ] || die "signing key not found: $KEY"
[ -f "$CERT" ] || die "signing certificate not found: $CERT"

for t in unzip zip openssl python3; do
	command -v "$t" >/dev/null || die "$t not found"
done
command -v "$JAVA" >/dev/null || die "java not found (set JAVA=)"
[ -f "$ROOT/tools/smali.jar" ] || die "tools/smali.jar missing (run port/scripts/build-smali-jar.sh)"
[ -f "$ROOT/tools/baksmali.jar" ] || die "tools/baksmali.jar missing (run port/scripts/build-baksmali-jar.sh)"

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

say "signing with the explicitly given key"
# Refuse to change the signing identity of a system APK: PackageManager would
# ignore the package ("signatures do not match") and wipe its data.
orig_fp="$(unzip -p "$SOURCE_APK" 'META-INF/*.RSA' 2>/dev/null | openssl pkcs7 -inform DER -print_certs -outform PEM 2>/dev/null | openssl x509 -noout -fingerprint -sha1 2>/dev/null | cut -d= -f2)"
new_fp="$(openssl x509 -in "$CERT" -noout -fingerprint -sha1 2>/dev/null | cut -d= -f2)"
if [ -n "$orig_fp" ] && [ "$orig_fp" != "$new_fp" ]; then
	die "signing key $new_fp differs from the APK's $orig_fp (use the source APK's own key)"
fi

(cd "$B/apk" && rm -f "$B/unsigned.apk" && zip -q -r -X "$B/unsigned.apk" .)
python3 "$HERE/signapk_lite.py" "$B/unsigned.apk" "$OUT_APK" "$CERT" "$KEY" CERT
echo "    $OUT_APK ($(stat -c%s "$OUT_APK") bytes, sha1 $(sha1sum "$OUT_APK" | cut -d' ' -f1))"
echo "==> done (output-only; no image was modified)"
