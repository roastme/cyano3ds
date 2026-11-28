#!/bin/bash
# Build SysTest.apk - a Droid-Info style probe for the Cyano3DS port, built to
# run on BOTH images: CM6/Froyo (API 8) and CM7/Gingerbread (API 10).
#
# The pipeline is the GLTest one (work/gpu-overnight/android/testapp, 2026-11-13b):
# there is no aapt/android.jar here, so
#   javac (against hand-written compile-only stubs) -> class files
#   d8    (r8.jar out of android-arm/cmdline-tools.zip) -> classes.dex
#   tools/mkmanifest.py + tools/axml.py -> binary AndroidManifest.xml
#   zip + jarsigner (SHA1) + attribute-free PKCS#7 re-sign (2.3 verifier)
#
# Usage:  ./build.sh [-o OUT.apk] [--no-sign]
# Env:    D8_JAR=...   override the d8/r8 jar
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
B="$HERE/build"
OUT="$HERE/out/SysTest.apk"
SIGN=1
while [ $# -gt 0 ]; do
	case "$1" in
	-o) OUT="$2"; shift 2 ;;
	--no-sign) SIGN=0; shift ;;
	*) echo "usage: $0 [-o OUT.apk] [--no-sign]" >&2; exit 2 ;;
	esac
done

mkdir -p "$(dirname "$OUT")"
OUT="$(cd "$(dirname "$OUT")" && pwd)/$(basename "$OUT")"
ROOT="$(cd "$HERE/../../.." && pwd)"          # .../cyano3ds
SHARED="$(cd "$ROOT/.." && pwd)"              # .../  (the shared disk)

d8_zip_candidates=(
	"$SHARED/android-arm/cmdline-tools.zip"
	"$HOME/android-arm/cmdline-tools.zip"
	"$HOME/Android/Sdk/cmdline-tools/latest/lib/r8.jar"
)
D8_JAR="${D8_JAR:-$B/tools/r8.jar}"
D8_ZIP=""
for c in "${d8_zip_candidates[@]}"; do [ -f "$c" ] && { D8_ZIP="$c"; break; }; done

mkdir -p "$B/classes" "$B/appclasses" "$B/dex" "$B/tools" "$(dirname "$OUT")"

# ------------------------------------------------------------- toolchain ---
# This host has had the JDK disappear (JRE only): find a javac instead of
# requiring one on PATH.  JAVA_HOME wins, then a JDK unpacked anywhere obvious.
if [ -n "${JAVA_HOME:-}" ] && [ -x "$JAVA_HOME/bin/javac" ]; then
	:
