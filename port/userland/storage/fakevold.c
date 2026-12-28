// SPDX-License-Identifier: GPL-2.0
/*
 * fakevold.c - tell Android the SD card is mounted, and host its ASEC
 * secure containers ("Move to SD")
 *
 * Gingerbread decides whether external storage exists by asking vold over the
 * "vold" socket (MountService, Environment.getExternalStorageState()).  On
 * this port the card is not vold's to mount: the bring-up initramfs mounts it
 * long before Android starts (it holds /system, the /data tars and the logs)
 * and bind-mounts it at /mnt/sdcard with vold's ownership and permissions.
 * The real vold, with no vold.fstab entry for it, reports no volume, so
 * Android says "removed": the Camera app refuses to start ("Please insert an
 * SD card"), the Gallery and Music apps show nothing and downloads fail.  A
 * second, real vold mount is not an option either: vold runs fsck_msdos on
 * the device first, on a filesystem that is in use.
 *
 * So this stands in for vold and answers Gingerbread's MountService protocol
 * (no sequence numbers; "<code> <text>\0" replies, 1xx partial, 2xx-5xx
 * final) with a single volume, sdcard at /mnt/sdcard, in state 4 (Mounted):
 *
 *   volume list           110 sdcard /mnt/sdcard 4 ... 200
 *   share status ums      210 ums unavailable           (no USB storage)
 *   asec list             111 <id> per container ... 200
 *   asec create/finalize/mount/unmount/destroy/rename   (below)
 *   asec path             211 /mnt/asec/<id>   (alone, no 200 follows)
 *   storage users PATH    200
 *   volume mount PATH     200 (it already is)
 *   anything that would unmount, format or share the card: 405 refused
 *   anything else         200
 *
 * No 605 "volume state change" event: MountService would turn it into
 * ACTION_MEDIA_MOUNTED, but any broadcast sent this early is refused
 * ("Attempt to launch receivers ... before boot completion"), so the media
 * scan of the card is triggered from Android's init.rc once sys.boot_completed
 * is set instead (see mkinitramfs.sh).  When MountService connects it learns
 * the state from "volume list" either way.
 *
 * ASEC containers are implemented the way stock GB vold implements them
 * (system/vold VolumeManager::createAsec & friends), because DefContainer
 * and PackageManagerService speak only that protocol:
 *
 *   - the image file lives in /mnt/secure/asec/<id>.asec, a bind mount of
 *     /mnt/sdcard/.android_secure (obscured on the sdcard view with an empty
 *     read-only tmpfs, exactly as Volume::createBindMounts() does, so apps
 *     cannot see or delete the images directly);
 *   - the file is (sectors + FAT overhead + 1 superblock sector) long, has
 *     an asec_superblock (magic 0xc0def00d, cipher = twofish) in its last
 *     sector, and the filesystem area is reached through a dm-crypt mapping
 *     "twofish <key> 0 <loop-device> 0" named md5(<id>) on a loop device;
 *   - create formats it FAT32 (newfs_msdos, as Fat::format does) and mounts
 *     it read-write at /mnt/asec/<id>; mount mounts it read-only; finalize
 *     remounts it read-only+executable with fmask/dmask 0227;
 *   - unmount/destroy tear down mount, dm mapping and loop in that order.
 *
 * That needs CONFIG_BLK_DEV_DM + CONFIG_DM_CRYPT + CONFIG_CRYPTO_TWOFISH in
 * the kernel (see port/kernel/configs/nintendo3ds_android_defconfig); the
 * legacy dm-crypt cipher name "twofish" still means twofish-cbc-plain there,
 * as it did in GB's kernel, so images are interchangeable with stock vold.
 *
 * The listening socket comes from Android's init ("socket vold stream 0660
 * root mount" in init.rc, ANDROID_SOCKET_vold); run by hand it binds
 * /dev/socket/vold itself.
 *
 * For the host test (port/tests/test_storage.py) the asec directories and
 * the mkfs tool can be redirected with FAKEVOLD_SECURE_DIR,
 * FAKEVOLD_ASEC_DIR, FAKEVOLD_SDCARD_DIR and FAKEVOLD_NEWFS; with any of
 * them set the bind/obscure dance is skipped (a plain directory is used).
 */

/* ASEC images can be up to 32 GiB, so off_t must be 64-bit even on
 * toolchains that do not predefine this feature-test macro. */
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dirent.h>
#include <linux/dm-ioctl.h>
#include <linux/fs.h>
#include <linux/kdev_t.h>
#include <linux/loop.h>

#define LABEL		"sdcard"
#define MOUNTPOINT	"/mnt/sdcard"
#define STATE_MOUNTED	4

/* Stock vold paths (system/vold/Volume.cpp). */
#define DEF_SEC_ASECDIR	"/mnt/secure/asec"	/* root-only view of the images */
#define DEF_ASECDIR	"/mnt/asec"		/* where containers are mounted */
#define DEF_SDCARD	"/mnt/sdcard"
#define DEF_NEWFS	"/system/bin/newfs_msdos"

#define LOOP_MAX_SCAN	256	/* stock scans 4096; PMS caps containers at 250 */

static char sec_asect_dir[256] = DEF_SEC_ASECDIR;
static char asec_dir[256] = DEF_ASECDIR;
static char sdcard_dir[256] = DEF_SDCARD;
static char newfs_path[256] = DEF_NEWFS;
static int custom_paths;	/* any FAKEVOLD_*_DIR override: skip bind mounts */

static void logk(const char *fmt, const char *arg)
{
	FILE *k = fopen("/dev/kmsg", "w");

	if (!k)
		return;
	fprintf(k, "fakevold: ");
	fprintf(k, fmt, arg);
	fprintf(k, "\n");
	fclose(k);
}

static void logmsg(const char *fmt, ...)
{
	FILE *k = fopen("/dev/kmsg", "w");
	va_list ap;

	if (!k)
		return;
	fprintf(k, "fakevold: ");
	va_start(ap, fmt);
	vfprintf(k, fmt, ap);
	va_end(ap);
	fprintf(k, "\n");
	fclose(k);
}

static int reply(int fd, const char *msg)
{
	size_t n = strlen(msg) + 1;	/* the terminating NUL is the separator */
	size_t off = 0;

	while (off < n) {
		ssize_t w = write(fd, msg + off, n - off);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (w == 0)
			return -1;
		off += (size_t)w;
	}
	return 0;
}

