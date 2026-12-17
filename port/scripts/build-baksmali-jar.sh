#!/bin/bash
# build-baksmali-jar.sh - build a fat executable baksmali.jar from Maven.
#
# Companion of build-smali-jar.sh: `smali.jar` assembles, `baksmali.jar`
# disassembles.  The app patches under port/userland/ (terminal, ...) need
# baksmali to open an APK's classes.dex, edit smali and reassemble.
#
# Usage:  bash port/scripts/build-baksmali-jar.sh
#
# Result: tools/baksmali.jar (Main-Class org.jf.baksmali.Main)

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
TOOLS="$REPO/tools"
. "$REPO/port/pins.sh"
M2="$MAVEN_CENTRAL_URL"

say() { printf '\n==> %s\n' "$*"; }

command -v unzip >/dev/null || { echo "error: unzip missing" >&2; exit 1; }
command -v java >/dev/null || { echo "error: java (JRE) missing" >&2; exit 1; }

say "downloading baksmali + dependencies from Maven Central"
SB="$(mktemp -d)"
trap 'rm -rf "$SB"' EXIT
cd "$SB"

# baksmali 2.5.2 and its dependencies, each jar verified against the SHA-256
# pinned in port/pins.sh.
download() {
	local group_path="$1" artifact="$2" version="$3" sha="$4"
	local url="$M2/$group_path/$artifact/$version/$artifact-$version.jar"
	local file="$artifact-$version.jar"
	echo "    $artifact-$version"
	curl -fsSL -o "$file.part" "$url"
	verify_sha256 "$file.part" "$sha" "$file" || { rm -f "$file.part"; return 1; }
	mv "$file.part" "$file"
}

download org/smali baksmali 2.5.2 "$BAKSMALI_JAR_SHA256"
download org/antlr antlr 3.5.2 "$ANTLR_JAR_SHA256"
download org/smali util 2.5.2 "$UTIL_JAR_SHA256"
download org/smali dexlib2 2.5.2 "$DEXLIB2_JAR_SHA256"
download org/antlr antlr-runtime 3.5.2 "$ANTLR_RUNTIME_JAR_SHA256"
download org/antlr stringtemplate 3.2.1 "$STRINGTEMPLATE_JAR_SHA256"
download com/google/guava guava 27.0.1-jre "$GUAVA_JAR_SHA256"
download com/beust jcommander 1.72 "$JCOMMANDER_JAR_SHA256"

say "repackaging into a fat executable jar"
mkdir -p classes
cd classes
for j in ../*.jar; do
	unzip -qo "$j" -d . 2>/dev/null || true
done
rm -f META-INF/*.SF META-INF/*.DSA META-INF/*.RSA 2>/dev/null || true

jar_cfe() {
	local out="$1" main="$2" dir="$3"
	if command -v jar >/dev/null 2>&1; then
		jar cfe "$out" "$main" -C "$dir" .
	else
		# JRE-only hosts still carry the jdk.jartool module.
		java -m jdk.jartool/sun.tools.jar.Main cfe "$out" "$main" -C "$dir" .
	fi
}
jar_cfe "$TOOLS/baksmali.jar" org.jf.baksmali.Main "$SB/classes"

say "built $TOOLS/baksmali.jar"
echo "    size: $(stat -c%s "$TOOLS/baksmali.jar") bytes"
echo "    test: java -jar $TOOLS/baksmali.jar --version"
