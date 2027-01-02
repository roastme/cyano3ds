#!/bin/bash
# Build PicaSmoke.apk - one-tap PICA200 smoke test runner for Cyano3DS.
#
# Bundles static ARMv6K pica-smoke and citrogx-smoke into assets/ so the APK
# is 100% self-contained: at launch it extracts them to /data/data/.../files/,
# chmods them 0755, runs both tests, shows live output on screen, and writes
# fsync'd logs to /sdcard/CYANO3DS/{picasmoke-app,pica-smoke,citrogx-smoke}.log.
#
# Usage:
#   ./build.sh [-o OUT.apk] [--pica-smoke BIN] [--citrogx-smoke BIN] [--no-sign]
# Env:
#   D8_JAR=...   override the d8/r8 jar (auto-detects Android SDK on CI)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOOLS="$(cd "$HERE/../testapp/tools" && pwd)"
B="$HERE/build"
OUT="$HERE/out/PicaSmoke.apk"
PICA_BIN=""
CITRO_BIN=""
SIGN=1

while [ $# -gt 0 ]; do
	case "$1" in
	-o) OUT="$2"; shift 2 ;;
	--pica-smoke) PICA_BIN="$2"; shift 2 ;;
	--citrogx-smoke) CITRO_BIN="$2"; shift 2 ;;
	--no-sign) SIGN=0; shift ;;
	*) echo "usage: $0 [-o OUT.apk] [--pica-smoke BIN] [--citrogx-smoke BIN] [--no-sign]" >&2; exit 2 ;;
	esac
done

mkdir -p "$(dirname "$OUT")"
OUT="$(cd "$(dirname "$OUT")" && pwd)/$(basename "$OUT")"

# Locate d8/r8 jar (GitHub Actions ubuntu-latest has Android SDK preinstalled).
D8_JAR="${D8_JAR:-}"
if [ -z "$D8_JAR" ]; then
	for c in \
		"${ANDROID_HOME:-}/cmdline-tools/latest/lib/r8.jar" \
		"${ANDROID_SDK_ROOT:-}/cmdline-tools/latest/lib/r8.jar" \
		"${ANDROID_HOME:-}"/build-tools/*/lib/d8.jar \
		"${ANDROID_SDK_ROOT:-}"/build-tools/*/lib/d8.jar \
		/usr/local/lib/android/sdk/build-tools/*/lib/d8.jar \
		/usr/local/lib/android/sdk/cmdline-tools/latest/lib/r8.jar \
		"$B/tools/r8.jar"; do
		if [ -f "$c" ]; then
			D8_JAR="$c"
			break
		fi
	done
fi
[ -f "$D8_JAR" ] || { echo "error: d8/r8 jar not found; set D8_JAR" >&2; exit 1; }
echo "==> using D8_JAR=$D8_JAR"

mkdir -p "$B/classes" "$B/appclasses" "$B/dex" "$B/pkg"

# ---------------------------------------------------------------- stubs ----
echo "==> javac stubs"
rm -rf "$B/classes" "$B/appclasses" "$B/dex" "$B/pkg"
mkdir -p "$B/classes" "$B/appclasses" "$B/dex" "$B/pkg"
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

# --------------------------------------------------- manifest & resources ---
echo "==> manifest + resources.arsc"
python3 "$TOOLS/mkmanifest.py" "$HERE/AndroidManifest.xml" "$B/pkg/AndroidManifest.xml"
python3 "$TOOLS/mkres.py" "$B/pkg/resources.arsc" com.cyano3ds.picasmoke
cp "$B/dex/classes.dex" "$B/pkg/classes.dex"

if [ -n "$PICA_BIN" ] || [ -n "$CITRO_BIN" ]; then
	mkdir -p "$B/pkg/assets"
	[ -n "$PICA_BIN" ] && cp "$PICA_BIN" "$B/pkg/assets/pica-smoke"
	[ -n "$CITRO_BIN" ] && cp "$CITRO_BIN" "$B/pkg/assets/citrogx-smoke"
fi

# ------------------------------------------------------------------ apk ----
echo "==> package"
rm -f "$B/unsigned.apk"
( cd "$B/pkg" && zip -q -X -9 -r "$B/unsigned.apk" . )

if [ "$SIGN" = 1 ]; then
	KS="$B/picasmoke.keystore"
	if [ ! -f "$KS" ]; then
		echo "==> generating $KS (debug key, SHA1 signatures)"
		keytool -genkeypair -keystore "$KS" -storepass android -keypass android \
			-alias picasmoke -keyalg RSA -keysize 2048 -validity 10000 \
			-dname "CN=PicaSmoke, O=Cyano3DS, C=US" >/dev/null 2>&1
	fi
	rm -f "$OUT"
	cp "$B/unsigned.apk" "$OUT"
	jarsigner -keystore "$KS" -storepass android -keypass android \
		-digestalg SHA1 -sigalg SHA1withRSA "$OUT" picasmoke >/dev/null
	jarsigner -verify "$OUT" | sed -n '1,3p'

	# Gingerbread-compatible attribute-free PKCS#7 signature (see testapp/build.sh).
	CERT="$B/picasmoke.cert.pem" KEY="$B/picasmoke.key.pem"
	if [ ! -f "$CERT" ] || [ ! -f "$KEY" ]; then
		keytool -importkeystore -noprompt \
			-srckeystore "$KS" -srcstorepass android -srckeypass android -srcalias picasmoke \
			-destkeystore "$B/picasmoke.p12" -deststoretype PKCS12 \
			-deststorepass android -destkeypass android >/dev/null 2>&1
		openssl pkcs12 -in "$B/picasmoke.p12" -passin pass:android -nokeys \
			-out "$CERT" 2>/dev/null
		openssl pkcs12 -in "$B/picasmoke.p12" -passin pass:android -nocerts -nodes \
			-out "$KEY" 2>/dev/null
	fi
	unzip -p "$OUT" META-INF/PICASMOK.SF > "$B/PICASMOK.SF"
	openssl smime -sign -binary -noattr -md sha1 -in "$B/PICASMOK.SF" \
		-signer "$CERT" -inkey "$KEY" -outform DER -nodetach \
		-out "$B/PICASMOK.RSA"
	if openssl asn1parse -inform DER -in "$B/PICASMOK.RSA" | grep -q 'signingTime'; then
		echo "error: re-signed block still carries signingTime" >&2; exit 1
	fi
	zip -q -d "$OUT" 'META-INF/PICASMOK.RSA' || true
	rm -rf "$B/stage"; mkdir -p "$B/stage/META-INF"
	cp "$B/PICASMOK.RSA" "$B/stage/META-INF/PICASMOK.RSA"
	( cd "$B/stage" && zip -q -X -9 "$OUT" META-INF/PICASMOK.RSA )
	unzip -l "$OUT" | grep -q 'META-INF/PICASMOK.RSA' || {
		echo "error: PICASMOK.RSA missing from the APK" >&2; exit 1; }
else
	cp "$B/unsigned.apk" "$OUT"
fi

echo "==> $OUT"
ls -l "$OUT"
md5sum "$OUT"
