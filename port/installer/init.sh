#!/bin/sh
# Cyano3DS SD-card installer.
#
# This is the /init of the small installer initramfs (built by
# port/scripts/build-installer.sh).  It runs from the 3DS before Android:
#
#   1. find the FAT32 partition that carries installer/ext4-<size>.img.gz;
#   2. present a unified full-screen menu (A = select, B = back) with a
#      persistent compact card-status header: Install/Update Android,
#      Partition manager, or Power off.  The install wizard chooses the ext4
#      size (fresh installs only; CYANO3DS/install-size skips), chooses
#      whether to verify installer/SHA256SUMS (CYANO3DS/install-skip-verify
#      skips), and then asks for final confirmation (CYANO3DS/install-yes
#      skips).  Verification runs before anything is written; a mismatch
#      stops before the card is touched;
#   3. shrink the FAT32 partition and append a Linux (0x83) partition of the
#      chosen size with ctr-part, without moving any file (FAT stays first, so
#      the 3DS and fastboot3DS keep seeing it);
#   4. write the matching empty ext4 image to the new partition;
#   5. copy android/system.img into /system and create /data;
#   6. install the normal initramfs as linux/initramfs.cpio.gz.
#
# It is deliberately idempotent: after a successful run a second boot finds
# the ext4 partition, keeps /data, refreshes /system and powers off again.
#
# The installer FIRM loads installer/initramfs.cpio.gz, so the normal
# Cyano3DS.firm and linux/initramfs.cpio.gz are left alone.  The user boots
# Cyano3DS-Install.firm once, then boots Cyano3DS.firm as usual.
#
# Card files that skip the interactive bits:
#   CYANO3DS/install-size        number of MiB, used instead of the menu
#   CYANO3DS/install-yes         install without the A/B confirmation (also
#                                accepts the downgrade /data-wipe warning)
#   CYANO3DS/install-skip-verify do not check SHA256SUMS (bring-up only)
#   CYANO3DS/install-full-write  write every byte of the image, not just
#                                the non-zero blocks
#   CYANO3DS/partition-manager   enter partition-manager mode directly (or
#                                choose Partition manager from the main menu)
#
# Partition-manager mode shares the card with the install flow and never falls
# through to it.  It shows a persistent compact card-status header (card size,
# FAT32 free, ext4 size/usage/check) and logs the full report to
# CYANO3DS/partmgr.log.  Actions: verify checksums, refresh /system keeping
# /data, check ext4 read-only, wipe/reformat ext4, delete/recreate ext4 at a
# chosen size, delete ext4, and power off.  Every destructive action requires
# an explicit A confirmation and times out to "cancel".

PATH=/bin:/sbin:/usr/bin:/usr/sbin
export PATH
umask 022

LOG=""
SDDEV=""
PART2=""
WHOLE=""
PM_MODE=0
SYS_BLOCK=${SYS_BLOCK:-/sys/class/block}

# Default ext4 size and the sizes this installer directory ships an image for.
# Both are substituted by build-installer.sh from EXT4_MIB / EXT4_SIZES, the
# same values used to build ext4-<size>.img.gz, so a menu entry can never point
# at a missing or differently sized image.  384 MiB is the CM6 default, 512 MiB
# the CM7 one.
EXT4_MIB=@@EXT4_MIB@@
EXT4_SIZES="@@EXT4_SIZES@@"
EXT4_DEFAULT=$EXT4_MIB
EXT4_SECTORS=0
IMG_BYTES=0
IMG=""
CARD_INFO_1=""
CARD_INFO_2=""

cls()
{
	printf '\033[H\033[J' > /dev/tty0 2>/dev/null || true
}

say()
{
	echo "cyano3ds-install: $*"
	echo "<6>cyano3ds-install: $*" > /dev/kmsg 2>/dev/null
	[ -n "$LOG" ] && echo "cyano3ds-install: $*" >> "$LOG" 2>/dev/null
	return 0
}

log_only()
{
	[ -n "$LOG" ] && echo "cyano3ds-install: $*" >> "$LOG" 2>/dev/null
	return 0
}

# Step header with the time since boot, so install.log shows where the
# minutes went.
STEP=0
step()
{
	STEP=$((STEP + 1))
	say "step $STEP: $* [$(/bin/install-progress uptime 2>/dev/null)s]"
}

# The top screen is the only output, and the long steps (up to ~20 min) used
# to print nothing at all.  install-progress redraws a one-line status with
# '\r' and writes a heartbeat to /dev/kmsg once a minute.

die()
{
	say "ERROR: $*"
	sync
	# In partition-manager mode each action runs in a subshell, so an error
	# returns to the menu instead of powering off the console.
	[ "$PM_MODE" = 1 ] && exit 99
	sleep 5
	poweroff -f 2>/dev/null
	while :; do sleep 3600; done
}

mount_sd()
{
	mount -t vfat -o rw "$SDDEV" /mnt/sd 2>/dev/null
}

unmount_sd()
{
	sync
	umount /mnt/sd 2>/dev/null
	LOG=""
}

# ---------------------------------------------------------------------------
# Checksums.  SHA256SUMS holds "hash  card-relative-path" lines; the paths are
# relative to the FAT root.  verify_rel returns 1 when the file is not on the
# card, warns when it is there but not listed, and stops the installer on a
# mismatch (a corrupt copy, or a card assembled from two releases).
# ---------------------------------------------------------------------------
SUMS=/mnt/sd/installer/SHA256SUMS
VERIFIED=""

hash_for()
{
	awk -v p="$1" '$2 == p { print $1; exit }' "$SUMS" 2>/dev/null
}

verified()
{
	case " $VERIFIED " in
		*" $1 "*) return 0 ;;
	esac
	return 1
}

# Human-readable size for the log lines: MiB when the file is that big, else
# KiB (the ext4 image and the device tree are well under 1 MiB).
hsize()
{
	sz=$(stat -c %s "$1" 2>/dev/null) || return 1
	case "$sz" in ''|*[!0-9]*) return 1 ;; esac
	if [ "$sz" -ge 1048576 ]; then
		echo "$((sz / 1048576)) MiB"
	else
		echo "$((sz / 1024)) KiB"
	fi
}

