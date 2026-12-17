#!/bin/bash
# build-smali-jar.sh - build a fat executable smali.jar from Maven artifacts.
#
# The Maven Central `org.smali:smali` jar has `org.jf.smali.Main` but no
# `Main-Class` manifest, and the CLI needs its dependencies (jcommander, guava,
# antlr, dexlib2, util, stringtemplate).  This script downloads the artifacts
# and repackages them into a single executable jar at tools/smali.jar.
#
# Usage:  bash port/scripts/build-smali-jar.sh
#
# After this, mkinitramfs.sh can build porthelper.jar (the keep-awake helper).
# Without it the initramfs still builds, but the screen will time out on device.

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
TOOLS="$REPO/tools"
. "$REPO/port/pins.sh"
M2="$MAVEN_CENTRAL_URL"

say() { printf '\n==> %s\n' "$*"; }

say "downloading smali + dependencies from Maven Central"
SB="$(mktemp -d)"
cd "$SB"

# smali 2.5.2 and its dependencies (versions pinned to the smali 2.5.2 POM),
# each jar verified against the SHA-256 pinned in port/pins.sh.
download() {
	local group_path="$1" artifact="$2" version="$3" sha="$4"
	local url="$M2/$group_path/$artifact/$version/$artifact-$version.jar"
	local file="$artifact-$version.jar"
	echo "    $artifact-$version"
	curl -fsSL -o "$file.part" "$url"
	verify_sha256 "$file.part" "$sha" "$file" || { rm -f "$file.part"; return 1; }
	mv "$file.part" "$file"
}

download org/smali smali 2.5.2 "$SMALI_JAR_SHA256"
download org/antlr antlr 3.5.2 "$ANTLR_JAR_SHA256"
download org/smali util 2.5.2 "$UTIL_JAR_SHA256"
download org/smali dexlib2 2.5.2 "$DEXLIB2_JAR_SHA256"
download org/antlr antlr-runtime 3.5.2 "$ANTLR_RUNTIME_JAR_SHA256"
download org/antlr stringtemplate 3.2.1 "$STRINGTEMPLATE_JAR_SHA256"
download com/google/guava guava 27.0.1-jre "$GUAVA_JAR_SHA256"
download com/beust jcommander 1.72 "$JCOMMANDER_JAR_SHA256"

say "repackaging into a fat executable jar"
# Extract all jars into one directory, then re-jar with a Main-Class manifest.
mkdir -p classes
cd classes
for j in ../*.jar; do
	unzip -qo "$j" -d . 2>/dev/null || true
done
# Remove signature files (they break the fat jar).
rm -f META-INF/*.SF META-INF/*.DSA META-INF/*.RSA 2>/dev/null || true

# Build the fat jar with a Main-Class manifest.
jar cfe "$TOOLS/smali.jar" org.jf.smali.Main .

cd /
rm -rf "$SB"

say "built $TOOLS/smali.jar"
echo "    size: $(stat -c%s "$TOOLS/smali.jar") bytes"
echo "    test: java -jar $TOOLS/smali.jar --version"