/* ------------------------------------------------------------------ MD5 */
/*
 * One-shot MD5 (RFC 1321), constants as in the kernel's crypto/md5.c.
 * Stock vold names the loop stack md5(container-id) in hex; we must match.
 */
static const uint32_t md5_k[64] = {
	0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee,
	0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
	0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
	0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
	0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
	0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
	0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
	0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
	0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
	0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
	0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
	0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
	0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039,
	0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
	0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
	0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
static const unsigned char md5_s[64] = {
	7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
	5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
	4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
	6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

#define ROTL(x, s)	(((x) << (s)) | ((x) >> (32 - (s))))
#define F1(x, y, z)	(z ^ ((x) & ((y) ^ (z))))
#define F2(x, y, z)	F1(z, x, y)
#define F3(x, y, z)	((x) ^ (y) ^ (z))
#define F4(x, y, z)	((y) ^ ((x) | ~(z)))

static void md5_block(uint32_t h[4], const unsigned char *p)
{
	uint32_t w[16], a = h[0], b = h[1], c = h[2], d = h[3], f;
	unsigned int i, idx;

	for (i = 0; i < 16; i++)
		w[i] = (uint32_t)p[i * 4] | ((uint32_t)p[i * 4 + 1] << 8) |
		       ((uint32_t)p[i * 4 + 2] << 16) | ((uint32_t)p[i * 4 + 3] << 24);
	for (i = 0; i < 64; i++) {
		if (i < 16) {
			idx = i;
			f = F1(b, c, d);
		} else if (i < 32) {
			idx = (5 * i + 1) % 16;
			f = F2(b, c, d);
		} else if (i < 48) {
			idx = (3 * i + 5) % 16;
			f = F3(b, c, d);
		} else {
			idx = (7 * i) % 16;
			f = F4(b, c, d);
		}
		f += a + md5_k[i] + w[idx];
		a = d;
		d = c;
		c = b;
		b += ROTL(f, md5_s[i]);
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
}

static void md5_hex(const char *id, char out[33])
{
	uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
	static const char digits[] = "0123456789abcdef";
	unsigned char tail[128];
	size_t len = strlen(id), tailn, i;
	uint64_t bits = (uint64_t)len * 8;

	while (len >= 64) {
		md5_block(h, (const unsigned char *)id);
		id += 64;
		len -= 64;
	}
	memset(tail, 0, sizeof(tail));
	memcpy(tail, id, len);
	tail[len] = 0x80;
	tailn = len < 56 ? 64 : 128;
	for (i = 0; i < 8; i++)
		tail[tailn - 8 + i] = (unsigned char)(bits >> (8 * i));
	md5_block(h, tail);
	if (tailn == 128)
		md5_block(h, tail + 64);
	for (i = 0; i < 4; i++) {
		unsigned int j;

		for (j = 0; j < 4; j++) {
			unsigned char byte = (unsigned char)(h[i] >> (8 * j));

			*out++ = digits[byte >> 4];
			*out++ = digits[byte & 0x0f];
		}
	}
	*out = '\0';
}

/* ------------------------------------------------------------ ASEC paths */
struct asec_superblock {	/* system/vold/Asec.h, packed */
	uint32_t magic;
	unsigned char ver;
	unsigned char c_cipher;
	unsigned char c_chain;
	unsigned char c_opts;
	unsigned char c_mode;
} __attribute__((packed));

#define ASEC_SB_MAGIC		0xc0def00d
#define ASEC_SB_VER		1
#define ASEC_CIPHER_NONE	0
#define ASEC_CIPHER_TWOFISH	1

static int valid_id(const char *id)
{
	size_t n = strlen(id), i;

	if (!n || n > 200 || id[0] == '.')
		return 0;
	for (i = 0; i < n; i++) {
		char c = id[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
			return 0;
	}
	return 1;
}

static int asec_file(char *buf, size_t len, const char *id)
{
	int n = snprintf(buf, len, "%s/%s.asec", sec_asect_dir, id);

	if (n < 0 || (size_t)n >= len) {
		errno = ENAMETOOLONG;
		return -1;
	}
	return 0;
}

static int asec_mountpoint(char *buf, size_t len, const char *id)
{
	int n = snprintf(buf, len, "%s/%s", asec_dir, id);

	if (n < 0 || (size_t)n >= len) {
		errno = ENAMETOOLONG;
		return -1;
	}
	return 0;
}

static int is_mounted(const char *mp)
{
	FILE *f = fopen("/proc/mounts", "r");
	char line[512], mnt[256];

	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "%*s %255s", mnt) == 1 && !strcmp(mnt, mp)) {
			fclose(f);
			return 1;
		}
	}
	fclose(f);
	return 0;
}

/*
 * Make sure /mnt/secure/asec is a bind mount of the card's .android_secure
 * (which is then hidden on the sdcard view), as stock vold does when it
 * mounts the volume.  Idempotent; called at startup and before each asec
 * command so a late-mounted card still gets picked up.  Failures are logged
 * but not fatal: the asec commands then just work on the plain directory
 * (on the real device that would be the wrong filesystem, so log loudly).
 */
static void asec_setup(void)
{
	char sdsecure[300];
	struct stat st;
	int bound = 0;

	snprintf(sdsecure, sizeof(sdsecure), "%s/.android_secure", sdcard_dir);
	mkdir("/mnt/secure", 0700);
	mkdir(sec_asect_dir, 0700);
	mkdir(asec_dir, 0755);
	if (stat(sdcard_dir, &st) == 0)
		mkdir(sdsecure, 0777);
	if (custom_paths)
		return;
	if (is_mounted(sec_asect_dir)) {
		bound = 1;
	} else if (stat(sdsecure, &st) == 0 && S_ISDIR(st.st_mode) &&
		   mount(sdsecure, sec_asect_dir, "", MS_BIND, NULL) == 0) {
		bound = 1;
	} else {
		logmsg("asec: cannot bind %s on %s (%s); containers land on the "
		     "root filesystem instead", sdsecure, sec_asect_dir,
		     strerror(errno));
		return;
	}
	if (bound && !is_mounted(sdsecure) &&
	    mount("tmpfs", sdsecure, "tmpfs", MS_RDONLY,
		  "size=0,mode=000,uid=0,gid=0") < 0)
		logmsg("asec: cannot obscure %s (%s)", sdsecure, strerror(errno));
}

/* ------------------------------------------------------------------ loop */
static int loop_lookup(const char *hash, char *buf, size_t len)
{
	int i;

	for (i = 0; i < LOOP_MAX_SCAN; i++) {
		struct loop_info64 li;
		char path[64];
		int fd, rc;

		snprintf(path, sizeof(path), "/dev/block/loop%d", i);
		fd = open(path, O_RDWR);
		if (fd < 0) {
			if (errno == ENOENT)
				continue;
			return -1;
		}
		rc = ioctl(fd, LOOP_GET_STATUS64, &li);
		close(fd);
		if (rc < 0 && errno == ENXIO)
			continue;
		if (rc < 0)
			return -1;
		if (!strncmp((const char *)li.lo_crypt_name, hash, LO_NAME_SIZE)) {
			snprintf(buf, len, "%s", path);
			return 0;
		}
	}
	errno = ENOENT;
	return -1;
}

static int loop_create(const char *hash, const char *file, char *buf, size_t len)
{
	int i, fd = -1;
	char path[64];

	mkdir("/dev/block", 0755);
	for (i = 0; i < LOOP_MAX_SCAN; i++) {
		struct loop_info64 li;
		int rc;

		snprintf(path, sizeof(path), "/dev/block/loop%d", i);
		struct stat st;

		if (stat(path, &st) < 0) {
			unsigned int dev = (0xff & i) | ((i << 12) & 0xfff00000) |
					   (7 << 8);

			if (mknod(path, 0660 | S_IFBLK, dev) < 0 && errno != EEXIST) {
				logmsg("asec: mknod %s: %s", path, strerror(errno));
				return -1;
			}
		}
		fd = open(path, O_RDWR);
		if (fd < 0) {
			logmsg("asec: open %s: %s", path, strerror(errno));
			return -1;
		}
		rc = ioctl(fd, LOOP_GET_STATUS64, &li);
		if (rc < 0 && errno == ENXIO)
			break;
		close(fd);
		fd = -1;
		if (rc < 0) {
			logmsg("asec: loop status %s: %s", path, strerror(errno));
			return -1;
		}
	}
	if (i == LOOP_MAX_SCAN) {
		errno = ENOSPC;
		return -1;
	}
	snprintf(buf, len, "%s", path);
	{
		int file_fd = open(file, O_RDWR);
		struct loop_info64 li;

		if (file_fd < 0) {
			logmsg("asec: open image %s: %s", file, strerror(errno));
			close(fd);
			return -1;
		}
		if (ioctl(fd, LOOP_SET_FD, file_fd) < 0) {
			logmsg("asec: LOOP_SET_FD %s: %s", path, strerror(errno));
			close(file_fd);
			close(fd);
			return -1;
		}
		memset(&li, 0, sizeof(li));
		snprintf((char *)li.lo_crypt_name, LO_NAME_SIZE, "%s", hash);
		snprintf((char *)li.lo_file_name, LO_NAME_SIZE, "%s", file);
		if (ioctl(fd, LOOP_SET_STATUS64, &li) < 0) {
			logmsg("asec: LOOP_SET_STATUS64 %s: %s", path, strerror(errno));
			ioctl(fd, LOOP_CLR_FD, 0);
			close(file_fd);
			close(fd);
			return -1;
		}
		close(file_fd);
		close(fd);
	}
	return 0;
}

static int loop_destroy(const char *devpath)
{
	int fd = open(devpath, O_RDONLY), rc;

	if (fd < 0)
		return -1;
	rc = ioctl(fd, LOOP_CLR_FD, 0);
	close(fd);
	return rc;
}

/* ------------------------------------------------------------ devmapper */
static void *align8(void *p)
{
	return (void *)(((uintptr_t)p + 7) & ~(uintptr_t)7);
}

static void dm_ioctl_init(struct dm_ioctl *io, size_t data_size,
			  const char *name, unsigned flags)
{
	memset(io, 0, data_size);
	io->data_size = data_size;
	io->data_start = sizeof(struct dm_ioctl);
	io->version[0] = 4;
	io->version[1] = 0;
	io->version[2] = 0;
	io->flags = flags;
	if (name)
		snprintf(io->name, sizeof(io->name), "%s", name);
}

static void dm_node(char *buf, size_t len, unsigned dev)
{
	unsigned major = (dev >> 8) & 0xfff, minor = (dev & 0xff) | ((dev >> 12) & 0xfff00);
	struct stat st;

	snprintf(buf, len, "/dev/block/dm-%u", minor);
	if (stat(buf, &st) < 0) {
		mkdir("/dev/block", 0755);
		mknod(buf, 0600 | S_IFBLK, makedev(major, minor));
	}
}

static int dm_lookup(const char *name, char *buf, size_t len)
{
	char *buffer = malloc(4096);
	struct dm_ioctl *io;
	unsigned dev;
	int fd, rc;

	if (!buffer)
		return -1;
	fd = open("/dev/device-mapper", O_RDWR);
	if (fd < 0) {
		if (errno == ENOENT) {
			mknod("/dev/device-mapper", 0600 | S_IFCHR, makedev(10, 236));
			fd = open("/dev/device-mapper", O_RDWR);
		}
		if (fd < 0) {
			free(buffer);
			return -1;
		}
	}
	io = (struct dm_ioctl *)buffer;
	dm_ioctl_init(io, 4096, name, 0);
	rc = ioctl(fd, DM_DEV_STATUS, io);
	dev = io->dev;
	close(fd);
	free(buffer);
	if (rc < 0)
		return -1;
	dm_node(buf, len, dev);
	return 0;
}

static int dm_create(const char *name, const char *loopdev, const char *key,
		     unsigned int num_sectors, char *buf, size_t len)
{
	char *buffer = malloc(4096);
	struct dm_ioctl *io;
	struct dm_target_spec *tgt;
	char *params;
	int fd, rc = -1;

	if (!buffer)
		return -1;
	fd = open("/dev/device-mapper", O_RDWR);
	if (fd < 0) {
		if (errno == ENOENT) {
			mknod("/dev/device-mapper", 0600 | S_IFCHR, makedev(10, 236));
			fd = open("/dev/device-mapper", O_RDWR);
		}
		if (fd < 0) {
			free(buffer);
			return -1;
		}
	}
	io = (struct dm_ioctl *)buffer;

	dm_ioctl_init(io, 4096, name, 0);
	if (ioctl(fd, DM_DEV_CREATE, io) < 0) {
		logmsg("asec: DM_DEV_CREATE %s: %s", name, strerror(errno));
		goto out;
	}
	/* Legacy geometry, as stock vold sets it. */
	dm_ioctl_init(io, 4096, name, 0);
	params = buffer + sizeof(struct dm_ioctl);
	strcpy(params, "0 64 63 0");
	params = align8(params + strlen(params) + 1);
	if (ioctl(fd, DM_DEV_SET_GEOMETRY, io) < 0) {
		logmsg("asec: DM_DEV_SET_GEOMETRY %s: %s", name, strerror(errno));
		goto out_destroy;
	}
	dm_ioctl_init(io, 4096, name, 0);
	if (ioctl(fd, DM_DEV_STATUS, io) < 0) {
		logmsg("asec: DM_DEV_STATUS %s: %s", name, strerror(errno));
		goto out_destroy;
	}
	dm_node(buf, len, io->dev);

	tgt = (struct dm_target_spec *)(buffer + sizeof(struct dm_ioctl));
	dm_ioctl_init(io, 4096, name, DM_STATUS_TABLE_FLAG);
	io->target_count = 1;
	tgt->status = 0;
	tgt->sector_start = 0;
	tgt->length = num_sectors;
	strcpy(tgt->target_type, "crypt");
	params = (char *)align8(buffer + sizeof(struct dm_ioctl) +
				sizeof(struct dm_target_spec));
	sprintf(params, "twofish %s 0 %s 0", key, loopdev);
	params = (char *)align8(params + strlen(params) + 1);
	tgt->next = params - buffer;
	if (ioctl(fd, DM_TABLE_LOAD, io) < 0) {
		logmsg("asec: DM_TABLE_LOAD %s: %s", name, strerror(errno));
		goto out_destroy;
	}
	dm_ioctl_init(io, 4096, name, 0);
	if (ioctl(fd, DM_DEV_SUSPEND, io) < 0) {	/* 0 flags = resume, per stock */
		logmsg("asec: DM_DEV_SUSPEND/resume %s: %s", name, strerror(errno));
		goto out_destroy;
	}
	rc = 0;
	goto out;
out_destroy:
	ioctl(fd, DM_DEV_REMOVE, io);
out:
	close(fd);
	free(buffer);
	return rc;
}

static int dm_destroy(const char *name)
{
	char *buffer = malloc(4096);
	struct dm_ioctl *io;
	int fd, rc;

	if (!buffer)
		return -1;
	fd = open("/dev/device-mapper", O_RDWR);
	if (fd < 0) {
		free(buffer);
		return -1;
	}
	io = (struct dm_ioctl *)buffer;
	dm_ioctl_init(io, 4096, name, 0);
	rc = ioctl(fd, DM_DEV_REMOVE, io);
	if (rc < 0 && errno == ENXIO)
		rc = 0;
	close(fd);
	free(buffer);
	return rc;
}

/* ------------------------------------------------------------- FAT helpers */
static int fat_mount(const char *dev, const char *mp, int ro, int remount,
		     int executable, int uid, int gid, int mask)
{
	unsigned long flags = MS_NODEV | MS_NOSUID | MS_DIRSYNC;
	char data[128];
	int rc;

	if (!executable)
		flags |= MS_NOEXEC;
	if (ro)
		flags |= MS_RDONLY;
	if (remount)
		flags |= MS_REMOUNT;
	snprintf(data, sizeof(data), "utf8,uid=%d,gid=%d,fmask=%03o,dmask=%03o,shortname=mixed",
		 uid, gid, mask, mask);
	rc = mount(dev, mp, "vfat", flags, data);
	if (rc < 0 && errno == EROFS && !ro) {
		logmsg("asec: %s looks read-only, retrying mount RO", dev);
		rc = mount(dev, mp, "vfat", flags | MS_RDONLY, data);
	}
	return rc;
}

/* Fat::format: newfs_msdos -F 32 -O android -c 8 -s <sectors> <dev> */
static int fat_format(const char *dev, unsigned int num_sectors)
{
	char secbuf[24];
	pid_t pid;
	int status = 0, waited_ms = 0;

	snprintf(secbuf, sizeof(secbuf), "%u", num_sectors);
	pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		execl(newfs_path, newfs_path, "-F", "32", "-O", "android",
		      "-c", "8", "-s", secbuf, dev, (char *)NULL);
		_exit(127);
	}
	/*
	 * Don't wait forever on a wedged mkfs: a 36 MB container needs writes
	 * to only the FAT metadata area, far below 45 s even on this CPU.  If
	 * it does not finish, kill and report the step.  The outer create
	 * guard still bounds the whole operation in case dm/loop is stuck.
	 */
	for (;;) {
		pid_t w = waitpid(pid, &status, WNOHANG);

		if (w == pid)
			break;
		if (w < 0) {
			if (errno == EINTR)
				continue;
			logmsg("asec: waitpid(format %s): %s", dev,
			       strerror(errno));
			errno = EIO;
			return -1;
		}
		if (waited_ms >= 45000) {
			logmsg("asec: format of %s timed out after 45 s, killing pid %d",
			       dev, (int)pid);
			kill(pid, SIGKILL);
			for (waited_ms = 0; waited_ms < 2000; waited_ms += 20) {
				if (waitpid(pid, &status, WNOHANG) == pid)
					break;
				usleep(20000);
			}
			errno = ETIMEDOUT;
			return -1;
		}
		usleep(20000);
		waited_ms += 20;
	}
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		return 0;
	logmsg("asec: format of %s failed (status 0x%x)", dev, status);
	errno = EIO;
	return -1;
}