# Check a blocked-gzip .idx index before letting parallel inflate use its
# offsets and lengths as dd arguments.  Fields: member raw_off comp_off comp_len
# zero raw_len; raw ranges must be MiB-aligned, ordered, non-overlapping and
# inside the image.
validate_idx()
{
	idx=$1
	max=$2
	gzmax=$3
	[ -f "$idx" ] || return 1
	case "$max" in ''|*[!0-9]*|0) return 1 ;; esac
	case "$gzmax" in ''|*[!0-9]*|0) return 1 ;; esac
	COUNT=0
	PREV_END=0
	PREV_CEND=0
	EXPECT_M=0
	while read -r M ROFF COFF CLEN ZERO RLEN EXTRA; do
		case "$M" in ''|'#'*) continue ;; esac
		[ -z "$EXTRA" ] || return 1
		for _f in "$M" "$ROFF" "$COFF" "$CLEN" "$ZERO" "$RLEN"; do
			case "$_f" in ''|*[!0-9]*) return 1 ;; esac
		done
		[ "$M" -eq "$EXPECT_M" ] || return 1
		[ "$ZERO" = 0 ] || [ "$ZERO" = 1 ] || return 1
		[ "$RLEN" -gt 0 ] || return 1
		[ "$CLEN" -gt 0 ] || return 1
		[ $((ROFF % 1048576)) -eq 0 ] || return 1
		[ "$ROFF" -ge "$PREV_END" ] || return 1
		[ $((ROFF + RLEN)) -le "$max" ] || return 1
		[ "$COFF" -ge "$PREV_CEND" ] || return 1
		[ $((COFF + CLEN)) -le "$gzmax" ] || return 1
		PREV_END=$((ROFF + RLEN))
		PREV_CEND=$((COFF + CLEN))
		EXPECT_M=$((EXPECT_M + 1))
		COUNT=$((COUNT + 1))
	done < "$idx"
	[ "$COUNT" -gt 0 ]
}

verify_rel()
{
	rel=$1
	f="/mnt/sd/$rel"
	[ -f "$f" ] || return 1
	want=$(hash_for "$rel")
	if [ -z "$want" ]; then
		say "WARNING: $rel is not in installer/SHA256SUMS; not checked"
		return 0
	fi
	say "verifying $rel ($(hsize "$f"))"
	got=$(sha256sum "$f" | cut -d' ' -f1)
	[ "$got" = "$want" ] || \
		die "checksum mismatch: $rel (the card does not match this installer/release)"
	VERIFIED="$VERIFIED $rel"
	say "  ok $rel"
	return 0
}

# ---------------------------------------------------------------------------
# Shared pieces used by the install flow and by partition-manager actions.
# ---------------------------------------------------------------------------
mnt_sd_mounted()
{
	grep -q ' /mnt/sd ' /proc/mounts 2>/dev/null
}

# Unmount every filesystem the installer may have mounted on $PART2 or on the
# loop images.  Leaving /mnt/ext4 mounted makes a later BLKRRPART fail with
# EBUSY (or, worse, lets an image write hit a live ext4 filesystem).
unmount_ext4()
{
	sync
	umount /mnt/ext4 2>/dev/null
	umount /mnt/system 2>/dev/null
	umount /mnt/data 2>/dev/null
	if grep -Eq " /mnt/(ext4|system|data) |(^| )$PART2 " /proc/mounts 2>/dev/null; then
		return 1
	fi
	return 0
}

# die() from any point inside refresh_system must leave no mount behind.
refresh_die()
{
	unmount_ext4
	die "$*"
}

# Refuse to repartition while any card partition or installer mount is active.
assert_unmounted_for_repartition()
{
	unmount_ext4
	unmount_sd
	if grep -Eq " /mnt/(sd|ext4|system|data) |(^| )$PART2 |(^| )$SDDEV " /proc/mounts 2>/dev/null; then
		die "a card partition is still mounted; refusing to repartition"
	fi
	return 0
}

# Remount the FAT partition after repartitioning and flush the buffered
# /tmp/repart.log into $LOG on the card.  /mnt/sd is unmounted during the
# repartition, so a failed remount must dump the buffer to the console/kmsg
# instead of writing it into the unmounted tmpfs mountpoint and losing it.
remount_sd_flush_log()
{
	_dst=$1
	LOG=""
	if ! mount_sd; then
		echo "cyano3ds-install: ERROR: failed to remount $SDDEV after repartition; buffered log:"
		echo "<6>cyano3ds-install: ERROR: failed to remount $SDDEV after repartition" > /dev/kmsg 2>/dev/null
		cat /tmp/repart.log 2>/dev/null
		cat /tmp/repart.log > /dev/kmsg 2>/dev/null
		rm -f /tmp/repart.log
		die "failed to remount $SDDEV on /mnt/sd after repartition"
	fi
	LOG=$_dst
	mkdir -p "${_dst%/*}" 2>/dev/null
	cat /tmp/repart.log >> "$LOG" 2>/dev/null
	rm -f /tmp/repart.log
}

# Machine-readable ext4 start/sector count straight from the MBR, not /sys:
# /sys may still describe a deleted or resized partition.
mbr_ext4_geom()
{
	INFO=$(/bin/partmgr info "$WHOLE" 2>/dev/null) || return 1
	echo "$INFO" | grep -q '^MBR .* ext4 ' || return 1
	LINE=$(echo "$INFO" | sed -n 's/^EXT4-GEOM LBA \([0-9][0-9]*\) SECTORS \([0-9][0-9]*\)$/\1 \2/p')
	[ -n "$LINE" ] || return 1
	set -- $LINE
	[ "$#" -eq 2 ] || return 1
	MBR_START=$1
	MBR_SECTORS=$2
	[ "$MBR_SECTORS" -gt 0 ] 2>/dev/null || return 1
	return 0
}

