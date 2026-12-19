#!/bin/bash
# Build the two APKs of the in-Android install test:
#
#   out/InstallTest.apk  - starts ACTION_VIEW on the payload APK.  This is a
#                          *system* app on the test card (init bind-mounts
#                          /CYANO3DS/*.apk), so it does not itself need to be
#                          installed through PackageManager.
#   out/Hello.apk        - the tiny payload that Android's PackageInstaller
#                          installs; its activity only starts if /data/app and
#                          installd's non-root dexopt both worked.
#
# Same no-aapt pipeline as port/userland/systest: javac against compile-only
# stubs -> d8 -> hand-built binary AXML -> zip -> SHA-1 v1 signature with an
# attribute-free PKCS#7 (Gingerbread rejects JDK 21's SignerInfo).
#
# Usage: ./build.sh
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
B="$HERE/build"
TOOLS="$HERE/../systest/tools"
OUT="$HERE/out"
D8_JAR="${D8_JAR:-$HERE/../systest/build/tools/r8.jar}"

mkdir -p "$B" "$OUT"

# There may be no javac on the system PATH (only a JRE); fall back to
# JDK_DIR/bin or ~/.local/lib/jdk/jdk-*/bin.
if ! command -v javac >/dev/null 2>&1; then
	for j in "${JDK_DIR:-}/bin" "$HOME/.local/lib/jdk"/jdk-*/bin; do
		[ -x "$j/javac" ] && PATH="$j:$PATH" && export PATH && break
	done
fi
command -v javac >/dev/null 2>&1 || { echo "error: no javac" >&2; exit 1; }

# d8 lives in the cmdline-tools archive used by systest; reuse its cache.
if [ ! -f "$D8_JAR" ]; then
	for z in "$HERE"/../../../../android-arm/cmdline-tools.zip \
	         "$HERE"/../../../../android-arm/cmdline-tools.zip \
	         "$HOME/Android/Sdk/cmdline-tools/latest/lib/r8.jar"; do
		[ -f "$z" ] || continue
		mkdir -p "$(dirname "$D8_JAR")"
		case "$z" in
		*.jar) cp "$z" "$D8_JAR" ;;
		*) unzip -o -q -j "$z" 'cmdline-tools/lib/r8.jar' -d "$(dirname "$D8_JAR")" ;;
		esac
		break
	done
fi
[ -f "$D8_JAR" ] || { echo "error: no d8/r8 jar (set D8_JAR=...)" >&2; exit 1; }

# ---------------------------------------------------------------- stubs ----
echo "==> javac stubs"
rm -rf "$B/classes" "$B/appclasses"; mkdir -p "$B/classes" "$B/appclasses"
javac -nowarn --release 8 -d "$B/classes" $(find "$HERE/stubs" -name '*.java')
jar cf "$B/android-stub.jar" -C "$B/classes" .

# ---------------------------------------------------------------- signer ---
# One debug key for both APKs; the payload can be upgraded in place by
# rebuilding with this same build/ directory.
KS="$B/installtest.keystore"
CERT="$B/installtest.cert.pem"
KEY="$B/installtest.key.pem"
if [ ! -f "$KS" ]; then
	echo "==> generating $KS (debug key, SHA1 signatures)"
	keytool -genkeypair -keystore "$KS" -storepass android -keypass android \
		-alias installtest -keyalg RSA -keysize 2048 -validity 10000 \
		-dname "CN=InstallTest, O=Cyano3DS, C=US" >/dev/null 2>&1
fi
if [ ! -f "$CERT" ] || [ ! -f "$KEY" ]; then
	echo "==> exporting keystore for the -noattr re-sign"
	keytool -importkeystore -noprompt \
		-srckeystore "$KS" -srcstorepass android -srckeypass android -srcalias installtest \
		-destkeystore "$B/installtest.p12" -deststoretype PKCS12 \
		-deststorepass android -destkeypass android >/dev/null 2>&1
	openssl pkcs12 -in "$B/installtest.p12" -passin pass:android -nokeys \
		-out "$CERT" 2>/dev/null
	openssl pkcs12 -in "$B/installtest.p12" -passin pass:android -nocerts -nodes \
		-out "$KEY" 2>/dev/null
