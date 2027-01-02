# port/pins.sh - pinned upstream build inputs (URLs, commits/tags, SHA-256).
#
# Sourced by the port/scripts/*.sh build scripts so every fetched input is
# pinned and verified in one place.  Bash syntax (the scripts are bash).

# ---------------------------------------------------------------------------
# Ubuntu 12.04 (precise) rootless chroot tools
# ---------------------------------------------------------------------------
# Ubuntu 12.04's apt cannot speak HTTPS without apt-transport-https, so the
# chroot's apt sources and debootstrap's mirror stay on HTTP (apt verifies
# packages through the signed Release files).  Direct downloads use HTTPS and
# are checked against the SHA-256 hashes below.
UBUNTU_MIRROR="http://old-releases.ubuntu.com/ubuntu"
UBUNTU_DEBS_URL="https://old-releases.ubuntu.com/ubuntu"

DEBOOTSTRAP_VERSION="1.0.81ubuntu3.3"
DEBOOTSTRAP_DEB_URL="$UBUNTU_DEBS_URL/pool/main/d/debootstrap/debootstrap_${DEBOOTSTRAP_VERSION}_all.deb"
DEBOOTSTRAP_DEB_SHA256="a14657f2f184ac91e411eda1769ba037e43e0b375cf5ad86b555de24b1f8aa47"

UBUNTU_KEYRING_VERSION="2012.05.19"
UBUNTU_KEYRING_DEB_URL="$UBUNTU_DEBS_URL/pool/main/u/ubuntu-keyring/ubuntu-keyring_${UBUNTU_KEYRING_VERSION}_all.deb"
UBUNTU_KEYRING_DEB_SHA256="315a58b14eec1e9252b2a2e294f2a4be1ccd043adb58bf5b7f56a538843ed504"

# ---------------------------------------------------------------------------
# repo tool (launcher script and the repo checkout it bootstraps)
# ---------------------------------------------------------------------------
REPO_LAUNCHER_URL="https://storage.googleapis.com/git-repo-downloads/repo"
REPO_LAUNCHER_SHA256="d5a78beb87231cadcab6cf40a4db7ea563db70e67a21c249c99090fed6b448a7"
# Tag v2.75 (tag object b7ba5d64...); the commit is what repo checks out.
REPO_TOOL_REV="16f1a021f00cb62b8cc8b46e60b4a62060a37dac"

# ---------------------------------------------------------------------------
# linux-3ds loader sources (cloned and checked out at these commits)
# ---------------------------------------------------------------------------
FIRM_LINUX_LOADER_URL="https://github.com/linux-3ds/firm_linux_loader.git"
FIRM_LINUX_LOADER_COMMIT="ecb0f0d5a8d8aaafaf5edca279098b52ecfa71a0"

ARM9LINUXFW_URL="https://github.com/linux-3ds/arm9linuxfw.git"
ARM9LINUXFW_COMMIT="206978444c04c65d1fc9e5a841196f7bd1623926"

FIRMTOOL_REPO_URL="https://github.com/TuxSH/firmtool.git"
FIRMTOOL_COMMIT="fdc7085c2394d87ce5dbdfecdf51423e1e7b00a1"

# ---------------------------------------------------------------------------
# 3Beans headless emulator (boot-smoke CI: main branch)
# ---------------------------------------------------------------------------
THREE_BEANS_REPO_URL="https://github.com/roastme/3Beans.git"
THREE_BEANS_COMMIT="ee306d9537bec723ce50e93b2b9ae2f7e26d792c"

# ---------------------------------------------------------------------------
# Maven Central jars for tools/smali.jar and tools/baksmali.jar
# ---------------------------------------------------------------------------
MAVEN_CENTRAL_URL="https://repo1.maven.org/maven2"