# Cross-check the kernel's partition geometry against the MBR before writing.
sys_geom_matches()
{
	[ -b "$PART2" ] || return 1
	if [ -r "$SYS_BLOCK/${PART2##*/}/start" ] && \
	   [ -r "$SYS_BLOCK/${PART2##*/}/size" ]; then
		[ "$(cat "$SYS_BLOCK/${PART2##*/}/start" 2>/dev/null)" = "$1" ] || return 1
		[ "$(cat "$SYS_BLOCK/${PART2##*/}/size" 2>/dev/null)" = "$2" ] || return 1
	else
		[ "$(blockdev --getsz "$PART2" 2>/dev/null)" = "$2" ] || return 1
	fi
	if [ -r "$SYS_BLOCK/${PART2##*/}/dev" ]; then
		SYS_DEV=$(cat "$SYS_BLOCK/${PART2##*/}/dev" 2>/dev/null)
		NODE_HEX=$(stat -c '%t:%T' "$PART2" 2>/dev/null)
		[ -n "$SYS_DEV" ] || return 1
		case "$NODE_HEX" in
			*:*) ;;
			*) return 1 ;;
		esac
		case "$NODE_HEX" in
			*:*:*|:*|*:|*[!0-9a-fA-F:]*) return 1 ;;
		esac
		NODE_DEV="$((0x${NODE_HEX%%:*})):$((0x${NODE_HEX##*:}))"
		[ "$NODE_DEV" = "$SYS_DEV" ] || return 1
	fi
	return 0
}

check_part2_geom()
{
	mbr_ext4_geom || return 1
	sys_geom_matches "$MBR_START" "$MBR_SECTORS"
}

# Wait for the kernel to publish $PART2 with geometry matching the MBR after
# an MBR rewrite.  A stale $PART2 node from an earlier layout is not enough.
wait_for_part2()
{
	if ! mbr_ext4_geom; then
		say "wait_for_part2: no valid ext4 geometry from /bin/partmgr info $WHOLE"
		return 1
	fi
	i=0
	while [ "$i" -lt 10 ]; do
		sys_geom_matches "$MBR_START" "$MBR_SECTORS" && return 0
		PP_ERR=$(partprobe "$WHOLE" 2>&1)
		[ -z "$PP_ERR" ] || say "partprobe: $PP_ERR"
		sys_geom_matches "$MBR_START" "$MBR_SECTORS" && return 0
		sleep 1
		i=$((i + 1))
	done
	say "$PART2 does not match the MBR ext4 geometry (LBA $MBR_START, $MBR_SECTORS sectors)"
	say "  /sys start=$(cat "$SYS_BLOCK/${PART2##*/}/start" 2>/dev/null) size=$(cat "$SYS_BLOCK/${PART2##*/}/size" 2>/dev/null) dev=$(cat "$SYS_BLOCK/${PART2##*/}/dev" 2>/dev/null)"
	say "  mounts: $(grep -E "(^| )($PART2|$WHOLE) | /mnt/" /proc/mounts 2>/dev/null)"
	return 1
}

# Size and shipped image for the current ext4 partition (refresh / wipe).
pm_prep_image()
{
	# After `delete`, the kernel may still have a stale $PART2 node: trust
	# the MBR, not /sys, when deciding whether an ext4 partition exists.
	mbr_ext4_geom || \
		die "no ext4 partition on $WHOLE; run the installer or recreate ext4 first"
	EXT4_START=$MBR_START
	EXT4_SECTORS=$MBR_SECTORS
	case "$EXT4_SECTORS" in ''|*[!0-9]*|0)
		die "invalid ext4 sector count in the MBR of $WHOLE" ;;
	esac
	[ $((EXT4_SECTORS % 2048)) -eq 0 ] || \
		die "ext4 start/size in the MBR is not MiB-aligned; refusing"
	EXT4_MIB=$((EXT4_SECTORS / 2048))
	sys_geom_matches "$EXT4_START" "$EXT4_SECTORS" || \
		die "$PART2 does not match the MBR ext4 geometry (LBA $EXT4_START, $EXT4_SECTORS sectors); reboot before writing"
	IMG_BYTES=$((EXT4_MIB * 1048576))
	if [ -f "/mnt/sd/installer/ext4-$EXT4_MIB.img.gz" ]; then
		IMG="/mnt/sd/installer/ext4-$EXT4_MIB.img.gz"
	elif [ "$EXT4_MIB" = "$EXT4_DEFAULT" ] && \
	     [ -f /mnt/sd/installer/ext4.img.gz ]; then
		IMG=/mnt/sd/installer/ext4.img.gz
	else
		die "installer/ has no ext4-${EXT4_MIB}.img.gz for the ${EXT4_MIB} MiB partition; use the installer directory that created it"
	fi
}

# Checksums for the release files that an image write or /system refresh uses.
verify_write_inputs()
{
	verify_rel installer/production-initramfs.cpio.gz || \
		die "installer/production-initramfs.cpio.gz is missing"
	verify_rel android/system.img || \
		die "android/system.img is missing"
	if [ -n "${IMG:-}" ]; then
		verify_rel "installer/${IMG##*/}" || \
			die "installer/${IMG##*/} is missing"
		verify_rel "installer/${IMG##*/}.idx" || true
	fi
}

# Verify every entry in installer/SHA256SUMS.
pm_verify()
{
	[ -f "$SUMS" ] || die "$SUMS is missing"
	COUNT=0
	while read -r HASH REL; do
		case "$HASH" in ''|'#'*) continue ;; esac
		[ -n "$REL" ] || continue
		COUNT=$((COUNT + 1))
		verify_rel "$REL" || \
			say "WARNING: $REL is listed in SHA256SUMS but missing on the card"
	done < "$SUMS"
	say "checksums: $COUNT checked, all present files match"
}

# Decompress straight into $PART2: one pass instead of gzip -t + gunzip.
# install-progress seeks over the zero chunks (EXT4_BG_*_UNINIT lets ext4
# rebuild the bitmaps itself), or writes every byte with install-full-write.
# Parallel blocked-gzip inflate uses the .idx sidecar when the console has
# more than one core; otherwise the single-stream pipeline runs.
write_ext4_image()
{
	[ -n "$IMG" ] || \
		die "installer/ has no ext4-${EXT4_MIB}.img.gz for the existing ${EXT4_MIB} MiB partition; use the installer directory that created it"
	unmount_ext4 || die "$PART2 is still mounted; refusing to write the ext4 image"
	FULL=""
	[ -e /mnt/sd/CYANO3DS/install-full-write ] && FULL="-f"
	if [ -n "$FULL" ]; then
		step "writing the ext4 image (${EXT4_MIB} MiB, full write)"
	else
		step "writing the ext4 image (${EXT4_MIB} MiB)"
	fi
	NCPU=1
	if [ -r /sys/devices/system/cpu/online ]; then
		ONLINE=$(cat /sys/devices/system/cpu/online 2>/dev/null)
		case "$ONLINE" in
			*-*) NCPU=$(( ${ONLINE##*-} - ${ONLINE%%-*} + 1 )) ;;
			''|*[!0-9]*) NCPU=1 ;;
			*) NCPU=$((ONLINE + 1)) ;;
		esac
	fi
	case "$NCPU" in ''|*[!0-9]*) NCPU=1 ;; esac
	[ "$NCPU" -ge 1 ] && [ "$NCPU" -le 8 ] || NCPU=1

	USE_IDX=0
	if [ "$NCPU" -gt 1 ] && [ -f "$IMG.idx" ]; then
		IMG_GZ_BYTES=$(stat -c %s "$IMG" 2>/dev/null)
		if verified "installer/${IMG##*/}.idx" && \
		   validate_idx "$IMG.idx" "$IMG_BYTES" "$IMG_GZ_BYTES"; then
			USE_IDX=1
		else
			say "WARNING: installer/${IMG##*/}.idx is unverified or invalid; falling back to single-stream gunzip"
		fi
	fi
	RC=0
	if [ "$USE_IDX" = 1 ]; then
		say "writing the ext4 image in parallel ($NCPU cores, blocked gzip)"
		rm -f /tmp/chunk.*.rc /tmp/chunk.*
		NJOBS=0
		IDX_LINE=0
		while read M ROFF COFF CLEN ZERO RLEN; do
			case "$M" in ''|'#'*) continue ;; esac
			IDX_LINE=$((IDX_LINE + 1))
			if [ "$ZERO" = 1 ] && [ -z "$FULL" ]; then
				continue
			fi
			(
				tail -c +$((COFF + 1)) "$IMG" 2>/dev/null \
				  | head -c "$CLEN" 2>/dev/null \
				  | gunzip -c > "/tmp/chunk.$IDX_LINE" 2>/dev/null
				# $? is only gunzip's (no pipefail in busybox sh): a
				# failing tail/head shows up as a short chunk, so the
				# inflated size must match the index's raw length.
				if [ $? -ne 0 ] || \
				   [ "$(stat -c %s "/tmp/chunk.$IDX_LINE" 2>/dev/null)" != "$RLEN" ]; then
					echo 1 > "/tmp/chunk.$IDX_LINE.rc"
				else
					dd if="/tmp/chunk.$IDX_LINE" of="$PART2" \
					  bs=1048576 seek=$((ROFF / 1048576)) \
					  conv=notrunc 2>/dev/null
					echo $? > "/tmp/chunk.$IDX_LINE.rc"
				fi
				rm -f "/tmp/chunk.$IDX_LINE"
			) &
			NJOBS=$((NJOBS + 1))
			if [ "$NJOBS" -ge "$NCPU" ]; then
				wait
				NJOBS=0
				for f in /tmp/chunk.*.rc; do
					[ -e "$f" ] || continue
					[ "$(cat "$f" 2>/dev/null)" = 0 ] || RC=1
					rm -f "$f"
				done
			fi
		done < "$IMG.idx"
		[ "$NJOBS" -gt 0 ] && wait
		for f in /tmp/chunk.*.rc; do
			[ -e "$f" ] || continue
			[ "$(cat "$f" 2>/dev/null)" = 0 ] || RC=1
			rm -f "$f"
		done
		rm -f /tmp/chunk.*
		if [ "$RC" -ne 0 ]; then
			die "writing the ext4 image failed (parallel inflate); run the installer again"
		fi
	else
		rm -f /tmp/ext4-img.bad
		( gunzip -c "$IMG" || : > /tmp/ext4-img.bad ) | \
			/bin/install-progress $FULL write "$PART2" ext4 "$IMG_BYTES"
		RC=$?
		if [ "$RC" -ne 0 ] || [ -f /tmp/ext4-img.bad ]; then
			die "writing the ext4 image failed (rc=$RC); run the installer again"
		fi
	fi
	sync
}

