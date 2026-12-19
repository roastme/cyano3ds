#!/bin/bash
# cm9-rootless.sh - build CyanogenMod 9.1 (Android 4.0.4 / ICS, API 15) for
# the New 3DS without root.
#
# Forked from cm7-rootless.sh for the OLD-RELEASE `ics` tree.  The apt sources
# still come from old-releases.ubuntu.com (Ubuntu 12.04 precise).  This script
# shares NOTHING with the CM7 cache: separate $LOCAL, chroot, repo launcher and
# logs, and a separate source tree at /cm9 inside the chroot.
#
# Replaces setup-chroot.sh (which needs sudo for debootstrap, mount and chroot)
# and cr-run.sh.  Nothing here calls sudo.  The 12.04 chroot runs under proot
# (fake root, ptrace based), and debootstrap's first stage runs under fakeroot.
#
# Usage:
#   bash port/scripts/cm9-rootless.sh                 # every stage, in order
#   bash port/scripts/cm9-rootless.sh tools bootstrap # selected stages
#   bash port/scripts/cm9-rootless.sh run 'cmd'       # a command inside the chroot
#
# Stages (each one is re-runnable):
#   tools      proot, fuse2fs, debootstrap 1.0.81, 2012 Ubuntu keyring
#   image      verify the existing ext4 image is mounted rw (see CM9_IMAGE)
#   bootstrap  Ubuntu 12.04 (precise) into $CHROOT
#   chroot     apt sources, build dependencies (OpenJDK 6, gcc 4.6, python 2.7)
#   sync       CM9.1 `ics` source, host repo launcher (Python 3)
#   port       device tree only (host script; no svox, no local manifests)
#   build      lunch cm_nintendo3ds-userdebug && make droidcore (in chroot)
#   package    build-cm9-source.sh (host; verify-only packaging)
#
# Locations (all overridable):
#   CM9_DIR     CM9.1 source tree.  Default: $HOME/cm9/cm9-mnt/cm9-src
#   CM9_IMAGE   required ext4 image holding that tree.  Already created and
#               mounted read-write; this script never recreates it.  Default:
#               $HOME/cm9/cm9.img
#   CM9_MNT     mount point for CM9_IMAGE.  Default: $HOME/cm9/cm9-mnt
#   LOCAL       tools and chroot cache.  Default: $HOME/.cache/cm9-rootless
#               (local disk: debootstrap refuses a FUSE target)
#   JOBS        repo sync parallelism.  Default: 3 (GitHub rate-limits higher)
#   BUILD_J     make -j for droidcore.  Default: 2 (the docs' number)
#   LOGS        per-stage logs.  Default: $REPO/out/cm9-logs

set -euo pipefail

PORT_SCRIPTS="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$PORT_SCRIPTS/../.." && pwd)"
. "$PORT_SCRIPTS/../pins.sh"
ROOTLESS_FLAVOR=cm9
ROOTLESS_ARCH=amd64
. "$PORT_SCRIPTS/lib/rootless-common.sh"

CM9_DIR="${CM9_DIR:-$HOME/cm9/cm9-mnt/cm9-src}"
CM9_IMAGE="${CM9_IMAGE:-$HOME/cm9/cm9.img}"
CM9_MNT="${CM9_MNT:-$HOME/cm9/cm9-mnt}"
LOCAL="${LOCAL:-$HOME/.cache/cm9-rootless}"
TOOLS="$LOCAL/tools"
CHROOT="$LOCAL/chroot"
LOGS="${LOGS:-$REPO/out/cm9-logs}"
JOBS="${JOBS:-3}"
BUILD_J="${BUILD_J:-2}"

# The source tree is bind-mounted at /cm9 inside the chroot, and the repo at
# /port, so the build sees the same files the host scripts edit.
if [ -n "$CM9_IMAGE" ]; then
	SRC_ROOT="$CM9_MNT/cm9-src"
else
	SRC_ROOT="$CM9_DIR"
fi

LIBDIR="$TOOLS/usr/lib/x86_64-linux-gnu"
export LD_LIBRARY_PATH="$LIBDIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
PROOT="$TOOLS/usr/bin/proot"
FUSE2FS="$TOOLS/usr/bin/fuse2fs"
DBS="$TOOLS/dbs/usr/sbin/debootstrap"
export DEBOOTSTRAP_DIR="$TOOLS/dbs/usr/share/debootstrap"
KEYRING="$TOOLS/kr/usr/share/keyrings/ubuntu-archive-keyring.gpg"
CM_MANIFEST="https://github.com/CyanogenMod/android.git"

# Run a command inside the 12.04 chroot as fake root.
inchroot() {
	rootless_inchroot /cm9 "$SRC_ROOT" "$@"
}

