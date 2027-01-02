#!/bin/bash
# Build GLTest.apk - a GLES1.1 test card for the Cyano3DS PICA driver.
#
# There is no aapt/android.jar on this host, so the pieces are assembled
# directly:
#   javac  (against hand-written stubs)  -> class files
#   d8     (from android-arm/cmdline-tools.zip) -> classes.dex
#   axml   (tools/mkmanifest.py)         -> binary AndroidManifest.xml
#   zip + jarsigner (SHA1, the only jar digest Android 2.3 accepts)
#
# Usage:  ./build.sh [-o OUT.apk] [--no-sign]
# Env:    D8_JAR=...     override the d8/r8 jar
#         MANIFEST=...   source text manifest (default AndroidManifest.xml)
#         RES_ARSC=...   optional resources.arsc to package (tools/mkres.py output)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
B="$HERE/build"
OUT="$HERE/out/GLTest.apk"
MANIFEST="${MANIFEST:-$HERE/AndroidManifest.xml}"
RES_ARSC="${RES_ARSC:-}"
SIGN=1
while [ $# -gt 0 ]; do
	case "$1" in
	-o) OUT="$2"; shift 2 ;;
	--no-sign) SIGN=0; shift ;;
	*) echo "usage: $0 [-o OUT.apk] [--no-sign]" >&2; exit 2 ;;
	esac
done

mkdir -p "$(dirname "$OUT")"
OUT="$(cd "$(dirname "$OUT")" && pwd)/$(basename "$OUT")"   # absolute: later steps cd
ROOT="$(cd "$HERE/../../.." && pwd)"          # .../work
d8_zip_candidates=(
	"$ROOT/../android-arm/cmdline-tools.zip"
	"$ROOT/../../android-arm/cmdline-tools.zip"
	"$HOME/Android/Sdk/cmdline-tools/latest/lib/r8.jar"
)
D8_JAR="${D8_JAR:-$B/tools/r8.jar}"
D8_ZIP=""
for c in "${d8_zip_candidates[@]}"; do [ -f "$c" ] && { D8_ZIP="$c"; break; }; done

mkdir -p "$B/classes" "$B/appclasses" "$B/dex" "$B/tools" "$(dirname "$OUT")"

# ---------------------------------------------------------------- d8 jar ---
if [ ! -f "$D8_JAR" ]; then
	echo "==> extracting d8 from $D8_ZIP"
	[ -n "$D8_ZIP" ] || { echo "error: no cmdline-tools.zip and no \$D8_JAR" >&2; exit 1; }
	unzip -o -q -j "$D8_ZIP" 'cmdline-tools/lib/r8.jar' -d "$B/tools"
	[ "$B/tools/r8.jar" = "$D8_JAR" ] || mv -f "$B/tools/r8.jar" "$D8_JAR"
fi

# ---------------------------------------------------------------- stubs ----
echo "==> javac stubs"
rm -rf "$B/classes" "$B/appclasses"; mkdir -p "$B/classes" "$B/appclasses"
javac -nowarn --release 8 -d "$B/classes" $(find "$HERE/stubs" -name '*.java')
jar cf "$B/android-stub.jar" -C "$B/classes" .

# ------------------------------------------------------------------ app ----
echo "==> javac app"
javac -nowarn --release 8 -classpath "$B/android-stub.jar" -d "$B/appclasses" \
	$(find "$HERE/src" -name '*.java')
if ( cd "$B/appclasses" && find . -name '*.class' | grep -qE '^\./(android|javax)/' ); then
	echo "error: stub classes leaked into the app output" >&2; exit 1
fi

# ------------------------------------------------------------------ dex ----
echo "==> d8"
java -cp "$D8_JAR" com.android.tools.r8.D8 \
	--min-api 8 --lib "$B/android-stub.jar" \
	--output "$B/dex" $(find "$B/appclasses" -name '*.class')
ls -l "$B/dex/classes.dex"

# ------------------------------------------------------------- manifest ----
echo "==> manifest"
python3 "$HERE/tools/mkmanifest.py" "$MANIFEST" "$B/AndroidManifest.xml"

