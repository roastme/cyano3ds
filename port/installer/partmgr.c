// SPDX-License-Identifier: GPL-2.0-only
/*
 * partmgr.c - SD-card / ext4 inspection and FAT32 restore for the Cyano3DS
 *             installer's partition-manager mode.
 *
 * The installer FIRM runs before Android, with the SD card's FAT32 partition
 * unmounted and raw block access to the whole card.  This helper is deliberately
 * small and static (no libext2fs, no parted): it reads the MBR, the FAT32 BPB
 * and FAT, and the ext4 superblock and group descriptors directly.
 *
 * Subcommands:
 *
 *   partmgr info <whole-disk>          print card size, MBR entries, a machine-
 *                                      readable EXT4-GEOM line, FAT32 free
 *                                      space, ext4 size/usage and the read-only
 *                                      ext4 check result
 *   partmgr check <whole-disk>         read-only ext4 check; 0 = clean,
 *                                      1 = problems, 2 = usage error
 *   partmgr delete --yes <whole-disk>  remove the ext4 MBR entry and restore
 *                                      the FAT32 volume to the end of the card
 *                                      (no file data is moved or erased)
 *
 * All three commands are read-only except `delete --yes`.  `check` verifies the
 * ext4 superblock and group descriptors without writing (the on-device
 * equivalent of the first pass of `e2fsck -fn`); a full fsck/repair still needs
 * e2fsck on a PC.  `delete` is gated by --yes as well as the installer's A/B
 * confirmation, so an accidental invocation cannot change the card.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/fs.h>
#endif

#define SECTOR		512u
#define MBR_PART	446
#define FAT_CHUNK	(64u * 1024u)
#define GDT_CHUNK	(32u * 1024u)

/* ext4 superblock / group-descriptor bits (linux/ext4.h). */
#define EXT4_MAGIC		0xef53u
#define EXT4_VALID_FS		0x0001u
#define EXT4_ERROR_FS		0x0002u
#define EXT4_FEATURE_INCOMPAT_64BIT	0x0080u
#define EXT4_INCOMPAT_ALLOW	(0x0002u | 0x0040u | 0x0080u | 0x0200u | \
				 0x0400u | 0x1000u)
	/* FILETYPE | EXTENTS | 64BIT | FLEX_BG | EA_INODE | DIRDATA */
#define EXT4_RO_COMPAT_ALLOW	(0x0001u | 0x0002u | 0x0008u | 0x0010u | \
				 0x0020u | 0x0040u | 0x0200u | 0x0400u)
	/* SPARSE_SUPER | LARGE_FILE | HUGE_FILE | GDT_CSUM | DIR_NLINK |
	 * EXTRA_ISIZE | BIGALLOC | METADATA_CSUM */
#define EXT2_BG_INODE_UNINIT	0x0001u
#define EXT2_BG_BLOCK_UNINIT	0x0002u

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = v & 0xff;
	p[1] = (v >> 8) & 0xff;
	p[2] = (v >> 16) & 0xff;
	p[3] = (v >> 24) & 0xff;
}