/* ---------------------------------------------------------- ASEC commands */
/* errno -> vold 4xx, exactly ResponseCode::convertFromErrno. */
static int asec_fail(int fd)
{
	char line[64];
	int code = 400;

	if (errno == ENODEV)
		code = 401;
	else if (errno == ENODATA)
		code = 402;
	else if (errno == EIO)
		code = 403;
	else if (errno == EBUSY)
		code = 405;
	else if (errno == ENOENT)
		code = 406;
	snprintf(line, sizeof(line), "%d asec operation failed", code);
	logmsg("asec: failed: %s -> %s", strerror(errno), line);
	return reply(fd, line);
}

static int asec_ok(int fd)
{
	return reply(fd, "200 asec operation succeeded");
}

static int do_create(const char *id, unsigned int size_mb, const char *fstype,
		     const char *key, int owner_uid)
{
	struct asec_superblock sb;
	unsigned int fat_size, num_img_sectors;
	char file[512], mp[512], hash[33], loopdev[64], dmdev[64];
	int fd, have_dm = 0;

	memset(&sb, 0, sizeof(sb));
	sb.magic = ASEC_SB_MAGIC;
	sb.ver = ASEC_SB_VER;

	if (size_mb < 1) {
		errno = EINVAL;
		return -1;
	}
	if (asec_file(file, sizeof(file), id) < 0 ||
	    asec_mountpoint(mp, sizeof(mp), id) < 0)
		return -1;
	if (access(file, F_OK) == 0) {
		errno = EADDRINUSE;
		return -1;
	}
	/* Sectors of payload + FAT headroom + superblock, rounded like stock. */
	fat_size = (((size_mb * 2048u) * 4) / 512 + 1) * 2;
	num_img_sectors = size_mb * 2048u + fat_size + 2;
	if (num_img_sectors % 63)
		num_img_sectors += 63 - (num_img_sectors % 63);

	logmsg("asec: create %s: %u MB / %u sectors", id, size_mb,
	       num_img_sectors);
	fd = open(file, O_CREAT | O_RDWR, 0600);
	if (fd < 0)
		return -1;
	if (ftruncate(fd, (off_t)(num_img_sectors + 1) * 512) < 0) {
		close(fd);
		unlink(file);
		return -1;
	}
	close(fd);
	logmsg("asec: create %s: image file ready", id);

	md5_hex(id, hash);
	if (loop_create(hash, file, loopdev, sizeof(loopdev)) < 0) {
		unlink(file);
		return -1;
	}
	logmsg("asec: create %s: loop %s", id, loopdev);
	strcpy(dmdev, loopdev);
	if (strcmp(key, "none")) {
		sb.c_cipher = ASEC_CIPHER_TWOFISH;
		logmsg("asec: create %s: dm_create %s", id, loopdev);
		if (dm_create(hash, loopdev, key, num_img_sectors,
			      dmdev, sizeof(dmdev)) < 0) {
			loop_destroy(loopdev);
			unlink(file);
			return -1;
		}
		have_dm = 1;
		logmsg("asec: create %s: dm ready %s", id, dmdev);
	} else {
		sb.c_cipher = ASEC_CIPHER_NONE;
	}
	/* Superblock in the last sector of the image, through the loop device
	 * (the dm mapping covers only num_img_sectors, starting at 0). */
	logmsg("asec: create %s: writing superblock", id);
	fd = open(loopdev, O_RDWR);
	if (fd < 0 || lseek(fd, (off_t)num_img_sectors * 512, SEEK_SET) < 0 ||
	    write(fd, &sb, sizeof(sb)) != (ssize_t)sizeof(sb)) {
		int e = errno;

		if (fd >= 0)
			close(fd);
		if (have_dm)
			dm_destroy(hash);
		loop_destroy(loopdev);
		unlink(file);
		errno = e ? e : EIO;
		return -1;
	}
	close(fd);
	logmsg("asec: create %s: superblock written", id);

	if (strcmp(fstype, "none")) {
		if (strcmp(fstype, "fat"))
			logmsg("asec: unknown fstype '%s' for container, formatting fat",
			     fstype);
		logmsg("asec: create %s: formatting %s", id, dmdev);
		if (fat_format(dmdev, num_img_sectors) < 0) {
			if (have_dm)
				dm_destroy(hash);
			loop_destroy(loopdev);
			unlink(file);
			return -1;
		}
		logmsg("asec: create %s: formatted", id);
		if (mkdir(mp, 0777) < 0 && errno != EEXIST) {
			if (have_dm)
				dm_destroy(hash);
			loop_destroy(loopdev);
			unlink(file);
			return -1;
		}
		logmsg("asec: create %s: mounting %s on %s", id, dmdev, mp);
		if (fat_mount(dmdev, mp, 0, 0, 0, owner_uid, 0, 0000) < 0) {
			logmsg("asec: create mount %s on %s: %s", id, mp, strerror(errno));
			if (have_dm)
				dm_destroy(hash);
			loop_destroy(loopdev);
			unlink(file);
			return -1;
		}
		logmsg("asec: create %s: mounted on %s", id, mp);
	}
	logmsg("asec: created %s (%u sectors, cipher %u)", id, num_img_sectors,
	     sb.c_cipher);
	return 0;
}