TMP_DIR="$SRC_ROOT/../cm9-tmp"

# ---------------------------------------------------------------------------
stage_tools() {
	rootless_stage_tools cm9
}

# ---------------------------------------------------------------------------
# The CM9 source image already exists and is already mounted read-write.
# Never recreate or reformat it: only mount it if the mount is absent.
stage_image() {
	say "image: verify $CM9_IMAGE is mounted read-write at $CM9_MNT"
	[ -n "$CM9_IMAGE" ] || die "CM9_IMAGE must name the existing source image"
	[ -f "$CM9_IMAGE" ] || die "no image at $CM9_IMAGE (this stage never creates one)"
	mkdir -p "$CM9_MNT"
	if ! grep -q " $CM9_MNT fuse" /proc/mounts; then
		# fakeroot: git creates pack and object files with O_RDWR and mode 0444;
		# without this option FUSE refuses the open.  default_permissions does not help.
		"$FUSE2FS" -o rw,fakeroot "$CM9_IMAGE" "$CM9_MNT"
		sleep 1
	fi
	grep -q " $CM9_MNT fuse" /proc/mounts || die "image did not mount at $CM9_MNT"
	# /proc/mounts field 4 carries the mount flags; require rw, not merely a mount.
	awk -v m="$CM9_MNT" '$2 == m && $3 ~ /^fuse/ && $4 ~ /(^|,)rw(,|$)/ { ok = 1 } END { exit !ok }' \
		/proc/mounts || die "$CM9_MNT is not mounted read-write"
	[ -d "$SRC_ROOT" ] || die "no source tree at $SRC_ROOT on $CM9_IMAGE"
	echo "    mounted read-write at $CM9_MNT"
}

stage_bootstrap() {
	say "bootstrap: debootstrap precise into $CHROOT (fakeroot stage 1, proot stage 2)"
	[ -x "$PROOT" ] || die "run the tools stage first"
	if ! grep -q precise "$CHROOT/etc/lsb-release" 2>/dev/null; then
		# Stage 1 only.  fakeroot, not proot: proot's tar/dpkg-deb extraction
		# fails silently on this debootstrap (rc 2 after "Extracting adduser").
		# The chroot lives on local disk: debootstrap refuses a FUSE target.
		mkdir -p "$CHROOT"
		fakeroot /bin/sh "$DBS" --foreign --arch=amd64 \
			--keyring="$KEYRING" precise "$CHROOT" "$UBUNTU_MIRROR"
	fi
	fix_initscripts_deb
	if [ ! -f "$CHROOT/var/lib/cm9-stage2-done" ]; then
		inchroot "/debootstrap/debootstrap --second-stage"
		# debootstrap's own completion check looks for etc/os-release, which
		# precise does not have.  Check dpkg instead.
		inchroot "dpkg --configure -a && test -x /usr/bin/dpkg"
		touch "$CHROOT/var/lib/cm9-stage2-done"
	fi
	echo "    bootstrap ok"
}

# ---------------------------------------------------------------------------
stage_chroot() {
	say "chroot: apt sources, build dependencies"
	[ -f "$CHROOT/var/lib/cm9-stage2-done" ] || die "run the bootstrap stage first"
	cat > "$CHROOT/etc/apt/sources.list" <<-EOF
		deb $UBUNTU_MIRROR precise main restricted universe multiverse
		deb $UBUNTU_MIRROR precise-updates main restricted universe multiverse
		deb $UBUNTU_MIRROR precise-security main restricted universe multiverse
	EOF
	# proot has no real uids for the apt sandbox user.
	mkdir -p "$CHROOT/etc/apt/apt.conf.d"
	echo 'APT::Sandbox::User "root";' > "$CHROOT/etc/apt/apt.conf.d/99cm9-rootless"
	cp /etc/resolv.conf "$CHROOT/etc/resolv.conf"

	inchroot "apt-get update -qq"
	inchroot "DEBIAN_FRONTEND=noninteractive apt-get install -y -qq apt"
	inchroot "DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
		openjdk-6-jdk make gcc g++ python python-dev \
		git-core curl wget zip unzip bison flex libssl-dev libncurses-dev bc gperf"
	inchroot "DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
		libc6-i386 libc6-dev-i386 zlib1g:i386 libstdc++6:i386"
	# Android 4.0 host tools need X11/OpenGL/32-bit dev libraries that CM7 did not.
	# libxml2-utils provides xsltproc; antlr is needed by ICS's frameworks tools.
	inchroot "DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
		libc6-dev-i386 lib32z1-dev lib32ncurses5-dev lib32readline-gplv2-dev \
		libgl1-mesa-dev libx11-dev libreadline-dev libsdl1.2-dev mingw32 \
		libswitch-perl python-markdown zlib1g-dev libxml2-utils antlr"
	inchroot "ln -sf /usr/lib/i386-linux-gnu/libstdc++.so.6 /usr/lib/gcc/x86_64-linux-gnu/4.6/32/libstdc++.so 2>/dev/null || true"
	inchroot "ln -sf /lib/i386-linux-gnu/libz.so.1 /lib/i386-linux-gnu/libz.so 2>/dev/null || true"
	inchroot "[ -e /usr/include/asm ] || ln -s x86_64-linux-gnu/asm /usr/include/asm"

	# No repo tool in the chroot: the sync runs on the host (stage sync).
	inchroot "git config --global user.name cm9-build; git config --global user.email cm9-build@localhost; git config --global color.ui false"
	echo "    chroot ok"
}

