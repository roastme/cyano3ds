#!/bin/sh
# Cyano3DS SD-card installer.
#
# This is the /init of the small installer initramfs (built by
# port/scripts/build-installer.sh).  It runs from the 3DS before Android:
#
#   1. find the FAT32 partition that carries installer/ext4-<size>.img.gz;
#   2. ask which ext4 size to use (CYANO3DS/install-size skips the menu), then
#      ask whether to install at all (A installs, B or no key cancels with the
#      card unchanged; CYANO3DS/install-yes skips the question), then ask
#      whether to verify installer/SHA256SUMS (A checks, B skips, no key
#      checks); a mismatch means a corrupt copy or a card mixed from two
#      releases, and stops before anything is written;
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
#   CYANO3DS/install-yes         install without the A/B confirmation
#   CYANO3DS/install-skip-verify do not check SHA256SUMS (bring-up only)
#   CYANO3DS/install-full-write  write every byte of the image, not just
#                                the non-zero blocks

PATH=/bin:/sbin:/usr/bin:/usr/sbin
export PATH
umask 022

LOG=""
SDDEV=""
PART2=""
WHOLE=""

# Default ext4 size and the sizes this installer directory ships an image for.
# Both are substituted by build-installer.sh from EXT4_MIB / EXT4_SIZES, the
# same values used to build ext4-<size>.img.gz, so a menu entry can never point
# at a missing or differently sized image.  384 MiB is the CM6 default, 512 MiB
# the CM7 one.
EXT4_MIB=@@EXT4_MIB@@
EXT4_SIZES="@@EXT4_SIZES@@"
EXT4_SECTORS=0
IMG_BYTES=0
IMG=""