# Mount $PART2, copy the loop-mounted /system image into it, and create or keep
# /data.  This is the shared "refresh /system keeping /data" update path.
refresh_system()
{
	unmount_ext4
	if ! mount -t ext4 -o noatime "$PART2" /mnt/ext4 2>/dev/null; then
		refresh_die "cannot mount the ext4 filesystem on $PART2 (corrupt image or write error); run the installer again"
	fi
	say "ext4 mounted on /mnt/ext4"
	[ -f /mnt/sd/android/system.img ] || refresh_die "/mnt/sd/android/system.img is missing"
	mount -o loop,ro -t ext4 /mnt/sd/android/system.img /mnt/system \
		|| refresh_die "cannot mount android/system.img"
	# Remember the installed SDK before /mnt/ext4/system is replaced, so a
	# switch to an older Android release can wipe the incompatible /data.
	OLD_SDK=$(sed -n 's/^ro\.build\.version\.sdk=\([0-9][0-9]*\).*/\1/p' \
		/mnt/ext4/system/build.prop 2>/dev/null | head -n 1)
	NEW_SDK=$(sed -n 's/^ro\.build\.version\.sdk=\([0-9][0-9]*\).*/\1/p' \
		/mnt/system/build.prop 2>/dev/null | head -n 1)
	case "$OLD_SDK" in ''|*[!0-9]*) OLD_SDK="" ;; esac
	case "$NEW_SDK" in ''|*[!0-9]*) NEW_SDK="" ;; esac
	DOWNGRADE=0
	if [ -d /mnt/ext4/data ] && [ -n "$OLD_SDK" ] && [ -n "$NEW_SDK" ] && \
	   [ "$NEW_SDK" -lt "$OLD_SDK" ]; then
		DOWNGRADE=1
		say "WARNING: Android SDK downgrade (API $OLD_SDK -> $NEW_SDK) will erase /data"
		if [ -e /mnt/sd/CYANO3DS/install-yes ]; then
			say "CYANO3DS/install-yes present; accepting the /data wipe"
		else
			ANS=$(/bin/install-menu --ask-downgrade "$OLD_SDK" "$NEW_SDK" \
				--timeout 60)
			if [ "$ANS" != downgrade ]; then
				unmount_ext4
				say "cancelled at the downgrade warning; the card was not changed"
				[ "$PM_MODE" = 1 ] && return 2
				say "powering off in 5 s"
				for i in 5 4 3 2 1; do
					/bin/install-progress countdown "$i"
					sleep 1
				done
				do_poweroff
			fi
		fi
	fi
	SYS_TOTAL=$(/bin/install-progress size /mnt/system 2>/dev/null)
	step "copying /system into the ext4 partition ($(( ${SYS_TOTAL:-0} / 1048576 )) MiB)"
	rm -rf /mnt/ext4/system
	mkdir -p /mnt/ext4/system
	# cp -a cannot report progress; watch the destination tree instead.
	/bin/install-progress watch /mnt/ext4/system "${SYS_TOTAL:-0}" system &
	WPID=$!
	cp -a /mnt/system/. /mnt/ext4/system/ 2>/tmp/cp.log
	RC=$?
	kill "$WPID" 2>/dev/null
	[ "$RC" -eq 0 ] || { cat /tmp/cp.log; refresh_die "copying /system failed (rc=$RC)"; }
	umount /mnt/system 2>/dev/null
	sync
	[ -x /mnt/ext4/system/bin/app_process ] \
		|| refresh_die "/system/bin/app_process is missing after the copy"

	step "/data"
	if [ "$DOWNGRADE" = 1 ]; then
		say "WARNING: Android SDK downgrade (API $OLD_SDK -> $NEW_SDK); wiping incompatible /data"
		rm -rf /mnt/ext4/data
	fi
	if [ ! -d /mnt/ext4/data ]; then
		mkdir -p /mnt/ext4/data
		# A present-but-unmountable or uncopyable seed is fatal: silently
		# skipping it used to print "install complete" over an empty /data.
		# A missing data.img is fine - the seed is normally empty here.
		if [ -f /mnt/sd/android/data.img ]; then
			mount -o loop,ro -t ext4 /mnt/sd/android/data.img /mnt/data \
				2>/dev/null \
				|| refresh_die "cannot mount android/data.img to seed /data; run the installer again"
			say "seeding /data from android/data.img"
			cp -a /mnt/data/. /mnt/ext4/data/ 2>/tmp/cp-data.log \
				|| { cat /tmp/cp-data.log; refresh_die "seeding /data from android/data.img failed; run the installer again"; }
			umount /mnt/data 2>/dev/null
		else
			say "no android/data.img; starting with an empty /data"
		fi
		chown 1000:1000 /mnt/ext4/data 2>/dev/null
		chmod 0771 /mnt/ext4/data 2>/dev/null
	else
		say "existing /data kept"
	fi
	# Always leave $PART2 unmounted so the next repartition cannot hit EBUSY.
	unmount_ext4 || die "cannot unmount the ext4 filesystem from /mnt/ext4"
}