# ---------------------------------------------------------------------------
stage_sync() {
	# Runs on the host, not under proot.  git writes pack files with mode 0444
	# and then writes to them; proot's permission emulation refuses that.  The
	# ics manifest is a plain manifest, so the current repo launcher (Python 3)
	# reads it fine.  The chroot's Python 2 repo is not needed here.  No local
	# manifests: the ics manifest already points external/svox at AOSP.
	say "sync: CM9.1 ics into $CM9_DIR (host git, host python3)"
	bash "$PORT_SCRIPTS/check-deps.sh" cm7
	REPO_LAUNCHER="$LOCAL/repo"
	fetch "$REPO_LAUNCHER_URL" "$REPO_LAUNCHER" "$REPO_LAUNCHER_SHA256"
	chmod +x "$REPO_LAUNCHER"
	mkdir -p "$SRC_ROOT"
	# Commit identity for repo's own commits, without touching the host git config.
	export GIT_AUTHOR_NAME=cm9-build GIT_AUTHOR_EMAIL=cm9-build@localhost \
		GIT_COMMITTER_NAME=cm9-build GIT_COMMITTER_EMAIL=cm9-build@localhost
	cd "$SRC_ROOT"
	if [ ! -d .repo/manifests ]; then
		python3 "$REPO_LAUNCHER" init --no-repo-verify --repo-rev "$REPO_TOOL_REV" \
			-u "$CM_MANIFEST" -b ics
	fi
	# GitHub resets connections and rate-limits parallel fetches.  repo resumes
	# finished projects, so a retry only fetches what is left.  The back-off
	# grows so a retry does not deepen the rate limit.  On an up-to-date tree
	# this is a no-op ("Projects with no operations"), not a re-clone.
	local i wait
	for i in 1 2 3 4 5 6 7 8; do
		echo "    repo sync attempt $i of 8 (-j$JOBS)"
		if python3 "$REPO_LAUNCHER" sync -j"$JOBS" -c --no-tags --no-clone-bundle; then
			echo "    sync ok"
			return 0
		fi
		wait=$((i * 60))
		echo "    sync failed (attempt $i), waiting ${wait}s before retrying"
		sleep "$wait"
	done
	die "repo sync did not finish after 8 attempts (re-run this stage: it resumes)"
}

# ---------------------------------------------------------------------------
stage_port() {
	say "port: ICS device tree (host script)"
	bash "$PORT_SCRIPTS/apply-cm9-device.sh" "$SRC_ROOT"
	echo "    port ok"
}

# ---------------------------------------------------------------------------
stage_build() {
	say "build: lunch cm_nintendo3ds-userdebug && make droidcore -j$BUILD_J (hours)"
	[ -f "$SRC_ROOT/build/envsetup.sh" ] || die "no CM9 tree at $SRC_ROOT (run sync)"
	mkdir -p "$TMP_DIR"
	WD=/cm9 inchroot ". build/envsetup.sh && lunch cm_nintendo3ds-userdebug && make droidcore -j$BUILD_J"
	echo "    build ok"
}

# ---------------------------------------------------------------------------
stage_package() {
	say "package: build-cm9-source.sh on the host"
	CM9_DIR="$SRC_ROOT" bash "$PORT_SCRIPTS/build-cm9-source.sh"
	echo "    package ok. Next: bash $PORT_SCRIPTS/mkinitramfs.sh"
	echo "                      bash $PORT_SCRIPTS/mksd.sh --with-android"
}

# ---------------------------------------------------------------------------
if [ "${1:-}" = "run" ]; then
	shift
	[ -d "$CHROOT" ] || die "no chroot at $CHROOT (run the bootstrap stage)"
	WD=/cm9 inchroot "$*"
	exit $?
fi

rootless_run_stages "tools image bootstrap chroot sync port build package" "$@"
