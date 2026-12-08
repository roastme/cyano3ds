#!/bin/sh
# Cyano3DS SD-card installer.
#
# This is the /init of the small installer initramfs (built by
# port/scripts/build-installer.sh).  It runs from the 3DS before Android:
#
#   1. find the FAT32 partition that carries installer/ext4.img.gz;
#   2. shrink that FAT32 partition and append a Linux (0x83) partition
#      with ctr-part, without moving any file (FAT stays first, so the 3DS and
#      fastboot3DS keep seeing it);
#   3. write the empty ext4 image to the new partition;
#   4. copy android/system.img into /system and create /data;
#   5. install the normal initramfs as linux/initramfs.cpio.gz.
#
# It is deliberately idempotent: after a successful run a second boot finds
# the ext4 partition, keeps /data, refreshes /system and powers off again.
#
# The installer FIRM loads installer/initramfs.cpio.gz, so the normal
# Cyano3DS.firm and linux/initramfs.cpio.gz are left alone.  The user boots
# Cyano3DS-Install.firm once, then boots Cyano3DS.firm as usual.

PATH=/bin:/sbin:/usr/bin:/usr/sbin
export PATH
umask 022

LOG=""
SDDEV=""
PART2=""
WHOLE=""
# Partition/filesystem size, substituted by build-installer.sh.  It must match
# installer/ext4.img.gz (both come from the same EXT4_MIB).  384 MiB is the
# CM6 default, 2048 MiB the CM7 one.
EXT4_MIB=@@EXT4_MIB@@
EXT4_SECTORS=$((EXT4_MIB * 2048))     # MiB / 512
IMG_BYTES=$((EXT4_MIB * 1048576))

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
# FAT partition, so finding ext4.img.gz also identifies the right device.
# --------------------------------------------------------------------------
for d in /dev/vda1 /dev/vdb1 /dev/mmcblk0p1 /dev/mmcblk1p1 \
	 /dev/sda1 /dev/sdb1; do
	[ -b "$d" ] || continue
	SDDEV="$d"
	if mount_sd; then
		if [ -f /mnt/sd/installer/ext4.img.gz ]; then
			break
		fi
		unmount_sd
	fi
	SDDEV=""
done
[ -n "$SDDEV" ] || die "no FAT partition with installer/ext4.img.gz found"

mkdir -p /mnt/sd/CYANO3DS
LOG=/mnt/sd/CYANO3DS/install.log
{
	echo
	echo "=== Cyano3DS installer $(date 2>/dev/null) ==="
} >> "$LOG"
say "FAT partition: $SDDEV"

IMG=/mnt/sd/installer/ext4.img.gz
PROD_INIT=/mnt/sd/installer/production-initramfs.cpio.gz
[ -f "$IMG" ] || die "$IMG is missing"
[ -f "$PROD_INIT" ] || die "$PROD_INIT is missing"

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
	rm -f /tmp/ext4-img.bad
	( gunzip -c "$IMG" || : > /tmp/ext4-img.bad ) | \
		/bin/install-progress $FULL write "$PART2" ext4 "$IMG_BYTES"
	RC=$?
	if [ "$RC" -ne 0 ] || [ -f /tmp/ext4-img.bad ]; then
		die "writing the ext4 image failed (rc=$RC); run the installer again"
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
	if [ -f /mnt/sd/android/data.img ] && \
	   mount -o loop,ro -t ext4 /mnt/sd/android/data.img /mnt/data 2>/dev/null; then
		say "seeding /data from android/data.img"
		cp -a /mnt/data/. /mnt/ext4/data/ 2>/dev/null
		umount /mnt/data 2>/dev/null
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
say "  ext4: $PART2 -> /system and /data"
say "  next boot: Cyano3DS.firm (not Cyano3DS-Install.firm)"

# Give the user time to read the result before the screen goes dark.
say "powering off in 15 s"
for i in 15 14 13 12 11 10 9 8 7 6 5 4 3 2 1; do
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