install_prod_initramfs()
{
	step "installing linux/initramfs.cpio.gz"
	mkdir -p /mnt/sd/linux
	if [ -f /mnt/sd/linux/initramfs.cpio.gz ] && \
	   [ ! -f /mnt/sd/linux/initramfs.cpio.gz.pre-ext4 ]; then
		cp -p /mnt/sd/linux/initramfs.cpio.gz \
		      /mnt/sd/linux/initramfs.cpio.gz.pre-ext4 2>/dev/null
	fi
	cp -f "$PROD_INIT" /mnt/sd/linux/initramfs.cpio.gz.tmp \
		|| die "cannot write linux/initramfs.cpio.gz.tmp"
	mv -f /mnt/sd/linux/initramfs.cpio.gz.tmp /mnt/sd/linux/initramfs.cpio.gz \
		|| die "cannot replace linux/initramfs.cpio.gz"
}

do_poweroff()
{
	say "powering off"
	sync
	unmount_ext4
	unmount_sd
	sync
	poweroff -f 2>/dev/null
	while :; do sleep 3600; done
}

# Build a compact two-line card-status summary (each <= 48 chars for the
# 50-col top screen) from `partmgr info` and record the full report in $LOG.
refresh_card_status()
{
	CARD_INFO_1="Card: $WHOLE  FAT: $SDDEV"
	CARD_INFO_2="ext4: unknown"
	_info=$(/bin/partmgr info "$WHOLE" 2>/dev/null) || return 0
	log_only "--- card status ---"
	printf '%s\n' "$_info" | while IFS= read -r _line; do
		log_only "$_line"
	done
	_parsed=$(printf '%s\n' "$_info" | awk '
		/^card:/ { card = int($2 + 0.5) }
		/^FAT32 free:/ { fatf = int($3 + 0.5) }
		/^ext4: none$/ { ext = "none" }
		/^ext4: no valid/ { ext = "invalid superblock" }
		/^ext4: [0-9]/ {
			sz = int($2 + 0.5)
			used = int($4 + 0.5)
			has_ext = 1
		}
		/^ext4 check: clean$/ { clean = 1 }
		END {
			if (card > 0)
				printf "Card: %d MiB  FAT free: %d MiB\n", card, fatf
			else
				printf "Card: unknown\n"
			if (ext != "")
				printf "ext4: %s\n", ext
			else if (has_ext)
				printf "ext4: %d MiB (%d used, %s)\n", sz, used, (clean ? "clean" : "check!")
			else
				printf "ext4: none\n"
		}
	')
	_l1=$(printf '%s\n' "$_parsed" | sed -n '1p')
	_l2=$(printf '%s\n' "$_parsed" | sed -n '2p')
	[ -n "$_l1" ] && CARD_INFO_1="$_l1"
	[ -n "$_l2" ] && CARD_INFO_2="$_l2"
	return 0
}

# ---------------------------------------------------------------------------
# Partition-manager actions.  Each runs in a subshell so die() returns to the
# menu; every destructive action has already passed its A/B confirmation.
# ---------------------------------------------------------------------------
pm_action_refresh()
{
	ANS=$(/bin/install-menu --ask-refresh \
		--info "$CARD_INFO_1" --info "$CARD_INFO_2" --timeout 30)
	[ "$ANS" = refresh ] || { log_only "refresh cancelled; the card was not changed"; return 2; }
	cls
	/bin/partmgr check "$WHOLE" || \
		die "ext4 check failed; refusing to refresh /system"
	IMG=""
	verify_write_inputs
	refresh_system
	RC=$?
	[ "$RC" -eq 0 ] || return "$RC"
	install_prod_initramfs
	say "refresh complete; /data kept"
}

pm_action_wipe()
{
	pm_prep_image
	ANS=$(/bin/install-menu --ask-wipe "$EXT4_MIB" \
		--info "$CARD_INFO_1" --info "$CARD_INFO_2" --timeout 30)
	[ "$ANS" = wipe ] || { log_only "wipe cancelled; the card was not changed"; return 2; }
	cls
	verify_write_inputs
	unmount_ext4 || die "$PART2 is still mounted; refusing to wipe ext4"
	write_ext4_image
	refresh_system
	RC=$?
	[ "$RC" -eq 0 ] || return "$RC"
	install_prod_initramfs
	say "wipe complete; /system refreshed and /data reset"
}

pm_action_recreate()
{
	SHIPPED=""
	for s in $EXT4_SIZES; do
		[ -f "/mnt/sd/installer/ext4-$s.img.gz" ] && SHIPPED="$SHIPPED $s"
	done
	[ -n "$SHIPPED" ] || die "installer/ ships no ext4 images"
	while :; do
		SIZE=$(/bin/install-menu --default "$EXT4_DEFAULT" \
			--info "$CARD_INFO_1" --info "$CARD_INFO_2" \
			--timeout 30 $SHIPPED)
		[ "$SIZE" = back ] && { log_only "recreate cancelled; the card was not changed"; return 2; }
		[ -n "$SIZE" ] || SIZE=$EXT4_DEFAULT
		ANS=$(/bin/install-menu --ask-recreate "$SIZE" \
			--info "$CARD_INFO_1" --info "$CARD_INFO_2" --timeout 30)
		[ "$ANS" = back ] && continue
		[ "$ANS" = recreate ] && break
		log_only "recreate cancelled; the card was not changed"
		return 2
	done
	cls

	IMG="/mnt/sd/installer/ext4-$SIZE.img.gz"
	EXT4_MIB=$SIZE
	EXT4_SECTORS=$((SIZE * 2048))
	IMG_BYTES=$((SIZE * 1048576))
	verify_write_inputs

	assert_unmounted_for_repartition
	/bin/ctr-part -r -e "$SIZE" -m 512 "$WHOLE" > /tmp/repart.log 2>&1
	RC=$?
	cat /tmp/repart.log
	LOG=/tmp/repart.log
	if [ "$RC" -ne 0 ]; then
		remount_sd_flush_log /mnt/sd/CYANO3DS/partmgr.log
		die "ctr-part recreate failed (rc=$RC); the card was not changed"
	fi
	if ! wait_for_part2; then
		remount_sd_flush_log /mnt/sd/CYANO3DS/partmgr.log
		die "partition table updated but $PART2 is not present; reboot and retry"
	fi
	remount_sd_flush_log /mnt/sd/CYANO3DS/partmgr.log
	write_ext4_image
	refresh_system
	RC=$?
	[ "$RC" -eq 0 ] || return "$RC"
	install_prod_initramfs
	say "recreate complete; ext4 is ${SIZE} MiB"
}

pm_action_delete()
{
	ANS=$(/bin/install-menu --ask-delete \
		--info "$CARD_INFO_1" --info "$CARD_INFO_2" --timeout 30)
	[ "$ANS" = delete ] || { log_only "delete cancelled; the card was not changed"; return 2; }
	cls
	assert_unmounted_for_repartition
	/bin/partmgr delete --yes "$WHOLE" > /tmp/repart.log 2>&1
	RC=$?
	cat /tmp/repart.log
	LOG=/tmp/repart.log
	remount_sd_flush_log /mnt/sd/CYANO3DS/partmgr.log
	[ "$RC" -eq 0 ] || \
		die "deleting ext4 failed (rc=$RC); the card was not changed"
	say "ext4 entry removed; FAT32 restored to the full card"
	say "ext4 data is unreachable; run the installer to recreate ext4"
}

# run_partmgr [direct]: direct=1 when entered via CYANO3DS/partition-manager
# (never returns to main menu); direct=0 when entered from the main menu
# (B returns to the main menu).
run_partmgr()
{
	PM_DIRECT=${1:-1}
	PM_MODE=1
	mkdir -p /mnt/sd/CYANO3DS
	LOG=/mnt/sd/CYANO3DS/partmgr.log
	{
		echo
		echo "=== Cyano3DS partition manager $(date 2>/dev/null) ==="
	} >> "$LOG"
	log_only "partition manager mode; FAT: $SDDEV, ext4: $PART2"

	while :; do
		unmount_ext4
		mnt_sd_mounted || mount_sd || die "cannot mount $SDDEV"
		LOG=/mnt/sd/CYANO3DS/partmgr.log
		refresh_card_status
		if [ "$PM_DIRECT" = 0 ]; then
			ACT=$(/bin/install-menu --partmgr --from-main \
				--info "$CARD_INFO_1" --info "$CARD_INFO_2" --timeout 60)
		else
			ACT=$(/bin/install-menu --partmgr \
				--info "$CARD_INFO_1" --info "$CARD_INFO_2" --timeout 60)
		fi
		case "$ACT" in
		verify)
			cls
			( pm_verify ) || say "verification failed (rc=$?); card unchanged"
			/bin/install-menu --pause --timeout 30 >/dev/null
			;;
		check)
			cls
			( /bin/partmgr check "$WHOLE" ) || \
				say "ext4 check reported problems (rc=$?); nothing written"
			/bin/install-menu --pause --timeout 30 >/dev/null
			;;
		refresh)
			( pm_action_refresh ); RC=$?
			if [ "$RC" -ne 2 ]; then
				[ "$RC" -eq 0 ] || say "refresh failed (rc=$RC)"
				/bin/install-menu --pause --timeout 30 >/dev/null
			fi
			;;
		wipe)
			( pm_action_wipe ); RC=$?
			if [ "$RC" -ne 2 ]; then
				[ "$RC" -eq 0 ] || say "wipe failed (rc=$RC)"
				/bin/install-menu --pause --timeout 30 >/dev/null
			fi
			;;
		recreate)
			( pm_action_recreate ); RC=$?
			if [ "$RC" -ne 2 ]; then
				[ "$RC" -eq 0 ] || say "recreate failed (rc=$RC)"
				/bin/install-menu --pause --timeout 30 >/dev/null
			fi
			;;
		delete)
			( pm_action_delete ); RC=$?
			if [ "$RC" -ne 2 ]; then
				[ "$RC" -eq 0 ] || say "delete failed (rc=$RC)"
				/bin/install-menu --pause --timeout 30 >/dev/null
			fi
			;;
		back)
			if [ "$PM_DIRECT" = 0 ]; then
				PM_MODE=0
				LOG=/mnt/sd/CYANO3DS/install.log
				return 0
			fi
			do_poweroff
			;;
		*)
			do_poweroff
			;;
		esac
	done
}