fi

# build_apk <name> <manifest> <srcdir> <package>
build_apk() {
	local name="$1" manifest="$2" srcdir="$3" pkg="$4"
	echo "==> $name: javac"
	rm -rf "$B/appclasses"; mkdir -p "$B/appclasses"
	javac -nowarn --release 8 -classpath "$B/android-stub.jar" \
		-d "$B/appclasses" $(find "$srcdir" -name '*.java')
	if ( cd "$B/appclasses" && find . -name '*.class' | grep -qE '^\./android/' ); then
		echo "error: stub classes leaked into $name" >&2; exit 1
	fi

	echo "==> $name: d8"
	rm -rf "$B/dex"; mkdir -p "$B/dex"
	java -cp "$D8_JAR" com.android.tools.r8.D8 \
		--min-api 8 --lib "$B/android-stub.jar" \
		--output "$B/dex" $(find "$B/appclasses" -name '*.class')
	cp "$B/dex/classes.dex" "$B/classes.dex"

	echo "==> $name: manifest + arsc"
	python3 "$TOOLS/mkmanifest.py" "$manifest" "$B/AndroidManifest.xml"
	python3 "$TOOLS/mkres.py" "$B/resources.arsc" "$pkg"

	rm -f "$B/unsigned.apk"
	( cd "$B" && zip -q -X -9 unsigned.apk AndroidManifest.xml classes.dex resources.arsc )

	rm -f "$OUT/$name.apk"
	cp "$B/unsigned.apk" "$OUT/$name.apk"
	jarsigner -keystore "$KS" -storepass android -keypass android \
		--digestalg SHA1 -sigalg SHA1withRSA "$OUT/$name.apk" installtest >/dev/null

	unzip -p "$OUT/$name.apk" META-INF/INSTALLT.SF > "$B/INSTALLT.SF"
	openssl smime -sign -binary -noattr -md sha1 -in "$B/INSTALLT.SF" \
		-signer "$CERT" -inkey "$KEY" -outform DER -nodetach \
		-out "$B/INSTALLT.RSA"
	if openssl asn1parse -inform DER -in "$B/INSTALLT.RSA" | grep -q 'signingTime'; then
		echo "error: re-signed block still carries signingTime" >&2; exit 1
	fi
	zip -q -d "$OUT/$name.apk" 'META-INF/INSTALLT.RSA' || true
	rm -rf "$B/stage"; mkdir -p "$B/stage/META-INF"
	cp "$B/INSTALLT.RSA" "$B/stage/META-INF/INSTALLT.RSA"
	( cd "$B/stage" && zip -q -X -9 "$OUT/$name.apk" META-INF/INSTALLT.RSA )

	unzip -l "$OUT/$name.apk" | grep -q 'resources.arsc' || {
		echo "error: resources.arsc missing from $name" >&2; exit 1; }
	unzip -l "$OUT/$name.apk" | grep -q 'META-INF/INSTALLT.RSA' || {
		echo "error: v1 signature block missing from $name" >&2; exit 1; }
}

build_apk Hello "$HERE/hello/AndroidManifest.xml" "$HERE/hello-src" \
	com.cyano3ds.hello
build_apk InstallTest "$HERE/AndroidManifest.xml" "$HERE/src" \
	com.cyano3ds.installtest

echo
ls -l "$OUT/Hello.apk" "$OUT/InstallTest.apk"
sha256sum "$OUT/Hello.apk" "$OUT/InstallTest.apk" | cut -c1-32
echo
echo "card layout:"
echo "  /CYANO3DS/InstallTest.apk   -> installed at boot as a system app"
echo "  /apks/hello.apk             -> the payload, NOT under CYANO3DS"