static int read_at(int fd, uint64_t off, void *buf, size_t len)
{
	ssize_t n;
	uint8_t *p = buf;

	while (len) {
		n = pread(fd, p, len, (off_t)off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		p += n;
		off += (uint64_t)n;
		len -= (size_t)n;
	}
	return 0;
}

static int write_at(int fd, uint64_t off, const void *buf, size_t len)
{
	ssize_t n;
	const uint8_t *p = buf;

	while (len) {
		n = pwrite(fd, p, len, (off_t)off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		p += n;
		off += (uint64_t)n;
		len -= (size_t)n;
	}
	return 0;
}

static int is_fat_type(uint8_t t)
{
	return t == 0x01 || t == 0x04 || t == 0x06 ||
	       t == 0x0b || t == 0x0c || t == 0x0e;
}

static uint64_t align_down(uint64_t v, uint64_t a)
{
	return (v / a) * a;
}

static void mib(char *buf, size_t n, uint64_t bytes)
{
	snprintf(buf, n, "%.1f MiB", (double)bytes / (1024.0 * 1024.0));
}

struct disk {
	int fd;
	int rw;
	uint64_t sectors;
	uint8_t mbr[SECTOR];
	int fat;
	int ext4;
	int npart;
};

static void disk_close(struct disk *d)
{
	if (d->fd >= 0)
		close(d->fd);
	d->fd = -1;
}

/* Tell the kernel to re-read the partition table after an MBR rewrite.  On a
 * block device a failure leaves the kernel with stale partitions, so subsequent
 * writes to $PART2 would hit the wrong sectors: that is fatal.  Regular files
 * (host tests) have no kernel partition table to refresh. */
static int reread_parttable(int fd)
{
#ifdef BLKRRPART
	struct stat st;

	if (fstat(fd, &st) == 0 && S_ISBLK(st.st_mode) &&
	    ioctl(fd, BLKRRPART) < 0) {
		fprintf(stderr, "partmgr: BLKRRPART failed (%s); the kernel "
			"partition table is stale, run partprobe or reboot "
			"before writing\n", strerror(errno));
		return -1;
	}
#endif
	return 0;
}

static int disk_open(struct disk *d, const char *path, int rw)
{
	uint64_t bytes = 0;
	int i;

	memset(d, 0, sizeof(*d));
	d->fat = d->ext4 = -1;
	d->fd = open(path, rw ? O_RDWR : O_RDONLY);
	if (d->fd < 0) {
		fprintf(stderr, "partmgr: %s: %s\n", path, strerror(errno));
		return -1;
	}
	d->rw = rw;
#ifdef BLKGETSIZE64
	if (ioctl(d->fd, BLKGETSIZE64, &bytes) < 0)
#endif
	{
		off_t end = lseek(d->fd, 0, SEEK_END);

		if (end < 0) {
			fprintf(stderr, "partmgr: cannot get size of %s: %s\n",
				path, strerror(errno));
			disk_close(d);
			return -1;
		}
		bytes = (uint64_t)end;
	}
	d->sectors = bytes / SECTOR;
	if (d->sectors < 65536 || read_at(d->fd, 0, d->mbr, SECTOR) < 0) {
		fprintf(stderr, "partmgr: %s is too small or unreadable\n", path);
		disk_close(d);
		return -1;
	}
	if (d->mbr[510] != 0x55 || d->mbr[511] != 0xaa) {
		fprintf(stderr, "partmgr: no MBR signature on %s\n", path);
		disk_close(d);
		return -1;
	}
	for (i = 0; i < 4; i++) {
		uint8_t t = d->mbr[MBR_PART + i * 16 + 4];

		if (t == 0)
			continue;
		d->npart++;
		if (is_fat_type(t) && d->fat < 0)
			d->fat = i;
		else if (t == 0x83 && d->ext4 < 0)
			d->ext4 = i;
	}
	return 0;
}

static uint64_t part_start(const struct disk *d, int idx)
{
	return le32(d->mbr + MBR_PART + idx * 16 + 8);
}

static uint64_t part_sectors(const struct disk *d, int idx)
{
	return le32(d->mbr + MBR_PART + idx * 16 + 12);
}

struct fat {
	uint64_t start;			/* first sector of the FAT32 volume */
	uint32_t bps, spc, reserved, nfats, fatsz, tot;
	uint64_t data_start, clusters;
	uint8_t boot[SECTOR];
	int bkboot, fsinfo;
};

static int fat_open(struct disk *d, struct fat *f)
{
	if (d->fat < 0) {
		fprintf(stderr, "partmgr: no FAT32 partition in the MBR\n");
		return -1;
	}
	f->start = part_start(d, d->fat);
	if (read_at(d->fd, f->start * SECTOR, f->boot, SECTOR) < 0 ||
	    f->boot[510] != 0x55 || f->boot[511] != 0xaa ||
	    memcmp(f->boot + 0x52, "FAT32", 5) != 0) {
		fprintf(stderr, "partmgr: partition %d has no FAT32 boot sector\n",
			d->fat + 1);
		return -1;
	}
	f->bps = le16(f->boot + 0x0b);
	f->spc = f->boot[0x0d];
	f->reserved = le16(f->boot + 0x0e);
	f->nfats = f->boot[0x10];
	f->fatsz = le32(f->boot + 0x24);
	f->tot = le32(f->boot + 0x20);
	if (f->bps < 512 || f->bps > 4096 || (f->bps & (f->bps - 1)) ||
	    f->spc == 0 || (f->spc & (f->spc - 1)) || f->spc > 128 ||
	    f->reserved < 1 || f->nfats < 1 || f->nfats > 4 || f->fatsz == 0) {
		fprintf(stderr, "partmgr: unsupported FAT32 geometry\n");
		return -1;
	}
	f->data_start = (uint64_t)f->reserved + (uint64_t)f->nfats * f->fatsz;
	if (f->tot <= f->data_start) {
		fprintf(stderr, "partmgr: FAT32 has no data area\n");
		return -1;
	}
	f->clusters = (f->tot - f->data_start) / f->spc;
	f->bkboot = le16(f->boot + 0x32);
	f->fsinfo = le16(f->boot + 0x30);
	return 0;
}

/* Walk the first FAT in bounded chunks; never allocate the whole FAT. */
static int fat_scan(struct disk *d, const struct fat *f,
		    uint64_t *max_used, uint64_t *free_clusters,
		    uint64_t *first_free)
{
	uint8_t buf[FAT_CHUNK];
	uint64_t entries = f->clusters, i = 2, done = 0;

	*max_used = 0;
	*free_clusters = 0;
	*first_free = 0;
	while (done < entries) {
		size_t want = entries - done;
		uint64_t off;

		if (want > sizeof(buf) / 4)
			want = sizeof(buf) / 4;
		off = f->start * SECTOR + (uint64_t)f->reserved * f->bps +
		      (done + 2) * 4;
		if (read_at(d->fd, off, buf, want * 4) < 0) {
			fprintf(stderr, "partmgr: cannot read FAT32: %s\n",
				strerror(errno));
			return -1;
		}
		for (i = 0; i < want; i++) {
			uint32_t v = le32(buf + i * 4) & 0x0fffffffu;
			uint64_t cl = done + 2 + i;

			if (v == 0) {
				(*free_clusters)++;
				if (!*first_free)
					*first_free = cl;
			} else if (v != 0x0ffffff7u && cl > *max_used) {
				*max_used = cl;
			}
		}
		done += want;
	}
	return 0;
}

/* Growing a FAT32 volume exposes FAT entries beyond the old BPB end.  Those
 * sectors may hold stale chains from an earlier, larger partition, so clear
 * the newly exposed range in every FAT copy before extending the BPB. */
static int fat_clear_tail(struct disk *d, const struct fat *f,
			  uint64_t from_cl, uint64_t to_cl)
{
	uint8_t zeros[FAT_CHUNK];
	uint64_t from = (from_cl + 2) * 4, to = (to_cl + 2) * 4;
	uint64_t fatsz_bytes = (uint64_t)f->fatsz * f->bps;
	uint32_t copy;

	if (to > fatsz_bytes) {
		fprintf(stderr, "partmgr: FAT tail is out of range\n");
		return -1;
	}
	if (to <= from)
		return 0;
	memset(zeros, 0, sizeof(zeros));
	for (copy = 0; copy < f->nfats; copy++) {
		uint64_t base = f->start * SECTOR +
				((uint64_t)f->reserved + copy * f->fatsz) * f->bps;
		uint64_t pos = from;

		while (pos < to) {
			size_t n = (size_t)(to - pos);

			if (n > sizeof(zeros))
				n = sizeof(zeros);
			if (write_at(d->fd, base + pos, zeros, n) < 0) {
				fprintf(stderr, "partmgr: cannot clear FAT tail: %s\n",
					strerror(errno));
				return -1;
			}
			pos += n;
		}
	}
	return 0;
}

static int fat_write_tot(struct disk *d, struct fat *f, uint32_t tot,
			 uint32_t free_clusters, uint32_t next_free)
{
	uint8_t sec[SECTOR];

	if (!d->rw) {
		fprintf(stderr, "partmgr: disk is open read-only\n");
		return -1;
	}
	put32(f->boot + 0x20, tot);
	if (write_at(d->fd, f->start * SECTOR, f->boot, SECTOR) < 0)
		goto err;
	if (f->bkboot > 0 && (uint32_t)f->bkboot < f->reserved &&
	    write_at(d->fd, (f->start + (uint64_t)f->bkboot) * SECTOR,
		     f->boot, SECTOR) < 0)
		goto err;
	if (f->fsinfo != 0 && f->fsinfo != 0xffff &&
	    (uint32_t)f->fsinfo < f->reserved) {
		uint64_t off = (f->start + (uint64_t)f->fsinfo) * SECTOR;

		if (read_at(d->fd, off, sec, sizeof(sec)) < 0)
			goto err;
		put32(sec + 0x1e8, free_clusters);
		put32(sec + 0x1ec, next_free);
		if (write_at(d->fd, off, sec, sizeof(sec)) < 0)
			goto err;
		if (f->bkboot > 0 && (uint32_t)f->bkboot + 1 < f->reserved) {
			off = (f->start + (uint64_t)f->bkboot + 1) * SECTOR;
			if (read_at(d->fd, off, sec, sizeof(sec)) < 0)
				memset(sec, 0, sizeof(sec));
			put32(sec + 0x1e8, free_clusters);
			put32(sec + 0x1ec, next_free);
			if (write_at(d->fd, off, sec, sizeof(sec)) < 0)
				goto err;
		}
	}
	if (fsync(d->fd) < 0)
		goto err;
	return 0;
err:
	fprintf(stderr, "partmgr: cannot write FAT32 metadata: %s\n",
		strerror(errno));
	return -1;
}

struct ext4 {
	uint64_t start, sectors, block_size, blocks, free_blocks;
	uint64_t free_inodes, inodes, itable_blocks, groups, gdt_off;
	uint32_t block_size_log, first_data, bpg, ipg, inode_size;
	uint32_t state, incompat, ro_compat, desc_size;
	uint8_t sb[1024];
};

static int ext4_open(struct disk *d, struct ext4 *e)
{
	memset(e, 0, sizeof(*e));
	if (d->ext4 < 0)
		return -1;
	e->start = part_start(d, d->ext4);
	e->sectors = part_sectors(d, d->ext4);
	if (read_at(d->fd, e->start * SECTOR + 1024, e->sb, sizeof(e->sb)) < 0)
		return -1;
	if (le16(e->sb + 0x38) != EXT4_MAGIC)
		return -1;
	e->block_size_log = le32(e->sb + 0x18);
	if (e->block_size_log > 6)
		return -1;
	e->block_size = 1024u << e->block_size_log;
	e->first_data = le32(e->sb + 0x14);
	e->bpg = le32(e->sb + 0x20);
	e->ipg = le32(e->sb + 0x28);
	e->inodes = le32(e->sb + 0x00);
	e->inode_size = le16(e->sb + 0x58);
	e->state = le16(e->sb + 0x3a);
	e->incompat = le32(e->sb + 0x60);
	e->ro_compat = le32(e->sb + 0x64);
	e->blocks = le32(e->sb + 0x04);
	e->free_blocks = le32(e->sb + 0x0c);
	e->free_inodes = le32(e->sb + 0x10);
	if (e->incompat & EXT4_FEATURE_INCOMPAT_64BIT) {
		e->blocks |= (uint64_t)le32(e->sb + 0x150) << 32;
		e->free_blocks |= (uint64_t)le32(e->sb + 0x158) << 32;
	}
	e->desc_size = (le32(e->sb + 0x4c) >= 1) ? le16(e->sb + 0xfe) : 0;
	if (e->desc_size != 64)
		e->desc_size = 32;
	if (!e->inode_size)
		e->inode_size = 128;
	if (!e->bpg || !e->ipg || !e->inodes || !e->blocks)
		return -1;
	if (e->blocks <= e->first_data || e->first_data == UINT32_MAX)
		return -1;
	e->groups = (e->blocks - e->first_data + e->bpg - 1) / e->bpg;
	e->gdt_off = (uint64_t)(e->first_data + 1) * e->block_size;
	e->itable_blocks = ((uint64_t)e->ipg * e->inode_size +
			    e->block_size - 1) / e->block_size;
	return 0;
}

/* Read-only check: superblock + group descriptors, no bytes written.  This is
 * the on-device subset of `e2fsck -fn` (bitmap/inode/directory traversal is
 * left to e2fsck on a PC). */
static int ext4_check(struct disk *d, int verbose, int *problems)
{
	struct ext4 e;
	uint8_t *gdt;
	uint64_t sum_blocks = 0, sum_inodes = 0, part_bytes;
	uint64_t idx, per_chunk;
	int bad = 0, rc = 0;

	*problems = 0;
	if (ext4_open(d, &e) < 0 || e.groups == 0) {
		fprintf(stderr, "ext4 check: no valid ext4 superblock on partition %d\n",
			d->ext4 + 1);
		return 1;
	}
#define ERR(fmt, ...) do { \
		bad++; \
		fprintf(stderr, "ext4 check: " fmt "\n", ##__VA_ARGS__); \
	} while (0)

	part_bytes = e.sectors * SECTOR;
	if ((e.incompat & ~EXT4_INCOMPAT_ALLOW) ||
	    (e.ro_compat & ~EXT4_RO_COMPAT_ALLOW))
		ERR("unsupported ext4 features (incompat=%#x ro_compat=%#x)",
		    e.incompat, e.ro_compat);
	if (e.state & EXT4_ERROR_FS)
		ERR("ext4 has the ERROR_FS flag; needs e2fsck on a PC");
	if (!(e.state & EXT4_VALID_FS))
		ERR("ext4 is not marked clean");
	if (e.block_size < 1024 || e.block_size > 65536 ||
	    e.first_data != (e.block_size == 1024 ? 1u : 0u))
		ERR("bad ext4 block size / first data block");
	if (e.bpg > 8 * e.block_size || e.ipg > 8 * e.block_size)
		ERR("bad blocks/inodes per group");
	if (e.inode_size < 128 || e.inode_size > e.block_size ||
	    (e.inode_size & (e.inode_size - 1)))
		ERR("bad inode size %u", e.inode_size);
	if (e.blocks > part_bytes / e.block_size)
		ERR("ext4 is larger than partition %d", d->ext4 + 1);
	if (e.free_blocks > e.blocks || e.free_inodes > e.inodes)
		ERR("free counts exceed total counts");
	if (e.inodes > e.ipg * e.groups)
		ERR("inode count exceeds group descriptors");
	if (e.gdt_off > part_bytes ||
	    e.groups * e.desc_size > part_bytes - e.gdt_off)
		ERR("group descriptor table does not fit in the partition");

	if (bad)
		goto out;

	per_chunk = GDT_CHUNK / e.desc_size;
	gdt = malloc((size_t)GDT_CHUNK);
	if (!gdt) {
		fprintf(stderr, "partmgr: out of memory\n");
		return 1;
	}
	for (idx = 0; idx < e.groups; idx += per_chunk) {
		uint64_t n = e.groups - idx;
		uint64_t j;

		if (n > per_chunk)
			n = per_chunk;
		if (read_at(d->fd, e.start * SECTOR + e.gdt_off +
			    idx * e.desc_size,
			    gdt, (size_t)(n * e.desc_size)) < 0) {
			ERR("cannot read group descriptor %llu",
			    (unsigned long long)idx);
			bad++;
			break;
		}
		for (j = 0; j < n; j++) {
			const uint8_t *p = gdt + j * e.desc_size;
			uint16_t flags = le16(p + 0x12);
			uint64_t bb = le32(p + 0x00), ib = le32(p + 0x04);
			uint64_t it = le32(p + 0x08);

			if (e.desc_size == 64) {
				bb |= (uint64_t)le32(p + 0x20) << 32;
				ib |= (uint64_t)le32(p + 0x24) << 32;
				it |= (uint64_t)le32(p + 0x28) << 32;
			}
			sum_blocks += le16(p + 0x0c);
			sum_inodes += le16(p + 0x0e);
			if (!(flags & EXT2_BG_BLOCK_UNINIT) &&
			    (bb < e.first_data || bb >= e.blocks))
				ERR("group %llu: bad block bitmap",
				    (unsigned long long)idx + j);
			if (!(flags & EXT2_BG_INODE_UNINIT) &&
			    (ib < e.first_data || ib >= e.blocks))
				ERR("group %llu: bad inode bitmap",
				    (unsigned long long)idx + j);
			if (it < e.first_data ||
			    it + e.itable_blocks > e.blocks)
				ERR("group %llu: bad inode table",
				    (unsigned long long)idx + j);
		}
	}
	free(gdt);
	if (sum_blocks != e.free_blocks)
		ERR("free block count %llu disagrees with descriptors (%llu)",
		    (unsigned long long)e.free_blocks,
		    (unsigned long long)sum_blocks);
	if (sum_inodes != e.free_inodes)
		ERR("free inode count %llu disagrees with descriptors (%llu)",
		    (unsigned long long)e.free_inodes,
		    (unsigned long long)sum_inodes);
#undef ERR
out:
	*problems = bad;
	if (bad)
		rc = 1;
	else if (verbose)
		printf("ext4 check: clean\n");
	return rc;
}

static int cmd_info(struct disk *d)
{
	struct fat f;
	struct ext4 e;
	uint64_t max_used = 0, fat_free = 0, first_free = 0, used, sectors;
	char a[64], b[64], c[64], l[20];
	int i, problems = 0;

	if (fat_open(d, &f) < 0)
		return 1;
	if (fat_scan(d, &f, &max_used, &fat_free, &first_free) < 0)
		return 1;
	mib(a, sizeof(a), d->sectors * SECTOR);
	printf("card: %s (%llu sectors)\n", a, (unsigned long long)d->sectors);
	for (i = 0; i < 4; i++) {
		const uint8_t *p = d->mbr + MBR_PART + i * 16;
		uint64_t st = le32(p + 8), sz = le32(p + 12);
		const char *type;

		if (!p[4])
			continue;
		if (is_fat_type(p[4]))
			type = "FAT32";
		else if (p[4] == 0x83)
			type = "ext4";
		else
			type = "other";
		mib(b, sizeof(b), sz * SECTOR);
		printf("MBR %d: %-5s LBA %llu, %s (type %02x)\n", i + 1, type,
		       (unsigned long long)st, b, p[4]);
	}
	if (d->ext4 >= 0)
		printf("EXT4-GEOM LBA %llu SECTORS %llu\n",
		       (unsigned long long)part_start(d, d->ext4),
		       (unsigned long long)part_sectors(d, d->ext4));
	mib(a, sizeof(a), f.tot * (uint64_t)f.bps);
	mib(b, sizeof(b), fat_free * f.spc * SECTOR);
	printf("FAT32 free: %s (%llu free clusters, highest used %llu)\n", b,
	       (unsigned long long)fat_free, (unsigned long long)max_used);
	printf("FAT32 volume: %s\n", a);

	if (d->ext4 < 0) {
		printf("ext4: none\n");
		return 0;
	}
	if (ext4_open(d, &e) < 0) {
		printf("ext4: no valid superblock on partition %d\n", d->ext4 + 1);
		return 0;
	}
	sectors = part_sectors(d, d->ext4);
	used = (e.blocks > e.free_blocks) ? e.blocks - e.free_blocks : 0;
	mib(a, sizeof(a), e.blocks * e.block_size);
	mib(b, sizeof(b), used * e.block_size);
	mib(c, sizeof(c), e.free_blocks * e.block_size);
	memcpy(l, e.sb + 0x78, 16);
	l[16] = '\0';
	printf("ext4: %s, %s used, %s free, label '%s'\n", a, b, c, l);
	if (sectors * SECTOR != e.blocks * e.block_size)
		printf("ext4 warning: partition is %llu sectors, filesystem uses "
		       "%llu blocks of %llu bytes\n",
		       (unsigned long long)sectors,
		       (unsigned long long)e.blocks,
		       (unsigned long long)e.block_size);
	ext4_check(d, 1, &problems);
	return 0;
}

static int cmd_check(struct disk *d)
{
	int problems = 0;
	int rc = ext4_check(d, 1, &problems);

	if (rc)
		printf("ext4 check: %d problem(s); read-only, nothing written\n",
		       problems);
	return rc;
}

/* Remove the ext4 MBR entry and grow the FAT32 BPB back to the end of the card.
 * No file data is moved or erased: FAT clusters beyond the old end were unused,
 * so they become free clusters when the volume grows. */
static int cmd_delete(struct disk *d)
{
	struct fat f;
	uint64_t max_used = 0, fat_free = 0, first_free = 0;
	uint64_t restore_sectors, restore_tot, new_clusters, new_free, next_free;
	uint64_t aligned;
	uint8_t *e;

	if (d->ext4 < 0) {
		printf("partmgr: no ext4 partition; nothing to delete\n");
		return 0;
	}
	if (d->npart != 2 || d->ext4 != d->fat + 1) {
		fprintf(stderr, "partmgr: expected FAT32 + ext4 only; "
			"refusing to edit this MBR\n");
		return 1;
	}
	if (fat_open(d, &f) < 0 || fat_scan(d, &f, &max_used, &fat_free,
					    &first_free) < 0)
		return 1;
	aligned = align_down(d->sectors, 2048);
	if (aligned <= f.start) {
		fprintf(stderr, "partmgr: card geometry is out of range\n");
		return 1;
	}
	restore_sectors = aligned - f.start;
	if (restore_sectors > 0xffffffffu / 2048u ||
	    part_start(d, d->ext4) + part_sectors(d, d->ext4) > d->sectors) {
		fprintf(stderr, "partmgr: card geometry is out of range\n");
		return 1;
	}
	restore_tot = (restore_sectors * SECTOR) / f.bps;
	if (restore_tot > 0xffffffffu) {
		fprintf(stderr, "partmgr: restored FAT32 is too large\n");
		return 1;
	}
	if (restore_tot <= f.data_start) {
		fprintf(stderr, "partmgr: restored FAT32 has no data area\n");
		return 1;
	}
	new_clusters = (restore_tot - f.data_start) / f.spc;
	if (new_clusters < 65525) {
		fprintf(stderr, "partmgr: restored FAT32 would have too few "
			"clusters\n");
		return 1;
	}
	if (new_clusters < f.clusters || max_used > new_clusters + 1) {
		fprintf(stderr, "partmgr: FAT32 has allocated data past the "
			"restored end; refusing\n");
		return 1;
	}
	if ((new_clusters + 2) * 4 > (uint64_t)f.fatsz * f.bps) {
		fprintf(stderr, "partmgr: the FAT32 table is too small to "
			"address the restored volume; refusing\n");
		return 1;
	}
	new_free = fat_free + (new_clusters - f.clusters);
	next_free = first_free ? first_free : f.clusters + 2;
	if (fat_clear_tail(d, &f, f.clusters, new_clusters) < 0)
		return 1;
	if (fat_write_tot(d, &f, (uint32_t)restore_tot,
			  (uint32_t)new_free, (uint32_t)next_free) < 0)
		return 1;
	/* Grow MBR entry 1 to match the restored FAT32 volume, then drop the
	 * ext4 entry. */
	put32(d->mbr + MBR_PART + d->fat * 16 + 12, (uint32_t)restore_sectors);
	d->mbr[MBR_PART + d->fat * 16 + 5] = 0xfe;
	d->mbr[MBR_PART + d->fat * 16 + 6] = 0xff;
	d->mbr[MBR_PART + d->fat * 16 + 7] = 0xff;
	e = d->mbr + MBR_PART + d->ext4 * 16;
	memset(e, 0, 16);
	if (write_at(d->fd, 0, d->mbr, SECTOR) < 0) {
		fprintf(stderr, "partmgr: cannot write MBR: %s\n", strerror(errno));
		return 1;
	}
	if (fsync(d->fd) < 0) {
		fprintf(stderr, "partmgr: cannot sync MBR: %s\n", strerror(errno));
		return 1;
	}
	if (reread_parttable(d->fd) < 0)
		return 1;
	printf("partmgr: ext4 MBR entry cleared; FAT32 volume restored "
	       "to %llu sectors\n", (unsigned long long)restore_tot);
	return 0;
}

static void usage(void)
{
	fprintf(stderr,
		"usage: partmgr info <whole-disk>\n"
		"       partmgr check <whole-disk>\n"
		"       partmgr delete --yes <whole-disk>\n");
}

int main(int argc, char **argv)
{
	const char *cmd;
	const char *path;
	struct disk d;
	int rw = 0, rc = 2;

	if (argc < 3) {
		usage();
		return 2;
	}
	cmd = argv[1];
	if (!strcmp(cmd, "delete")) {
		if (argc != 4 || strcmp(argv[2], "--yes")) {
			usage();
			return 2;
		}
		rw = 1;
		path = argv[3];
	} else if (!strcmp(cmd, "info") || !strcmp(cmd, "check")) {
		if (argc != 3) {
			usage();
			return 2;
		}
		path = argv[2];
	} else {
		usage();
		return 2;
	}
	if (disk_open(&d, path, rw) < 0)
		return 1;
	if (!strcmp(cmd, "info"))
		rc = cmd_info(&d);
	else if (!strcmp(cmd, "check"))
		rc = cmd_check(&d);
	else
		rc = cmd_delete(&d);
	disk_close(&d);
	return rc;
}