# The kernel starts this script as PID 1; /dev, /proc and /sys may already be
# mounted by the kernel/initramfs, so ignore EBUSY.
mkdir -p /proc /sys /dev /tmp /mnt/sd /mnt/ext4 /mnt/system /mnt/data
mount -t proc proc /proc 2>/dev/null
mount -t sysfs sysfs /sys 2>/dev/null
mount -t devtmpfs devtmpfs /dev 2>/dev/null
# Silence non-emergency kernel printk on tty0 so driver messages do not
# interleave into menus and /dev/kmsg writes are not duplicated on screen.
echo "1 4 1 7" > /proc/sys/kernel/printk 2>/dev/null
[ -e /dev/console ] || mknod /dev/console c 5 1
[ -e /dev/tty0 ]    || mknod /dev/tty0    c 4 0
chmod 0666 /dev/console /dev/tty0 2>/dev/null

say "Cyano3DS SD-card installer"
say "kernel $(uname -r 2>/dev/null)"

# --------------------------------------------------------------------------
# Locate the card.  The installer FIRM was loaded from installer/ on this
# FAT partition, so finding the production initramfs also identifies the right
# device.
# --------------------------------------------------------------------------
# Same discovery shape as the production init (init.sh.in): glob every
# block device, partitions before whole disks, so an enumeration the
# hardcoded list missed (a second virtio disk, mmcblk2, ...) cannot make
# the installer insist there is no card.
PARTCANDS=""
WHOCANDS=""
for d in /dev/vd[a-z]* /dev/mmcblk* /dev/sd[a-z]*; do
	[ -b "$d" ] || continue
	case "$d" in
		*p[0-9]|*[0-9]) PARTCANDS="$PARTCANDS $d" ;;
		*)             WHOCANDS="$WHOCANDS $d" ;;
	esac
done
for d in $PARTCANDS $WHOCANDS; do
	[ -b "$d" ] || continue
	SDDEV="$d"
	if mount_sd; then
		if [ -f /mnt/sd/installer/production-initramfs.cpio.gz ]; then
			break
		fi
		unmount_sd
	fi
	SDDEV=""
done
[ -n "$SDDEV" ] || die "no FAT partition with installer/production-initramfs.cpio.gz found"

mkdir -p /mnt/sd/CYANO3DS
LOG=/mnt/sd/CYANO3DS/install.log
{
	echo
	echo "=== Cyano3DS installer $(date 2>/dev/null) ==="
} >> "$LOG"
say "FAT partition: $SDDEV"

PROD_INIT=/mnt/sd/installer/production-initramfs.cpio.gz
[ -f "$PROD_INIT" ] || die "$PROD_INIT is missing"
[ -f "$SUMS" ] || \
	die "installer/SHA256SUMS is missing; this installer directory is incomplete (rebuild it with build-installer.sh)"