static int do_finalize(const char *id)
{
	char hash[33], mp[512], loopdev[64], dmdev[64];
	const char *dev;

	md5_hex(id, hash);
	if (loop_lookup(hash, loopdev, sizeof(loopdev)) < 0)
		return -1;
	if (asec_mountpoint(mp, sizeof(mp), id) < 0)
		return -1;
	if (!is_mounted(mp)) {
		errno = ENOENT;
		return -1;
	}
	dev = dm_lookup(hash, dmdev, sizeof(dmdev)) == 0 ? dmdev : loopdev;
	/* Remount read-only + executable (the source is ignored on remount). */
	return fat_mount(dev, mp, 1, 1, 1, 0, 0, 0227);
}

static int do_mount(const char *id, const char *key, int owner_uid)
{
	struct asec_superblock sb;
	char file[512], mp[512], hash[33], loopdev[64], dmdev[64];
	uint64_t nr_bytes = 0;
	unsigned int nr_sec;
	int fd, have_dm = 0, created_loop = 0;

	if (asec_file(file, sizeof(file), id) < 0 ||
	    asec_mountpoint(mp, sizeof(mp), id) < 0)
		return -1;
	if (access(file, F_OK) < 0)
		return -1;
	if (is_mounted(mp)) {
		errno = EBUSY;
		return -1;
	}
	md5_hex(id, hash);
	if (loop_lookup(hash, loopdev, sizeof(loopdev)) < 0) {
		if (loop_create(hash, file, loopdev, sizeof(loopdev)) < 0)
			return -1;
		created_loop = 1;
	}
	fd = open(loopdev, O_RDWR);
	if (fd < 0 || ioctl(fd, BLKGETSIZE64, &nr_bytes) < 0) {
		int e = errno;

		if (fd >= 0)
			close(fd);
		if (created_loop)
			loop_destroy(loopdev);
		errno = e ? e : EIO;
		return -1;
	}
	nr_sec = (unsigned int)(nr_bytes / 512);
	memset(&sb, 0, sizeof(sb));
	if (nr_sec < 1 || lseek(fd, (off_t)(nr_sec - 1) * 512, SEEK_SET) < 0 ||
	    read(fd, &sb, sizeof(sb)) != (ssize_t)sizeof(sb)) {
		close(fd);
		if (created_loop)
			loop_destroy(loopdev);
		errno = EIO;
		return -1;
	}
	close(fd);
	if (sb.magic != ASEC_SB_MAGIC || sb.ver != ASEC_SB_VER) {
		logmsg("asec: %s: bad superblock magic/ver (%08x/%02x)", id,
		     sb.magic, sb.ver);
		if (created_loop)
			loop_destroy(loopdev);
		errno = EMEDIUMTYPE;
		return -1;
	}
	nr_sec--;	/* the dm mapping must not cover the superblock */
	strcpy(dmdev, loopdev);
	if (strcmp(key, "none")) {
		if (dm_lookup(hash, dmdev, sizeof(dmdev)) < 0) {
			if (dm_create(hash, loopdev, key, nr_sec,
				      dmdev, sizeof(dmdev)) < 0) {
				if (created_loop)
					loop_destroy(loopdev);
				return -1;
			}
		}
		have_dm = 1;
	}
	if (mkdir(mp, 0777) < 0 && errno != EEXIST) {
		if (have_dm)
			dm_destroy(hash);
		if (created_loop)
			loop_destroy(loopdev);
		return -1;
	}
	if (fat_mount(dmdev, mp, 1, 0, 1, owner_uid, 0, 0222) < 0) {
		logmsg("asec: mount %s on %s: %s", id, mp, strerror(errno));
		if (have_dm)
			dm_destroy(hash);
		if (created_loop)
			loop_destroy(loopdev);
		return -1;
	}
	logmsg("asec: mounted %s", id);
	return 0;
}

