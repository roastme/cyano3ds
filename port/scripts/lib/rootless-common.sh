# port/scripts/lib/rootless-common.sh - shared helpers for the cm*-rootless.sh
# proot build drivers.
#
# Each driver sources port/pins.sh and this file, then sets:
#   ROOTLESS_FLAVOR   cm6 / cm7 / cm9 (used for stage markers and log names)
#   ROOTLESS_ARCH     amd64 / i386 (initscripts .deb architecture)
#   ROOTLESS_LINUX32  set to 1 for the i386 CM6 chroot (linux32 wrapper)
# The caller also provides REPO, PORT_SCRIPTS, LOCAL, TOOLS, CHROOT, TMP_DIR,
# LOGS, PROOT, DBS, DEBOOTSTRAP_DIR, KEYRING and SRC_ROOT.

say() { echo; echo "==> $*"; }
die() { echo "FATAL: $*" >&2; exit 1; }

# Downloads retry: the old-releases mirror drops connections (curl exit 52).
# With a pinned SHA-256 (third argument), the file is verified before use and
# a cached copy that does not match is re-downloaded.
fetch() {
	local url="$1" out="$2" want="${3:-}" i
	if [ -s "$out" ]; then
		if [ -z "$want" ] || verify_sha256 "$out" "$want" "$out" 2>/dev/null; then
			return 0
		fi
		echo "    cached $out does not match the pinned SHA-256; re-downloading"
		rm -f "$out"
	fi
	for i in 1 2 3 4 5 6; do
		if curl -fsSL --retry 2 -o "$out.part" "$url"; then
			if [ -n "$want" ]; then
				verify_sha256 "$out.part" "$want" "$url" \
					|| { rm -f "$out.part"; die "downloaded file failed SHA-256 verification: $url"; }
			fi
			mv "$out.part" "$out"
			return 0
		fi
		rm -f "$out.part"
		echo "    download failed (try $i), retrying in $((i * 10))s: $url"
		sleep $((i * 10))
	done
	die "could not download $url"
}

# Run a command inside the 12.04 chroot as fake root.
# rootless_inchroot <chroot-bind-dest> <host-source-dir> <command...>
rootless_inchroot() {
	local bind_dst="$1" src="$2"
	shift 2
	mkdir -p "$TMP_DIR"
	local envcmd=(/usr/bin/env -i HOME=/root TERM=xterm LANG=C \
		PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin)
	if [ -n "${ROOTLESS_LINUX32:-}" ]; then
		envcmd+=(/usr/bin/linux32)
	fi
	envcmd+=(/bin/bash -c "$*")
	"$PROOT" -0 -r "$CHROOT" -b /proc -b /dev -b "$REPO:/port" -b "$src:$bind_dst" \
		-b "$TMP_DIR:/tmp" \
		-w "${WD:-/}" \
		"${envcmd[@]}"
}

# Rootless fix to the precise initscripts package: its postinst runs `mount`,
# which needs root.  The cached .deb is repacked with a no-op postinst
# (gzip, because precise's dpkg cannot read zst).
fix_initscripts_deb() {
	local marker="$CHROOT/var/lib/${ROOTLESS_FLAVOR}-rootless-initscripts"
	[ -f "$marker" ] && return 0
	local deb
	deb=$(ls "$CHROOT"/var/cache/apt/archives/initscripts_*_"${ROOTLESS_ARCH}".deb 2>/dev/null | head -1)
	[ -n "$deb" ] || die "no cached initscripts deb under $CHROOT/var/cache/apt/archives"
	local work="$LOCAL/work-initscripts"
	rm -rf "$work"
	dpkg-deb -R "$deb" "$work"
	# Host dpkg-deb >= 1.19 extracts maintainer scripts at 0750 and then refuses
	# to repack them ("maintainer script 'preinst' has bad permissions 750").
	# The 2012 deb carries more than postinst, so normalise all of them.
	for s in preinst postinst prerm postrm; do
		[ -f "$work/DEBIAN/$s" ] && chmod 755 "$work/DEBIAN/$s"
	done
	printf '#!/bin/sh\n# rootless build: init-script setup calls mount, which needs root\nexit 0\n' \
		> "$work/DEBIAN/postinst"
	chmod 755 "$work/DEBIAN/postinst"
	dpkg-deb -Zgzip -b "$work" "$LOCAL/initscripts-rootless.deb" >/dev/null
	mv "$LOCAL/initscripts-rootless.deb" "$deb"
	touch "$marker"
	echo "    repacked initscripts deb"
}

# Install proot/fuse2fs/debootstrap/keyring into $TOOLS.
# rootless_stage_tools <check-deps-stage>
rootless_stage_tools() {
	local deps_stage="${1:-$ROOTLESS_FLAVOR}"
	say "tools: proot, fuse2fs, libtalloc, debootstrap 1.0.81, precise keyring"
	bash "$PORT_SCRIPTS/check-deps.sh" "$deps_stage"
	mkdir -p "$TOOLS/debs"
	cd "$TOOLS/debs"
	# apt-get download needs no root, only a populated package index.
	for p in fuse2fs proot libtalloc2; do
		ls "$p"_*.deb >/dev/null 2>&1 || apt-get download "$p" \
			|| die "apt-get download $p failed (run: apt-get update)"
	done
	local db_deb="${DEBOOTSTRAP_DEB_URL##*/}" kr_deb="${UBUNTU_KEYRING_DEB_URL##*/}"
	fetch "$DEBOOTSTRAP_DEB_URL" "$db_deb" "$DEBOOTSTRAP_DEB_SHA256"
	fetch "$UBUNTU_KEYRING_DEB_URL" "$kr_deb" "$UBUNTU_KEYRING_DEB_SHA256"

	[ -x "$PROOT" ] || { for d in fuse2fs_*.deb proot_*.deb libtalloc2_*.deb; do
		dpkg -x "$d" "$TOOLS"; done; }
	[ -x "$DBS" ] || { mkdir -p "$TOOLS/dbs" && dpkg -x "$db_deb" "$TOOLS/dbs"; }
	[ -f "$KEYRING" ] || { mkdir -p "$TOOLS/kr" && dpkg -x "$kr_deb" "$TOOLS/kr"; }

	# debootstrap mounts /proc and /sys in the target.  Rootless, proot binds
	# /proc and /dev instead, so those mount calls are skipped.  Idempotent.
	sed -i 's|^\t\tin_target mount -t proc proc /proc$|\t\ttrue  # rootless: proot bind-mounts /proc|; s|^\t\t\tin_target mount -t sysfs sysfs /sys$|\t\t\ttrue|' \
		"$DEBOOTSTRAP_DIR/functions"

	"$PROOT" -V >/dev/null 2>&1 || die "proot does not run (see $TOOLS)"
	echo "    tools ok"
}

# Run the requested stage_* functions (or all of $1 when none are given),
# logging each one to $LOGS/<stage>.log.
rootless_run_stages() {
	local all="$1"
	shift
	local stages="${*:-$all}"
	mkdir -p "$LOGS" "$LOCAL"
	local s log
	for s in $stages; do
		log="$LOGS/$s.log"
		echo "### stage $s (log: $log)"
		# Not inside an `if`: bash ignores set -e there, so a failing step would
		# be swallowed.  The ERR trap names the stage instead.
		CUR_STAGE="$s"
		trap 'echo "FATAL: stage $CUR_STAGE failed (full output: $LOGS/$CUR_STAGE.log)" >&2' ERR
		"stage_$s" 2>&1 | tee -a "$log"
		trap - ERR
	done
	echo; echo "all requested stages done"
}