elif ! command -v javac >/dev/null 2>&1; then
	for c in "$SHARED"/work/tmp/jdk/*/bin "$SHARED"/work/tmp/jdk*/bin \
	         "$HOME"/jdk*/bin "$HOME"/.jdks/*/bin /opt/jdk*/bin /usr/lib/jvm/*/bin; do
		if [ -x "$c/javac" ]; then
			JAVA_HOME="$(cd "$c/.." && pwd)"
			echo "==> using JDK at $JAVA_HOME"
			break
		fi
	done
fi
if [ -n "${JAVA_HOME:-}" ]; then export PATH="$JAVA_HOME/bin:$PATH"; fi
command -v javac >/dev/null 2>&1 || {
	echo "error: no javac (a JRE alone cannot build anything - set JAVA_HOME)" >&2
	exit 1
}

# ---------------------------------------------------------------- d8 jar ---
if [ ! -f "$D8_JAR" ]; then
	echo "==> extracting d8 from $D8_ZIP"
	[ -n "$D8_ZIP" ] || { echo "error: no cmdline-tools.zip and no \$D8_JAR" >&2; exit 1; }
	if [ "${D8_ZIP##*.}" = "jar" ]; then
		cp -f "$D8_ZIP" "$D8_JAR"
	else
		unzip -o -q -j "$D8_ZIP" 'cmdline-tools/lib/r8.jar' -d "$B/tools"
		[ "$B/tools/r8.jar" = "$D8_JAR" ] || mv -f "$B/tools/r8.jar" "$D8_JAR"
	fi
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
python3 "$HERE/tools/mkmanifest.py" "$HERE/AndroidManifest.xml" "$B/AndroidManifest.xml"

# ------------------------------------------------------------------ apk ----
echo "==> package"
rm -f "$B/unsigned.apk"
cp "$B/dex/classes.dex" "$B/classes.dex"
( cd "$B" && zip -q -X -9 unsigned.apk AndroidManifest.xml classes.dex )

if [ "$SIGN" = 1 ]; then
	KS="$B/systest.keystore"
	if [ ! -f "$KS" ]; then
		echo "==> generating $KS (debug key, SHA1 signatures)"
		keytool -genkeypair -keystore "$KS" -storepass android -keypass android \
			-alias systest -keyalg RSA -keysize 2048 -validity 10000 \
			-dname "CN=SysTest, O=Cyano3DS, C=US" >/dev/null 2>&1
	fi
	rm -f "$OUT"
	cp "$B/unsigned.apk" "$OUT"
	jarsigner -keystore "$KS" -storepass android -keypass android \
		-digestalg SHA1 -sigalg SHA1withRSA "$OUT" systest >/dev/null
	jarsigner -verify "$OUT" | sed -n '1,3p'

	# ------------------------------------------------ v1 block, no attrs ---
	# Gingerbread's verifier rejects JDK 21's SignerInfo (signingTime +
	# CMSAlgorithmProtection) -> INSTALL_PARSE_FAILED_NO_CERTIFICATES.  Keep the
	# MANIFEST.MF/SF digests, replace only the .RSA with an attribute-free
	# PKCS#7 over the same SF bytes (2026-11-13c/d).
	CERT="$B/systest.cert.pem" KEY="$B/systest.key.pem"
	if [ ! -f "$CERT" ] || [ ! -f "$KEY" ]; then
		echo "==> exporting keystore to PEM for the -noattr re-sign"
		keytool -importkeystore -noprompt \
			-srckeystore "$KS" -srcstorepass android -srckeypass android -srcalias systest \
			-destkeystore "$B/systest.p12" -deststoretype PKCS12 \
			-deststorepass android -destkeypass android >/dev/null 2>&1
		openssl pkcs12 -in "$B/systest.p12" -passin pass:android -nokeys \
			-out "$CERT" 2>/dev/null
		openssl pkcs12 -in "$B/systest.p12" -passin pass:android -nocerts -nodes \
			-out "$KEY" 2>/dev/null
	fi
	unzip -p "$OUT" META-INF/SYSTEST.SF > "$B/SYSTEST.SF"
	openssl smime -sign -binary -noattr -md sha1 -in "$B/SYSTEST.SF" \
		-signer "$CERT" -inkey "$KEY" -outform DER -nodetach \
		-out "$B/SYSTEST.RSA"
	if openssl asn1parse -inform DER -in "$B/SYSTEST.RSA" | grep -q 'signingTime'; then
		echo "error: re-signed block still carries signingTime" >&2; exit 1
	fi
	zip -q -d "$OUT" 'META-INF/SYSTEST.RSA' || true
	rm -rf "$B/stage"; mkdir -p "$B/stage/META-INF"
	cp "$B/SYSTEST.RSA" "$B/stage/META-INF/SYSTEST.RSA"
	( cd "$B/stage" && zip -q -X -9 "$OUT" META-INF/SYSTEST.RSA )
	unzip -l "$OUT" | grep -q 'META-INF/SYSTEST.RSA' || {
		echo "error: SYSTEST.RSA missing from the APK" >&2; exit 1; }
else
	cp "$B/unsigned.apk" "$OUT"
fi

echo
echo "==> $OUT"
ls -l "$OUT"
sha256sum "$OUT" | cut -c1-32
echo
echo "install:  pm install -r /data/SysTest.apk   (guest shell needs the Android env block)"
echo "launch:   am start -n com.cyano3ds.systest/.SysTest"
echo "results:  logcat -s SYSTEST   /   cat /sdcard/systest.log"