static int do_unmount(const char *id, int force)
{
	char mp[512], hash[33], loopdev[64];
	int i, rc = -1;

	if (asec_mountpoint(mp, sizeof(mp), id) < 0)
		return -1;
	md5_hex(id, hash);
	if (!is_mounted(mp)) {
		errno = ENOENT;
		return -1;
	}
	for (i = 0; i < 5; i++) {
		if (umount(mp) == 0) {
			rc = 0;
			break;
		}
		if (errno == EINVAL || errno == ENOENT) {
			rc = 0;
			break;
		}
		logmsg("asec: unmount %s attempt %d: %s", id, i + 1, strerror(errno));
		usleep(250000);
	}
	if (rc < 0 && force && umount2(mp, MNT_DETACH) == 0)
		rc = 0;
	if (rc < 0) {
		errno = EBUSY;
		return -1;
	}
	rmdir(mp);
	dm_destroy(hash);
	if (loop_lookup(hash, loopdev, sizeof(loopdev)) == 0)
		loop_destroy(loopdev);
	logmsg("asec: unmounted %s", id);
	return 0;
}

static int do_destroy(const char *id, int force)
{
	char file[512], mp[512], hash[33], loopdev[64];

	if (asec_file(file, sizeof(file), id) < 0 ||
	    asec_mountpoint(mp, sizeof(mp), id) < 0)
		return -1;
	md5_hex(id, hash);
	if (is_mounted(mp) && do_unmount(id, force) < 0)
		return -1;
	dm_destroy(hash);
	if (loop_lookup(hash, loopdev, sizeof(loopdev)) == 0)
		loop_destroy(loopdev);
	if (unlink(file) < 0)
		return -1;
	rmdir(mp);
	logmsg("asec: destroyed %s", id);
	return 0;
}