# --------------------------------------------------------------------------
# Work out the whole disk and partition 2 names.  vda1 -> vda + vda2,
# mmcblk0p1 -> mmcblk0 + mmcblk0p2.
# --------------------------------------------------------------------------
case "$SDDEV" in
	*p[0-9])
		WHOLE=${SDDEV%p[0-9]}
		PART2="${WHOLE}p2"
		;;
	*[0-9])
		WHOLE=${SDDEV%[0-9]}
		PART2="${WHOLE}2"
		;;
	*)
		die "cannot derive the whole-disk name from $SDDEV"
		;;
esac
[ -b "$WHOLE" ] || die "whole-disk device $WHOLE is missing"

# --------------------------------------------------------------------------
# Direct partition-manager marker bypasses the main menu and never falls
# through to the installer.
# --------------------------------------------------------------------------
if [ -e /mnt/sd/CYANO3DS/partition-manager ]; then
	say "CYANO3DS/partition-manager present; entering partition manager"
	run_partmgr 1
	do_poweroff
fi

# --------------------------------------------------------------------------
# Unified interactive menu wizard: Main menu -> Size (fresh) -> Verify
# option -> Final confirmation.  B always steps back; timeout on the final
# confirmation cancels safely.  Card marker files (install-yes, install-size,
# install-skip-verify) skip their respective prompts for automation.
# --------------------------------------------------------------------------
FRESH=0
VERIFY=1
AUTO_SIZE=0
AUTO_VERIFY=0

# Helper to prepare existing ext4 geometry when updating.
prep_existing_ext4()
{
	mbr_ext4_geom || die "no ext4 partition in the MBR of $WHOLE"
	EXT4_START=$MBR_START
	EXT4_SECTORS=$MBR_SECTORS
	sys_geom_matches "$EXT4_START" "$EXT4_SECTORS" || \
		die "$PART2 does not match the MBR ext4 geometry (LBA $EXT4_START, $EXT4_SECTORS sectors); reboot before running the installer"
	EXT4_MIB=$((EXT4_SECTORS / 2048))
	IMG=""
	[ -f "/mnt/sd/installer/ext4-$EXT4_MIB.img.gz" ] && \
		IMG="/mnt/sd/installer/ext4-$EXT4_MIB.img.gz"
	EXT4_SECTORS=$((EXT4_MIB * 2048))
	IMG_BYTES=$((EXT4_MIB * 1048576))
}

if [ -e /mnt/sd/CYANO3DS/install-yes ]; then
	refresh_card_status
	if [ -b "$PART2" ]; then
		FRESH=0
		prep_existing_ext4
		STATE=verify
	else
		FRESH=1
		STATE=size
	fi
else
	STATE=main
fi

while [ "$STATE" != go ]; do
	case "$STATE" in
	main)
		refresh_card_status
		if [ -b "$PART2" ]; then
			FRESH=0
			ANS=$(/bin/install-menu --ask-mode --update \
				--info "$CARD_INFO_1" --info "$CARD_INFO_2" --timeout 30)
		else
			FRESH=1
			ANS=$(/bin/install-menu --ask-mode \
				--info "$CARD_INFO_1" --info "$CARD_INFO_2" --timeout 30)
		fi
		case "$ANS" in
		partmgr)
			run_partmgr 0
			STATE=main
			;;
		poweroff)
			do_poweroff
			;;
		install)
			if [ "$FRESH" = 1 ]; then
				STATE=size
			else
				prep_existing_ext4
				STATE=verify
			fi
			;;
		*)
			do_poweroff
			;;
		esac
		;;

	size)
		SHIPPED=""
		for s in $EXT4_SIZES; do
			[ -f "/mnt/sd/installer/ext4-$s.img.gz" ] && SHIPPED="$SHIPPED $s"
		done
		SIZE=""
		AUTO_SIZE=0
		if [ -f /mnt/sd/CYANO3DS/install-size ]; then
			SIZE=$(tr -dc '0-9' < /mnt/sd/CYANO3DS/install-size)
			[ -n "$SIZE" ] || die "CYANO3DS/install-size has no number"
			say "size from CYANO3DS/install-size: ${SIZE} MiB"
			AUTO_SIZE=1
		elif [ -n "$SHIPPED" ]; then
			SIZE=$(/bin/install-menu --default "$EXT4_DEFAULT" \
				--info "$CARD_INFO_1" --info "$CARD_INFO_2" \
				--timeout 30 $SHIPPED)
			if [ "$SIZE" = back ]; then
				STATE=main
				continue
			fi
		fi
		[ -n "$SIZE" ] || SIZE=$EXT4_DEFAULT

		if [ -f "/mnt/sd/installer/ext4-$SIZE.img.gz" ]; then
			IMG="/mnt/sd/installer/ext4-$SIZE.img.gz"
		elif [ "$SIZE" = "$EXT4_DEFAULT" ] && \
		     [ -f /mnt/sd/installer/ext4.img.gz ]; then
			IMG=/mnt/sd/installer/ext4.img.gz
		else
			die "no ext4 image for ${SIZE} MiB (installer/ ships:${SHIPPED:- $EXT4_DEFAULT})"
		fi
		EXT4_MIB=$SIZE
		EXT4_SECTORS=$((EXT4_MIB * 2048))
		IMG_BYTES=$((EXT4_MIB * 1048576))
		STATE=verify
		;;

	verify)
		VERIFY=1
		AUTO_VERIFY=0
		if [ -e /mnt/sd/CYANO3DS/install-skip-verify ]; then
			VERIFY=0
			AUTO_VERIFY=1
			say "WARNING: CYANO3DS/install-skip-verify present; not checking SHA256SUMS"
		else
			if [ "$FRESH" = 1 ]; then
				TARGET_INFO="Target: ${EXT4_MIB} MiB ext4 (fresh install)"
			else
				TARGET_INFO="Target: ${EXT4_MIB} MiB ext4 (update /system)"
			fi
			ANS=$(/bin/install-menu --ask-verify \
				--info "$CARD_INFO_1" --info "$CARD_INFO_2" \
				--info "$TARGET_INFO" --timeout 30)
			if [ "$ANS" = back ]; then
				if [ "$FRESH" = 1 ] && [ "$AUTO_SIZE" = 0 ]; then
					STATE=size
				else
					STATE=main
				fi
				continue
			fi
			[ "$ANS" = skip ] && VERIFY=0
		fi
		STATE=confirm
		;;

	confirm)
		if [ -e /mnt/sd/CYANO3DS/install-yes ]; then
			say "CYANO3DS/install-yes present; not asking for confirmation"
			STATE=go
			continue
		fi
		CONFIRM_ARGS="--ask-install $EXT4_MIB"
		[ "$FRESH" = 0 ] && CONFIRM_ARGS="$CONFIRM_ARGS --update"
		[ "$VERIFY" = 0 ] && CONFIRM_ARGS="$CONFIRM_ARGS --skip-verify"
		ANS=$(/bin/install-menu $CONFIRM_ARGS \
			--info "$CARD_INFO_1" --info "$CARD_INFO_2" --timeout 30)
		if [ "$ANS" = install ]; then
			STATE=go
		elif [ "$ANS" = back ]; then
			if [ "$AUTO_VERIFY" = 0 ]; then
				STATE=verify
			elif [ "$FRESH" = 1 ] && [ "$AUTO_SIZE" = 0 ]; then
				STATE=size
			else
				STATE=main
			fi
		else
			cls
			say "cancelled at the confirmation; the card was not changed"
			say "powering off in 10 s"
			for i in 10 9 8 7 6 5 4 3 2 1; do
				/bin/install-progress countdown "$i"
				sleep 1
			done
			do_poweroff
		fi
		;;
	esac