SMALI_JAR_SHA256="136c5c4653d6531bd7b6f10f35f8691cb96432e727d30b4d5579826ee01e9419"
BAKSMALI_JAR_SHA256="1ed236266d7dc4907aade0b19a34f77efac25342b63c8ace52e579039941b389"
ANTLR_JAR_SHA256="5ac36c2acfb0a0f3d37dafe20b5b570f2643e2d000c648d44503c2738be643df"
UTIL_JAR_SHA256="4f580a9cff3ebb83cb3fd20bec88e37e4f183796ca652732992611620282daea"
DEXLIB2_JAR_SHA256="5a5c8982d8bd7d6e3bb1a0713049e3c78b719ec32b20f6b619885cec30a0dd61"
ANTLR_RUNTIME_JAR_SHA256="ce3fc8ecb10f39e9a3cddcbb2ce350d272d9cd3d0b1e18e6fe73c3b9389c8734"
STRINGTEMPLATE_JAR_SHA256="f66ce72e965e5301cb0f020e54d2ba6ad76feb91b3cbfc30dbbf00c06a6df6d7"
GUAVA_JAR_SHA256="e1c814fd04492a27c38e0317eabeaa1b3e950ec8010239e400fe90ad6c9107b4"
JCOMMANDER_JAR_SHA256="e0de160b129b2414087e01fe845609cd55caec6820cfd4d0c90fabcc7bdb8c1e"

# ---------------------------------------------------------------------------
# Tracked patches and fetched source tarballs
# ---------------------------------------------------------------------------
LINUX3DS_DELTA_PATCH_SHA256="0fdf436673e22566c2441307225a0fb77ea077e675b82a1995d4d3ac73fe827f"
LINUX3DS_DELTA_PATCH_MD5="207d6cd4c23e916c45355a33ba68f5bb"

BUSYBOX_VERSION="1.36.1"
BUSYBOX_TARBALL_URL="https://busybox.net/downloads/busybox-${BUSYBOX_VERSION}.tar.bz2"
BUSYBOX_TARBALL_SHA256="b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314"

LINUX_VERSION="5.11.22"
LINUX_TARBALL_URL="https://cdn.kernel.org/pub/linux/kernel/v5.x/linux-${LINUX_VERSION}.tar.xz"
LINUX_TARBALL_SHA256="11027c6114eb916edbcc37897226fb6263b2931911d2d5093550473ce1a57600"
LINUX_BASE_COMMIT="b12253cf37981fd8e9c5bbd787683debc5070d4d"

# ---------------------------------------------------------------------------
# CitroGX / picasso (port/gpu/ PICA200 GPU stack; vendored vs fetched)
# ---------------------------------------------------------------------------
# CitroGX is vendored under port/gpu/citrogx/ (see VENDORED.md there, which
# records the same pins); it is not fetched at build time.  PICASSO_REPO is
# the shader assembler CitroGX's CMake needs on PATH / via DEVKITPRO; pin it
# here so the version used to assemble port/gpu/**/*.v.pica is reproducible.
# CITROGX_COMMIT is the commit v1.0 points at, not the annotated tag object.
CITROGX_REPO="https://github.com/EstebanPdN/CitroGX.git"
CITROGX_REF="v1.0"
CITROGX_COMMIT="7fe604e20014d342bad83ae118968ac162aaa2c0"

PICASSO_REPO="https://github.com/devkitPro/picasso.git"
PICASSO_COMMIT="d522455ea59cd5cb9219c699b93eb7750039233c"

# ---------------------------------------------------------------------------
# Verify a downloaded file against a pinned SHA-256 (bash; used via `|| die`).
# ---------------------------------------------------------------------------
verify_sha256() {
	local file="$1" want="$2" label="${3:-$1}" got
	if [ ! -f "$file" ]; then
		printf 'FATAL: missing %s (%s)\n' "$label" "$file" >&2
		return 1
	fi
	got="$(sha256sum "$file" | awk '{print $1}')"
	if [ "$got" != "$want" ]; then
		printf 'FATAL: SHA-256 mismatch for %s\n' "$label" >&2
		printf '  expected: %s\n  got:      %s\n  file:     %s\n' \
			"$want" "$got" "$file" >&2
		return 1
	fi
	return 0
}