static int do_rename(const char *old_id, const char *new_id)
{
	char f1[512], f2[512], mp[512];

	if (asec_file(f1, sizeof(f1), old_id) < 0 ||
	    asec_file(f2, sizeof(f2), new_id) < 0 ||
	    asec_mountpoint(mp, sizeof(mp), old_id) < 0)
		return -1;
	if (is_mounted(mp)) {
		errno = EBUSY;
		return -1;
	}
	if (asec_mountpoint(mp, sizeof(mp), new_id) < 0)
		return -1;
	if (is_mounted(mp)) {
		errno = EBUSY;
		return -1;
	}
	if (access(f2, F_OK) == 0) {
		errno = EADDRINUSE;
		return -1;
	}
	return rename(f1, f2);
}

enum asec_op_kind {
	ASEC_OP_CREATE,
	ASEC_OP_FINALIZE,
	ASEC_OP_DESTROY,
	ASEC_OP_MOUNT,
	ASEC_OP_UNMOUNT,
	ASEC_OP_RENAME,
};

struct asec_req {
	enum asec_op_kind kind;
	char id[256];
	char id2[256];
	char fstype[16];
	char key[512];
	unsigned int size_mb;
	int uid;
	int force;
};

static int run_asec_op(const struct asec_req *q)
{
	switch (q->kind) {
	case ASEC_OP_CREATE:
		return do_create(q->id, q->size_mb, q->fstype, q->key, q->uid);
	case ASEC_OP_FINALIZE:
		return do_finalize(q->id);
	case ASEC_OP_DESTROY:
		return do_destroy(q->id, q->force);
	case ASEC_OP_MOUNT:
		return do_mount(q->id, q->key, q->uid);
	case ASEC_OP_UNMOUNT:
		return do_unmount(q->id, q->force);
	case ASEC_OP_RENAME:
		return do_rename(q->id, q->id2);
	}
	errno = EINVAL;
	return -1;
}

/*
 * Run one ASEC filesystem operation in a child process and wait at most
 * timeout_ms for it.  A mount or dm-crypt/loop I/O that blocks forever on the
 * hardware would otherwise wedge fakevold's single accept/serve loop and with
 * it every vold client (MountService, PackageManager -> framework ANR): the
 * hardware ASEC create hang was stuck exactly this way.  The child
 * reports its rc/errno through a pipe; on timeout it is killed and the client
 * gets an ordinary failure, while the main process stays responsive.

 * Kill the worker's entire process group (fat_format spawns a grandchild)
 * and reap it without blocking the accept loop on a D-state task. */
static void kill_worker_group(pid_t pid)
{
	int status, i;

	kill(-pid, SIGKILL);
	for (i = 0; i < 100; i++) {	/* reap briefly; a D-state child may linger */
		pid_t r = waitpid(pid, &status, WNOHANG);

		if (r == pid || (r < 0 && errno == ECHILD))
			break;
		usleep(20000);
	}
}