say()
{
	echo "cyano3ds-install: $*"
	echo "cyano3ds-install: $*" > /dev/kmsg 2>/dev/null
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

# The kernel starts this script as PID 1; /dev, /proc and /sys may already be
# mounted by the kernel/initramfs, so ignore EBUSY.
mkdir -p /proc /sys /dev /tmp /mnt/sd /mnt/ext4 /mnt/system /mnt/data
mount -t proc proc /proc 2>/dev/null
mount -t sysfs sysfs /sys 2>/dev/null
mount -t devtmpfs devtmpfs /dev 2>/dev/null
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
# Choose the partition size before touching the card.  A card that already has
# the partition keeps it (and its /data), so only a fresh install asks; the
# answer is also the name of the image to write, which is why this happens
# before the checksum pass.
# --------------------------------------------------------------------------
FRESH=0
if [ ! -b "$PART2" ]; then
	FRESH=1

	# Only offer sizes this installer directory really ships (newer release
	# directories have ext4-<size>.img.gz; an older one only ext4.img.gz).
	SHIPPED=""
	for s in $EXT4_SIZES; do
		[ -f "/mnt/sd/installer/ext4-$s.img.gz" ] && SHIPPED="$SHIPPED $s"
	done

	SIZE=""
	if [ -f /mnt/sd/CYANO3DS/install-size ]; then
		SIZE=$(tr -dc '0-9' < /mnt/sd/CYANO3DS/install-size)
		[ -n "$SIZE" ] || die "CYANO3DS/install-size has no number"
		say "size from CYANO3DS/install-size: ${SIZE} MiB"
	elif [ -n "$SHIPPED" ]; then
		SIZE=$(/bin/install-menu --default "$EXT4_MIB" --timeout 30 $SHIPPED)
	fi
	[ -n "$SIZE" ] || SIZE=$EXT4_MIB

	if [ -f "/mnt/sd/installer/ext4-$SIZE.img.gz" ]; then
		IMG="/mnt/sd/installer/ext4-$SIZE.img.gz"
	elif [ "$SIZE" = "$EXT4_MIB" ] && \
	     [ -f /mnt/sd/installer/ext4.img.gz ]; then
		IMG=/mnt/sd/installer/ext4.img.gz
	else
		die "no ext4 image for ${SIZE} MiB (installer/ ships:${SHIPPED:- $EXT4_MIB})"
	fi
	EXT4_MIB=$SIZE
else
	SECTORS=$(cat "/sys/class/block/${PART2##*/}/size" 2>/dev/null)
	[ -n "$SECTORS" ] || SECTORS=$(blockdev --getsz "$PART2" 2>/dev/null)
	[ -n "$SECTORS" ] || die "cannot read the size of $PART2"
	EXT4_MIB=$((SECTORS / 2048))
	say "existing ext4 partition $PART2: ${EXT4_MIB} MiB; keeping its /data"
	[ -f "/mnt/sd/installer/ext4-$EXT4_MIB.img.gz" ] && \
		IMG="/mnt/sd/installer/ext4-$EXT4_MIB.img.gz"
fi
EXT4_SECTORS=$((EXT4_MIB * 2048))
IMG_BYTES=$((EXT4_MIB * 1048576))

# --------------------------------------------------------------------------
# Confirm before anything is written.  The size menu only chooses a number and
# the checksum question only decides how carefully the card is read; until
# now both answers (and even no answer at all) went straight on to
# repartitioning the card.  This prompt is the commit point: A installs, B
# cancels, and a timeout cancels too, so an installer FIRM booted by accident
# cannot change the card while nobody is looking.  CYANO3DS/install-yes is the
# escape hatch for automation.
# --------------------------------------------------------------------------
if [ -e /mnt/sd/CYANO3DS/install-yes ]; then
	say "CYANO3DS/install-yes present; not asking for confirmation"
else
	if [ "$FRESH" = 1 ]; then
		ANS=$(/bin/install-menu --ask-install "$EXT4_MIB" --timeout 30)
	else
		ANS=$(/bin/install-menu --ask-install "$EXT4_MIB" --update --timeout 30)
	fi
	if [ "$ANS" != install ]; then
		say "cancelled at the confirmation; the card was not changed"
		say "powering off in 10 s"
		for i in 10 9 8 7 6 5 4 3 2 1; do
			/bin/install-progress countdown "$i"
			sleep 1
		done
		sync
		unmount_sd
		sync
		poweroff -f 2>/dev/null
		while :; do sleep 3600; done
	fi
fi

# --------------------------------------------------------------------------
# Verify before the partition table (or anything else) is written.  The
# checksum pass reads every byte of system.img on a 268 MHz CPU, so it asks
# first (A = check, B = skip, no key = check).  Required: the production
# initramfs, the system tree and - on a fresh card - the image that will be
# written.  The zImage, device tree and data.img are checked when present, so
# a card mixed from two releases is caught too.
# --------------------------------------------------------------------------
VERIFY=1
if [ -e /mnt/sd/CYANO3DS/install-skip-verify ]; then
	VERIFY=0
	say "WARNING: CYANO3DS/install-skip-verify present; not checking SHA256SUMS"
else
	ANS=$(/bin/install-menu --ask-verify --timeout 30)
	[ "$ANS" = skip ] && VERIFY=0
fi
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
fi

# --------------------------------------------------------------------------
# 1. Partition.  ctr-part refuses rather than moving files; if it cannot make
#    room the card is unchanged and the user can free space and retry.
# --------------------------------------------------------------------------
if [ -b "$PART2" ]; then
	step "ext4 partition $PART2 already exists; keeping it"
else
	step "partitioning $WHOLE: FAT32 first, then a ${EXT4_MIB} MiB ext4 partition"
	unmount_sd
	/bin/ctr-part -e "$EXT4_MIB" -m 512 "$WHOLE"
	RC=$?
	if [ "$RC" -ne 0 ]; then
		mount_sd
		LOG=/mnt/sd/CYANO3DS/install.log
		die "ctr-part failed (rc=$RC); the card was not changed"
	fi

	# Let the kernel re-read the MBR.  ctr-part already tried BLKRRPART; with
	# the FAT partition unmounted it normally succeeds.
	i=0
	while [ ! -b "$PART2" ] && [ "$i" -lt 10 ]; do
		sleep 1
		i=$((i + 1))
	done
	if [ ! -b "$PART2" ]; then
		partprobe "$WHOLE" 2>/dev/null
		i=0
		while [ ! -b "$PART2" ] && [ "$i" -lt 10 ]; do
			sleep 1
			i=$((i + 1))
		done
	fi
	if [ ! -b "$PART2" ]; then
		# The kernel may know the partition but devtmpfs has no node yet.
		DEV=$(cat "/sys/class/block/${PART2##*/}/dev" 2>/dev/null)
		if [ -n "$DEV" ]; then
			set -- $DEV
			mknod "$PART2" b "$1" "$2" 2>/dev/null
		fi
	fi

	mount_sd
	LOG=/mnt/sd/CYANO3DS/install.log
	[ -d /mnt/sd/installer ] || die "FAT partition vanished after partitioning"
	[ -b "$PART2" ] || die "partition table written but $PART2 is not present; reboot and run the installer again"
fi

[ -b "$PART2" ] || die "$PART2 is not a block device"

SECTORS=""
if [ -r "/sys/class/block/${PART2##*/}/size" ]; then
	SECTORS=$(cat "/sys/class/block/${PART2##*/}/size" 2>/dev/null)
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
	[ -n "$IMG" ] || \
		die "installer/ has no ext4-${EXT4_MIB}.img.gz for the existing ${EXT4_MIB} MiB partition; use the installer directory that created it"
	# Decompress straight into the partition: one pass over the image
	# instead of `gzip -t` followed by `gunzip` (each pass is minutes of
	# CPU on the 3DS).  A corrupt archive is caught by the flag file and by
	# the mount below; a re-run always rewrites the image.
	#
	# install-progress seeks over the zero chunks instead of writing them:
	# the mkfs image is mostly zero, and every block group beyond the first
	# is EXT4_BG_*_UNINIT, so ext4 rebuilds the bitmaps itself (verified with
	# e2fsck against a garbage-filled image).  That turns the write into a
	# few seconds; the gzip decompression still costs one pass over the whole
	# image, which is why the partition size matters on the 268 MHz Old 3DS.
	# A card file CYANO3DS/install-full-write forces a byte-for-byte write.
	FULL=""
	[ -e /mnt/sd/CYANO3DS/install-full-write ] && FULL="-f"
	if [ -n "$FULL" ]; then
		step "writing the ext4 image (${EXT4_MIB} MiB, full write)"
	else
		step "writing the ext4 image (${EXT4_MIB} MiB)"
	fi
	# Parallel path: the image is blocked gzip (independent members +
	# a .idx sidecar, see blocked-gzip.py), all cores online (installer's
	# own maxcpus-free DTB).  Inflate up to NCPU members at once, each to
	# its partition offset; all-zero members are skipped unless a full
	# write was requested - same UNINIT-group argument as install-progress'
	# zero-skip above.  Only the decompression portion parallelises: the
	# SD copy that follows remains I/O-bound.  Without an index (an older
	# installer directory) fall back to the single-stream pipeline.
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

	RC=0
	PARALLEL=0
	if [ "$NCPU" -gt 1 ] && [ -f "$IMG.idx" ]; then
		PARALLEL=1
		say "writing the ext4 image in parallel ($NCPU cores, blocked gzip)"
		rm -f /tmp/chunk.*.rc /tmp/chunk.*
		NJOBS=0
		while read M ROFF COFF CLEN ZERO RLEN; do
			case "$M" in ''|'#'*) continue ;; esac
			if [ "$ZERO" = 1 ] && [ -z "$FULL" ]; then
				continue
			fi
			(
				tail -c +$((COFF + 1)) "$IMG" 2>/dev/null \
				  | head -c "$CLEN" 2>/dev/null \
				  | gunzip -c > "/tmp/chunk.$M" 2>/dev/null
				# $? is only gunzip's (no pipefail in busybox sh): a
				# failing tail/head shows up as a short chunk, so the
				# inflated size must match the index's raw length.
				if [ $? -ne 0 ] || \
				   [ "$(stat -c %s "/tmp/chunk.$M" 2>/dev/null)" != "$RLEN" ]; then
					echo 1 > "/tmp/chunk.$M.rc"
				else
					dd if="/tmp/chunk.$M" of="$PART2" \
					  bs=1048576 seek=$((ROFF / 1048576)) \
					  conv=notrunc 2>/dev/null
					echo $? > "/tmp/chunk.$M.rc"
				fi
				rm -f "/tmp/chunk.$M"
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
fi

if ! mount -t ext4 -o noatime "$PART2" /mnt/ext4 2>/dev/null; then
	die "cannot mount the new ext4 filesystem on $PART2 (corrupt image or write error); run the installer again"
fi
say "ext4 mounted on /mnt/ext4"

# --------------------------------------------------------------------------
# 3. /system: copy the loop-mounted image, not the image file, so the ext4
#    tree can be used without a loop device at every boot.
# --------------------------------------------------------------------------
[ -f /mnt/sd/android/system.img ] || die "/mnt/sd/android/system.img is missing"
mount -o loop,ro -t ext4 /mnt/sd/android/system.img /mnt/system \
	|| die "cannot mount android/system.img"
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
[ "$RC" -eq 0 ] || { cat /tmp/cp.log; die "copying /system failed (rc=$RC)"; }
umount /mnt/system 2>/dev/null
sync
[ -x /mnt/ext4/system/bin/app_process ] \
	|| die "/system/bin/app_process is missing after the copy"

# --------------------------------------------------------------------------
# 4. /data.  On a fresh install seed it from android/data.img (usually empty);
#    on a reinstall leave the existing data alone.
# --------------------------------------------------------------------------
step "/data"
if [ ! -d /mnt/ext4/data ]; then
	mkdir -p /mnt/ext4/data
	# A present-but-unmountable or uncopyable seed is fatal (as the
	# /system copy above): silently skipping it used to print "install
	# complete" over an empty /data.  A missing data.img is fine - the
	# seed is normally empty here.
	if [ -f /mnt/sd/android/data.img ]; then
		mount -o loop,ro -t ext4 /mnt/sd/android/data.img /mnt/data \
			2>/dev/null \
			|| die "cannot mount android/data.img to seed /data; run the installer again"
		say "seeding /data from android/data.img"
		cp -a /mnt/data/. /mnt/ext4/data/ 2>/tmp/cp-data.log \
			|| { cat /tmp/cp-data.log; \
			     umount /mnt/data 2>/dev/null; \
			     die "seeding /data from android/data.img failed; run the installer again"; }
		umount /mnt/data 2>/dev/null
	else
		say "no android/data.img; starting with an empty /data"
	fi
	chown 1000:1000 /mnt/ext4/data 2>/dev/null
	chmod 0771 /mnt/ext4/data 2>/dev/null
else
	say "existing /data kept"
fi

# --------------------------------------------------------------------------
# 5. The normal boot stage.  The installer FIRM loads its own initramfs from
#    installer/, so linux/initramfs.cpio.gz is normally already the production
#    one; this also repairs the swap-it-manually case.
# --------------------------------------------------------------------------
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
say "powering off"
sync
umount /mnt/ext4 2>/dev/null
unmount_sd
sync
poweroff -f 2>/dev/null
while :; do sleep 3600; done