# ------------------------------------------------------------------ apk ----
echo "==> package"
rm -f "$B/unsigned.apk"
cp "$B/dex/classes.dex" "$B/classes.dex"
if [ -n "$RES_ARSC" ]; then
	cp "$RES_ARSC" "$B/resources.arsc"
	( cd "$B" && zip -q -X -9 unsigned.apk AndroidManifest.xml classes.dex resources.arsc )
else
	( cd "$B" && zip -q -X -9 unsigned.apk AndroidManifest.xml classes.dex )
fi

if [ "$SIGN" = 1 ]; then
	KS="$B/gltest.keystore"
	if [ ! -f "$KS" ]; then
		echo "==> generating $KS (debug key, SHA1 signatures)"
		keytool -genkeypair -keystore "$KS" -storepass android -keypass android \
			-alias gltest -keyalg RSA -keysize 2048 -validity 10000 \
			-dname "CN=GLTest, O=Cyano3DS, C=US" >/dev/null 2>&1
	fi
	rm -f "$OUT"
	cp "$B/unsigned.apk" "$OUT"
	jarsigner -keystore "$KS" -storepass android -keypass android \
		-digestalg SHA1 -sigalg SHA1withRSA "$OUT" gltest >/dev/null
	jarsigner -verify "$OUT" | sed -n '1,3p'

	# ------------------------------------------------ v1 block, no attrs ---
	# Gingerbread's verifier rejects JDK 21's SignerInfo because of the
	# signingTime + CMSAlgorithmProtection (1.2.840.113549.1.9.52) authenticated
	# attributes -> INSTALL_PARSE_FAILED_NO_CERTIFICATES (2026-11-13c/d).
	# Keep jarsigner's MANIFEST.MF + GLTEST.SF (digests are fine) and replace
	# only META-INF/GLTEST.RSA with an attribute-free PKCS#7 over the same SF
	# bytes.  That installs; nothing else tried did.
	CERT="$B/gltest.cert.pem" KEY="$B/gltest.key.pem"
	if [ ! -f "$CERT" ] || [ ! -f "$KEY" ]; then
		echo "==> exporting keystore to PEM for the -noattr re-sign"
		keytool -importkeystore -noprompt \
			-srckeystore "$KS" -srcstorepass android -srckeypass android -srcalias gltest \
			-destkeystore "$B/gltest.p12" -deststoretype PKCS12 \
			-deststorepass android -destkeypass android >/dev/null 2>&1
		openssl pkcs12 -in "$B/gltest.p12" -passin pass:android -nokeys \
			-out "$CERT" 2>/dev/null
		openssl pkcs12 -in "$B/gltest.p12" -passin pass:android -nocerts -nodes \
			-out "$KEY" 2>/dev/null
	fi
	unzip -p "$OUT" META-INF/GLTEST.SF > "$B/GLTEST.SF"
	openssl smime -sign -binary -noattr -md sha1 -in "$B/GLTEST.SF" \
		-signer "$CERT" -inkey "$KEY" -outform DER -nodetach \
		-out "$B/GLTEST.RSA"
	if openssl asn1parse -inform DER -in "$B/GLTEST.RSA" | grep -q 'signingTime'; then
		echo "error: re-signed block still carries signingTime" >&2; exit 1
	fi
	zip -q -d "$OUT" 'META-INF/GLTEST.RSA' || true
	rm -rf "$B/stage"; mkdir -p "$B/stage/META-INF"
	cp "$B/GLTEST.RSA" "$B/stage/META-INF/GLTEST.RSA"
	( cd "$B/stage" && zip -q -X -9 "$OUT" META-INF/GLTEST.RSA )
	unzip -l "$OUT" | grep -q 'META-INF/GLTEST.RSA' || {
		echo "error: GLTEST.RSA missing from the APK" >&2; exit 1; }
else
	cp "$B/unsigned.apk" "$OUT"
fi

echo
echo "==> $OUT"
ls -l "$OUT"
sha256sum "$OUT" | cut -c1-32
echo
echo "install:  pm install -r $(basename "$OUT")   (guest shell needs the Android env block)"
echo "launch:   am start -n com.cyano3ds.gltest/.GLTest"
echo "results:  logcat -s GLTEST   /   cat /sdcard/gltest.log"