static int run_guarded_op(const char *what, int timeout_ms,
			  const struct asec_req *q)
{
	struct op_reply { int rc; int err; } rep;
	int pfd[2], status, ticks, i;
	pid_t pid;
	ssize_t n;

	if (pipe(pfd) < 0)
		return -1;
	for (i = 0; i < 2; i++) {
		if (fcntl(pfd[i], F_SETFD, FD_CLOEXEC) < 0) {
			int e = errno;

			close(pfd[0]);
			close(pfd[1]);
			errno = e;
			return -1;
		}
	}
	/* The reply must never block fakevold if a child/grandchild wedges. */
	if (fcntl(pfd[0], F_SETFL, O_NONBLOCK) < 0) {
		int e = errno;

		close(pfd[0]);
		close(pfd[1]);
		errno = e;
		return -1;
	}
	pid = fork();
	if (pid < 0) {
		int e = errno;

		close(pfd[0]);
		close(pfd[1]);
		errno = e;
		return -1;
	}
	if (pid == 0) {
		close(pfd[0]);
		setpgid(0, 0);
		errno = 0;
		rep.rc = run_asec_op(q);
		rep.err = errno;
		if (write(pfd[1], &rep, sizeof(rep)) != (ssize_t)sizeof(rep))
			_exit(1);
		_exit(0);
	}
	setpgid(pid, pid);	/* race with the child's setpgid: one of them wins */
	close(pfd[1]);
	ticks = timeout_ms / 20;
	for (i = 0; i < ticks; i++) {
		pid_t w = waitpid(pid, &status, WNOHANG);

		if (w == pid) {
			size_t got = 0;
			int tries = 0;

			while (got < sizeof(rep)) {
				n = read(pfd[0], (char *)&rep + got,
					 sizeof(rep) - got);
				if (n > 0) {
					got += n;
					continue;
				}
				if (n < 0 && (errno == EINTR || errno == EAGAIN ||
					      errno == EWOULDBLOCK) && tries < 25) {
					tries++;
					usleep(20000);
					continue;
				}
				break;
			}
			close(pfd[0]);
			if (got != sizeof(rep)) {
				errno = EIO;
				return -1;
			}
			errno = rep.err;
			return rep.rc;
		}
		if (w < 0 && errno != EINTR) {
			int e = errno;

			kill_worker_group(pid);
			close(pfd[0]);
			errno = e;
			return -1;
		}
		usleep(20000);
	}
	logmsg("asec: %s timed out after %d ms (worker pid %d), aborting",
	       what, timeout_ms, (int)pid);
	kill_worker_group(pid);
	close(pfd[0]);
	errno = ETIMEDOUT;
	return -1;
}

static int handle_asec(int fd, char *cmd)
{
	char *argv[16], *save = NULL, *tok;
	struct asec_req q;
	int argc = 0, rc;

	for (tok = strtok_r(cmd, " \t", &save); tok && argc < 16;
	     tok = strtok_r(NULL, " \t", &save))
		argv[argc++] = tok;
	if (argc < 2)
		return reply(fd, "500 Missing Argument");
	asec_setup();
	if (!strcmp(argv[1], "list")) {
		DIR *d = opendir(sec_asect_dir);
		struct dirent *dent;

		if (!d) {
			logmsg("asec: list: cannot open %s: %s", sec_asect_dir,
			     strerror(errno));
			return reply(fd, "400 Failed to open asec dir");
		}
		while ((dent = readdir(d))) {
			size_t n = strlen(dent->d_name);
			char line[512];

			if (dent->d_name[0] == '.' || n <= 5 ||
			    strcmp(dent->d_name + n - 5, ".asec"))
				continue;
			snprintf(line, sizeof(line), "111 %.*s",
				 (int)(n - 5), dent->d_name);
			if (reply(fd, line)) {
				closedir(d);
				return -1;
			}
		}
		closedir(d);
		return asec_ok(fd);
	}
	if (!strcmp(argv[1], "create")) {
		char *end;
		unsigned long size;

		if (argc != 7)
			return reply(fd, "500 Usage: asec create <container-id> <size_mb> <fstype> <key> <ownerUid>");
		if (!valid_id(argv[2])) {
			errno = EINVAL;
			return asec_fail(fd);
		}
		errno = 0;
		size = strtoul(argv[3], &end, 10);
		if (errno == ERANGE || end == argv[3] || *end != '\0' ||
		    size == 0 || size > 32768) {
			errno = EINVAL;
			return asec_fail(fd);
		}
		memset(&q, 0, sizeof(q));
		q.kind = ASEC_OP_CREATE;
		snprintf(q.id, sizeof(q.id), "%s", argv[2]);
		snprintf(q.fstype, sizeof(q.fstype), "%s", argv[4]);
		snprintf(q.key, sizeof(q.key), "%s", argv[5]);
		q.size_mb = (unsigned int)size;
		q.uid = atoi(argv[6]);
		rc = run_guarded_op("create", 60000, &q);
		return rc ? asec_fail(fd) : asec_ok(fd);
	}
	if (!strcmp(argv[1], "finalize")) {
		if (argc != 3)
			return reply(fd, "500 Usage: asec finalize <container-id>");
		if (!valid_id(argv[2])) {
			errno = EINVAL;
			return asec_fail(fd);
		}
		memset(&q, 0, sizeof(q));
		q.kind = ASEC_OP_FINALIZE;
		snprintf(q.id, sizeof(q.id), "%s", argv[2]);
		rc = run_guarded_op("finalize", 30000, &q);
		return rc ? asec_fail(fd) : asec_ok(fd);
	}
	if (!strcmp(argv[1], "destroy")) {
		if (argc < 3)
			return reply(fd, "500 Usage: asec destroy <container-id> [force]");
		if (!valid_id(argv[2])) {
			errno = EINVAL;
			return asec_fail(fd);
		}
		memset(&q, 0, sizeof(q));
		q.kind = ASEC_OP_DESTROY;
		snprintf(q.id, sizeof(q.id), "%s", argv[2]);
		q.force = argc > 3 && !strcmp(argv[3], "force");
		rc = run_guarded_op("destroy", 30000, &q);
		return rc ? asec_fail(fd) : asec_ok(fd);
	}
	if (!strcmp(argv[1], "mount")) {
		if (argc != 5)
			return reply(fd, "500 Usage: asec mount <namespace-id> <key> <ownerUid>");
		if (!valid_id(argv[2])) {
			errno = EINVAL;
			return asec_fail(fd);
		}
		memset(&q, 0, sizeof(q));
		q.kind = ASEC_OP_MOUNT;
		snprintf(q.id, sizeof(q.id), "%s", argv[2]);
		snprintf(q.key, sizeof(q.key), "%s", argv[3]);
		q.uid = atoi(argv[4]);
		rc = run_guarded_op("mount", 30000, &q);
		return rc ? asec_fail(fd) : asec_ok(fd);
	}
	if (!strcmp(argv[1], "unmount")) {
		if (argc < 3)
			return reply(fd, "500 Usage: asec unmount <container-id> [force]");
		if (!valid_id(argv[2])) {
			errno = EINVAL;
			return asec_fail(fd);
		}
		memset(&q, 0, sizeof(q));
		q.kind = ASEC_OP_UNMOUNT;
		snprintf(q.id, sizeof(q.id), "%s", argv[2]);
		q.force = argc > 3 && !strcmp(argv[3], "force");
		rc = run_guarded_op("unmount", 30000, &q);
		return rc ? asec_fail(fd) : asec_ok(fd);
	}
	if (!strcmp(argv[1], "rename")) {
		if (argc != 4)
			return reply(fd, "500 Usage: asec rename <old_id> <new_id>");
		if (!valid_id(argv[2]) || !valid_id(argv[3])) {
			errno = EINVAL;
			return asec_fail(fd);
		}
		memset(&q, 0, sizeof(q));
		q.kind = ASEC_OP_RENAME;
		snprintf(q.id, sizeof(q.id), "%s", argv[2]);
		snprintf(q.id2, sizeof(q.id2), "%s", argv[3]);
		rc = run_guarded_op("rename", 30000, &q);
		return rc ? asec_fail(fd) : asec_ok(fd);
	}
	if (!strcmp(argv[1], "path")) {
		char file[512], line[512];
		int n;

		if (argc != 3)
			return reply(fd, "500 Usage: asec path <container-id>");
		if (!valid_id(argv[2])) {
			errno = EINVAL;
			return asec_fail(fd);
		}
		if (asec_file(file, sizeof(file), argv[2]) < 0)
			return asec_fail(fd);
		if (access(file, F_OK) < 0)
			return asec_fail(fd);
		n = snprintf(line, sizeof(line), "211 %s/%s", asec_dir, argv[2]);
		if (n < 0 || (size_t)n >= sizeof(line)) {
			errno = ENAMETOOLONG;
			return asec_fail(fd);
		}
		return reply(fd, line);	/* no 200 follows, as in stock vold */
	}
	return reply(fd, "500 Unknown asec cmd");
}