done

cls
if [ "$FRESH" = 0 ]; then
	say "existing ext4 partition $PART2: ${EXT4_MIB} MiB; keeping its /data"
fi

# --------------------------------------------------------------------------
# Verify before the partition table (or anything else) is written.  When full
# verification is skipped, still verify the tiny (~2 KiB) .idx sidecar so
# parallel blocked-gzip decompression remains trusted and enabled.
# --------------------------------------------------------------------------
if [ "$VERIFY" = 1 ]; then
	say "verifying images against installer/SHA256SUMS"
	verify_rel installer/production-initramfs.cpio.gz || \
		die "installer/production-initramfs.cpio.gz is missing"
	verify_rel android/system.img || \
		die "android/system.img is missing"
	if [ -n "$IMG" ]; then
		verify_rel "installer/${IMG##*/}" || \
			die "installer/${IMG##*/} is missing"
		# Parallel-inflate index for the ext4 image (optional: without
		# it the write below falls back to single-stream gunzip).
		verify_rel "installer/${IMG##*/}.idx" || true
	fi
	# Installer DTBs (all cores).  Optional here: an older installer
	# directory boots fine with the linux/ DTBs.
	verify_rel installer/nintendo3ds_ktr.dtb || true
	verify_rel installer/nintendo3ds_ctr.dtb || true
	# Not needed by the installer itself, but they are the next boot.
	verify_rel android/data.img || true
	verify_rel linux/zImage || true
	verify_rel linux/nintendo3ds_ctr.dtb || true
	verify_rel linux/nintendo3ds_ktr.dtb || true
else
	say "WARNING: checksum check skipped; a corrupt copy or a card"
	say "         assembled from two releases will not be noticed"
	if [ -n "$IMG" ] && [ -f "$IMG.idx" ]; then
		verify_rel "installer/${IMG##*/}.idx" || true
	fi
fi

# --------------------------------------------------------------------------
# 1. Partition.  ctr-part refuses rather than moving files; if it cannot make
#    room the card is unchanged and the user can free space and retry.
# --------------------------------------------------------------------------
if [ -b "$PART2" ]; then
	step "ext4 partition $PART2 already exists; keeping it"
else
	step "partitioning $WHOLE: FAT32 first, then a ${EXT4_MIB} MiB ext4 partition"
	assert_unmounted_for_repartition
	/bin/ctr-part -e "$EXT4_MIB" -m 512 "$WHOLE" > /tmp/repart.log 2>&1
	RC=$?
	cat /tmp/repart.log
	LOG=/tmp/repart.log
	if [ "$RC" -ne 0 ]; then
		remount_sd_flush_log /mnt/sd/CYANO3DS/install.log
		die "ctr-part failed (rc=$RC); the card was not changed"
	fi

	# Let the kernel re-read the MBR and verify the new partition's geometry
	# against what ctr-part wrote before any ext4 image is written.
	if ! wait_for_part2; then
		remount_sd_flush_log /mnt/sd/CYANO3DS/install.log
		die "partition table updated but $PART2 does not match the MBR; reboot and run the installer again"
	fi

	remount_sd_flush_log /mnt/sd/CYANO3DS/install.log
	[ -d /mnt/sd/installer ] || die "FAT partition vanished after partitioning"
fi

[ -b "$PART2" ] || die "$PART2 is not a block device"

SECTORS=""
if [ -r "$SYS_BLOCK/${PART2##*/}/size" ]; then
	SECTORS=$(cat "$SYS_BLOCK/${PART2##*/}/size" 2>/dev/null)
fi
if [ -z "$SECTORS" ]; then
	SECTORS=$(blockdev --getsz "$PART2" 2>/dev/null)
fi
if [ -n "$SECTORS" ] && [ "$SECTORS" -lt "$EXT4_SECTORS" ]; then
	die "$PART2 is smaller than ${EXT4_MIB} MiB ($SECTORS sectors); refusing to overwrite it"
fi

# --------------------------------------------------------------------------
# 2. If this is already an installed card, keep /data and only refresh
#    /system.  Otherwise write the empty ext4 image.
# --------------------------------------------------------------------------
NEED_IMAGE=1
if mount -t ext4 -o noatime "$PART2" /mnt/ext4 2>/dev/null; then
	if [ -x /mnt/ext4/system/bin/app_process ] && [ -d /mnt/ext4/data ]; then
		NEED_IMAGE=0
		say "existing Cyano3DS ext4 install found; keeping /data"
	fi
	umount /mnt/ext4 2>/dev/null
fi

if [ "$NEED_IMAGE" = 1 ]; then
	write_ext4_image
fi

# --------------------------------------------------------------------------
# 3 & 4. /system (copied from the loop-mounted image, not the image file) and
#        /data (seeded on a fresh install, kept on a reinstall).
# --------------------------------------------------------------------------
refresh_system
RC=$?
if [ "$RC" -ne 0 ]; then
	say "refresh cancelled (rc=$RC); the card was not changed"
	do_poweroff
fi

# --------------------------------------------------------------------------
# 5. The normal boot stage.  The installer FIRM loads its own initramfs from
#    installer/, so linux/initramfs.cpio.gz is normally already the production
#    one; this also repairs the swap-it-manually case.
# --------------------------------------------------------------------------
install_prod_initramfs

say "install complete"
say "  FAT:  $SDDEV (first, still visible to the 3DS)"
say "  ext4: $PART2 -> /system and /data (${EXT4_MIB} MiB)"
say "  next boot: Cyano3DS.firm (not Cyano3DS-Install.firm)"

# Give the user a moment to read the result before the screen goes dark.
# Three seconds is deliberate: the card is already written and synced, and a
# long countdown just keeps the console on after "install complete".
say "powering off in 3 s"
for i in 3 2 1; do
	/bin/install-progress countdown "$i"
	sleep 1
done
do_poweroff