static int handle(int fd, char *cmd)
{
	char line[256];

	if (!strcmp(cmd, "volume list")) {
		snprintf(line, sizeof(line), "110 %s %s %d", LABEL, MOUNTPOINT,
			 STATE_MOUNTED);
		if (reply(fd, line))
			return -1;
		return reply(fd, "200 Volumes listed.");
	}
	if (!strncmp(cmd, "share status", 12))
		return reply(fd, "210 ums unavailable");
	if (!strncmp(cmd, "asec ", 5) || !strcmp(cmd, "asec"))
		return handle_asec(fd, cmd);
	if (!strncmp(cmd, "storage users", 13))
		return reply(fd, "200 Storage list completed");
	if (!strncmp(cmd, "volume mount", 12))
		return reply(fd, "200 volume operation succeeded");
	if (!strncmp(cmd, "volume unmount", 14) ||
	    !strncmp(cmd, "volume format", 13) ||
	    !strncmp(cmd, "volume share", 12)) {
		logk("refused \"%s\": the card is owned by the bring-up init", cmd);
		return reply(fd, "405 Operation not supported on this device");
	}
	return reply(fd, "200 Command succeeded");
}

static void serve(int fd)
{
	char buf[1024];
	size_t have = 0;

	for (;;) {
		ssize_t n;
		char *start, *end;

		if (have >= sizeof(buf) - 1)
			have = 0; /* oversized garbage: drop it */
		n = read(fd, buf + have, sizeof(buf) - 1 - have);
		if (n <= 0)
			return;
		have += (size_t)n;
		buf[have] = '\0';
		start = buf;
		/* commands are NUL-terminated (some clients add a newline) */
		while ((end = memchr(start, '\0', buf + have - start)) &&
		       end < buf + have) {
			char *nl = memchr(start, '\n', (size_t)(end - start));

			if (nl)
				*nl = '\0';
			if (*start && handle(fd, start))
				return;
			start = end + 1;
		}
		have = (size_t)(buf + have - start);
		memmove(buf, start, have);
	}
}

static void take_env(const char *name, char *dst, size_t len)
{
	const char *v = getenv(name);

	if (v && *v) {
		snprintf(dst, len, "%s", v);
		custom_paths = 1;
	}
}

int main(void)
{
	const char *env = getenv("ANDROID_SOCKET_vold");
	int lfd;

	signal(SIGPIPE, SIG_IGN);
	take_env("FAKEVOLD_SECURE_DIR", sec_asect_dir, sizeof(sec_asect_dir));
	take_env("FAKEVOLD_ASEC_DIR", asec_dir, sizeof(asec_dir));
	take_env("FAKEVOLD_SDCARD_DIR", sdcard_dir, sizeof(sdcard_dir));
	take_env("FAKEVOLD_NEWFS", newfs_path, sizeof(newfs_path));
	asec_setup();
	if (env) {
		lfd = atoi(env);
	} else {
		struct sockaddr_un a;

		lfd = socket(AF_UNIX, SOCK_STREAM, 0);
		memset(&a, 0, sizeof(a));
		a.sun_family = AF_UNIX;
		strcpy(a.sun_path, "/dev/socket/vold");
		mkdir("/dev/socket", 0755);
		unlink(a.sun_path);
		if (lfd < 0 || bind(lfd, (struct sockaddr *)&a, sizeof(a)) < 0) {
			perror("fakevold: bind /dev/socket/vold");
			return 1;
		}
		chmod(a.sun_path, 0666);
	}
	if (listen(lfd, 4) < 0) {
		perror("fakevold: listen");
		return 1;
	}
	logk("serving %s as mounted", MOUNTPOINT);
	for (;;) {
		int fd = accept(lfd, NULL, NULL);

		if (fd < 0) {
			if (errno == EINTR)
				continue;
			sleep(1);
			continue;
		}
		serve(fd);
		close(fd);
		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
	}
}
