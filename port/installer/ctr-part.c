/*
 * ctr-part.c - make room for an ext4 partition on a 3DS SD card.
 *
 * The 3DS, Luma3DS/fastboot3DS and the card's FAT32 filesystem all expect the
 * first partition to be FAT32, so the FAT partition has to stay first.  This
 * tool shrinks that partition *in place* without moving files:
 *
 *   1. read the FAT32 BPB and the FAT, find the highest allocated cluster;
 *   2. choose a new FAT end that still contains every allocated cluster,
 *      leaving a safety margin and room for the ext4 partition;
 *   3. rewrite the FAT32 total-sector field (and its backup boot sector and
 *      FSInfo), then rewrite the MBR so partition 1 is smaller and partition 2
 *      is an ext4 partition in the freed tail.
 *
 * It never touches file data.  If a file lives past the new end (or there is
 * not enough free space left), it refuses and changes nothing.
 *
 * This is deliberately a small, self-contained C program: the installer runs
 * it from a busybox initramfs on the 3DS, where there is no Python, parted or
 * fatresize.
 *
 * A second mode, -r (recreate), replaces an existing FAT32 + ext4 layout with
 * a new ext4 size without moving any file: it virtually restores the FAT32
 * volume to the end of the card, checks that no FAT cluster is lost, then
 * writes the new FAT32 total-sector count and MBR entries.  As in the fresh
 * path, it refuses (changing nothing) if a file would be cut off or too little
 * FAT free space would remain.
 *
 * Usage:
 *   ctr-part [-n] [-r] [-e MIB] [-m MIB] <whole-disk>
 *
 *   -n        dry run: print the plan, write nothing
 *   -r        recreate the ext4 partition at a different size
 *   -e MIB    ext4 partition size in MiB (default 2048)
 *   -m MIB    free space to keep in the FAT partition (default 512)
 *
 * Exit status: 0 = ok, 1 = refused/failed, 2 = usage error.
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

#define SECTOR 512u

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

#define FAT_CHUNK_ENTRIES 65536u
#define FAT_CHUNK_BYTES (FAT_CHUNK_ENTRIES * 4u)

/* Check the three FAT32 FSInfo signatures.  A missing/invalid signature means
 * the sector is not FSInfo; patching offsets 0x1e8/0x1ec in it would corrupt
 * whatever actually lives there. */
static int valid_fsinfo(const uint8_t *sec)
{
	return le32(sec + 0x000) == 0x41615252u &&
	       le32(sec + 0x1e4) == 0x61417272u &&
	       le32(sec + 0x1fc) == 0xaa550000u;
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

/* Stream a range of FAT entries [from_cl, to_cl] (cluster numbers, so entry
 * index = cluster number) from the first FAT in bounded chunks.  Calls back
 * once per entry with the masked FAT32 value.  Avoids allocating the entire
 * FAT, which can be tens of MiB on a large card. */
static int scan_fat(int fd, uint64_t p1_start, uint32_t reserved, uint32_t bps,
		    uint64_t from_cl, uint64_t to_cl,
		    void (*fn)(void *, uint64_t, uint32_t), void *ctx)
{
	uint8_t *buf;
	uint64_t base = p1_start * SECTOR + (uint64_t)reserved * bps;
	uint64_t cl = from_cl;

	buf = malloc(FAT_CHUNK_BYTES);
	if (!buf) {
		errno = ENOMEM;
		return -1;
	}
	while (cl <= to_cl) {
		uint64_t n = to_cl - cl + 1;
		uint64_t idx;

		if (n > FAT_CHUNK_ENTRIES)
			n = FAT_CHUNK_ENTRIES;
		if (read_at(fd, base + cl * 4, buf, (size_t)(n * 4)) < 0) {
			free(buf);
			return -1;
		}
		for (idx = 0; idx < n; idx++)
			fn(ctx, cl + idx, le32(buf + idx * 4) & 0x0fffffffu);
		cl += n;
	}
	free(buf);
	return 0;
}

struct fat_scan {
	uint64_t free;
	uint64_t max_used;
	uint64_t next_free;
};

static void scan_count_free(void *ctx, uint64_t cl, uint32_t v)
{
	struct fat_scan *s = ctx;

	if (v == 0)
		s->free++;
	else if (v != 0x0ffffff7u && cl > s->max_used)
		s->max_used = cl;
}

static void scan_new_free(void *ctx, uint64_t cl, uint32_t v)
{
	struct fat_scan *s = ctx;

	if (v == 0) {
		s->free++;
		if (s->next_free == 0xffffffffu)
			s->next_free = cl;
	}
}

/* Recreating with a larger FAT exposes FAT entries past the old BPB end.
 * Clear that range in every FAT copy so stale chains cannot reappear. */
static int clear_fat_tail(int fd, uint64_t p1_start, uint32_t reserved,
			  uint32_t nfats, uint32_t fatsz, uint32_t bps,
			  uint64_t from_cl, uint64_t to_cl)
{
	uint8_t zeros[4096];
	uint64_t from = (from_cl + 2) * 4, to = (to_cl + 2) * 4;
	uint64_t fatsz_bytes = (uint64_t)fatsz * bps;
	uint32_t copy;

	if (to > fatsz_bytes)
		return -1;
	if (to <= from)
		return 0;
	memset(zeros, 0, sizeof(zeros));
	for (copy = 0; copy < nfats; copy++) {
		uint64_t base = p1_start * SECTOR +
				((uint64_t)reserved + copy * fatsz) * bps;
		uint64_t pos = from;

		while (pos < to) {
			size_t n = (size_t)(to - pos);

			if (n > sizeof(zeros))
				n = sizeof(zeros);
			if (write_at(fd, base + pos, zeros, n) < 0)
				return -1;
			pos += n;
		}
	}
	return 0;
}

/* Tell the kernel to re-read the MBR after updating it.  A failure on a block
 * device leaves stale kernel partitions, so the caller must refuse to write the
 * ext4 image until the geometry is refreshed (partprobe or reboot).  Regular
 * files (host tests) have no kernel partition table to refresh. */
static int reread_parttable(int fd)
{
#ifdef BLKRRPART
	struct stat st;

	if (fstat(fd, &st) == 0 && S_ISBLK(st.st_mode) &&
	    ioctl(fd, BLKRRPART) < 0) {
		fprintf(stderr, "ctr-part: BLKRRPART failed (%s); the kernel "
			"partition table is stale, run partprobe or reboot "
			"before writing\n", strerror(errno));
		return -1;
	}
#endif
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

static void mib(char *buf, size_t n, uint64_t sectors)
{
	snprintf(buf, n, "%.1f MiB", (double)sectors * SECTOR / (1024.0 * 1024.0));
}

static int parse_u64(const char *s, uint64_t *out)
{
	char *end;
	unsigned long long v;

	if (!s || !*s || *s == '-')
		return -1;
	errno = 0;
	v = strtoull(s, &end, 0);
	if (errno || end == s || *end)
		return -1;
	*out = (uint64_t)v;
	return 0;
}

int main(int argc, char **argv)
{
	const char *disk;
	uint8_t mbr[SECTOR], boot[SECTOR], sec[SECTOR], bsec[SECTOR];
	uint64_t disk_bytes = 0, disk_sectors;
	uint64_t p1_start, p1_new_start, p1_new_sectors, p1_new_tot;
	uint64_t ext4_sectors, ext4_mib = 2048, keep_mib = 512;
	uint64_t p2_start, p2_end, data_start, clusters, new_clusters;
	uint64_t i, max_used = 0, free_new = 0, next_free = 0xffffffffu;
	uint64_t min_free_clusters, restore_sectors, old_tot;
	uint32_t bps, spc, reserved, nfats, fatsz, tot;
	uint32_t free_old = 0;
	struct fat_scan scan;
	int fd, opt, dry = 0, recreate = 0, part = -1, npart = 0;
	int bkboot, fsinfo;
	char s1[64], s2[64], s3[64];

	while ((opt = getopt(argc, argv, "nre:m:h")) != -1) {
		switch (opt) {
		case 'n': dry = 1; break;
		case 'r': recreate = 1; break;
		case 'e':
			if (parse_u64(optarg, &ext4_mib) < 0) {
				fprintf(stderr, "ctr-part: invalid ext4 size: %s\n", optarg);
				return 2;
			}
			break;
		case 'm':
			if (parse_u64(optarg, &keep_mib) < 0) {
				fprintf(stderr, "ctr-part: invalid keep size: %s\n", optarg);
				return 2;
			}
			break;
		default:
			fprintf(stderr,
				"usage: %s [-n] [-r] [-e ext4-MiB] [-m keep-MiB] "
				"<whole-disk>\n", argv[0]);
			return 2;
		}
	}
	if (optind != argc - 1) {
		fprintf(stderr,
			"usage: %s [-n] [-r] [-e ext4-MiB] [-m keep-MiB] "
			"<whole-disk>\n", argv[0]);
		return 2;
	}
	disk = argv[optind];

	if (ext4_mib < 192 || ext4_mib > 65536 ||
	    keep_mib < 64 || keep_mib > 2097152) {
		fprintf(stderr, "ctr-part: unreasonable size (ext4 %llu MiB, keep %llu MiB)\n",
			(unsigned long long)ext4_mib, (unsigned long long)keep_mib);
		return 2;
	}

	fd = open(disk, dry ? O_RDONLY : O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "ctr-part: %s: %s\n", disk, strerror(errno));
		return 1;
	}

#ifdef BLKGETSIZE64
	if (ioctl(fd, BLKGETSIZE64, &disk_bytes) < 0)
#endif
	{
		off_t end = lseek(fd, 0, SEEK_END);
		if (end < 0) {
			fprintf(stderr, "ctr-part: cannot get size of %s: %s\n",
				disk, strerror(errno));
			return 1;
		}
		disk_bytes = (uint64_t)end;
	}
	disk_sectors = disk_bytes / SECTOR;
	if (disk_sectors < 65536) {
		fprintf(stderr, "ctr-part: %s is too small (%llu sectors)\n",
			disk, (unsigned long long)disk_sectors);
		return 1;
	}

	if (read_at(fd, 0, mbr, sizeof(mbr)) < 0) {
		fprintf(stderr, "ctr-part: cannot read MBR: %s\n", strerror(errno));
		return 1;
	}
	if (mbr[510] != 0x55 || mbr[511] != 0xaa) {
		fprintf(stderr, "ctr-part: no MBR signature on %s\n", disk);
		return 1;
	}

	/* Prefer the first FAT partition; otherwise the first non-empty one. */
	for (i = 0; i < 4; i++) {
		uint8_t *e = mbr + 446 + i * 16;
		if (e[4] == 0)
			continue;
		npart++;
		if (is_fat_type(e[4]) && part < 0)
			part = (int)i;
	}
	if (part < 0 && npart > 0) {
		for (i = 0; i < 4; i++) {
			if (mbr[446 + i * 16 + 4] != 0) {
				part = (int)i;
				break;
			}
		}
	}
	if (part < 0 || npart == 0) {
		fprintf(stderr, "ctr-part: no partition table entry on %s\n", disk);
		return 1;
	}
	if (npart > 1) {
		/* A previous run may already have produced FAT + Linux. */
		int fat = -1, lin = -1;
		for (i = 0; i < 4; i++) {
			uint8_t t = mbr[446 + i * 16 + 4];
			if (t == 0)
				continue;
			if (is_fat_type(t))
				fat = (int)i;
			else if (t == 0x83)
				lin = (int)i;
		}
		if (npart == 2 && fat >= 0 && lin >= 0 && lin == fat + 1) {
			if (!recreate) {
				printf("ctr-part: %s already has a FAT32 partition "
					"and an ext4 partition; nothing to do\n", disk);
				return 0;
			}
			/* Recreate: work on the FAT slot, replacing entry + 1. */
			part = fat;
		} else {
			fprintf(stderr, "ctr-part: %s has %d partitions; this tool "
				"expects a single FAT32 partition (or "
				"already-installed FAT+ext4)\n", disk, npart);
			return 1;
		}
	}

	/* The new ext4 entry goes in slot `part + 1`, so a FAT in slot 3 would
	 * overwrite the 0x55aa MBR signature at offset 510.  Keep FAT in slot 1
	 * or 2 (the 3DS expects FAT first anyway). */
	if (part >= 2) {
		fprintf(stderr, "ctr-part: FAT32 partition is in MBR slot %d; "
			"refusing to write an ext4 entry past slot 3\n", part + 1);
		return 1;
	}

	p1_start = le32(mbr + 446 + part * 16 + 8);
	if (read_at(fd, p1_start * SECTOR, boot, sizeof(boot)) < 0) {
		fprintf(stderr, "ctr-part: cannot read FAT boot sector: %s\n",
			strerror(errno));
		return 1;
	}
	if (boot[510] != 0x55 || boot[511] != 0xaa) {
		fprintf(stderr, "ctr-part: partition %d has no FAT boot signature\n",
			part + 1);
		return 1;
	}

	bps = le16(boot + 0x0b);
	spc = boot[0x0d];
	reserved = le16(boot + 0x0e);
	nfats = boot[0x10];
	fatsz = le32(boot + 0x24);
	old_tot = le32(boot + 0x20);
	tot = old_tot;

	if (bps < 512 || bps > 4096 || (bps & (bps - 1))) {
		fprintf(stderr, "ctr-part: unsupported sector size %u\n", bps);
		return 1;
	}
	if (spc == 0 || (spc & (spc - 1)) || spc > 128) {
		fprintf(stderr, "ctr-part: unsupported cluster size %u sectors\n", spc);
		return 1;
	}
	if (reserved < 1 || nfats < 1 || nfats > 4 || fatsz == 0 || tot == 0) {
		fprintf(stderr, "ctr-part: partition %d is not a FAT32 volume\n", part + 1);
		return 1;
	}
	if (memcmp(boot + 0x52, "FAT32", 5) != 0) {
		fprintf(stderr, "ctr-part: partition %d is not FAT32 "
			"(this tool only shrinks FAT32)\n", part + 1);
		return 1;
	}
	if (recreate) {
		/* Recreate starts from a FAT32 volume restored to the end of
		 * the card; clusters past the old end are unused and free. */
		restore_sectors = align_down(disk_sectors, 2048);
		if (restore_sectors <= p1_start) {
			fprintf(stderr, "ctr-part: no room to restore FAT32\n");
			return 1;
		}
		restore_sectors -= p1_start;
		tot = (uint32_t)((restore_sectors * SECTOR) / bps);
		if ((uint64_t)tot * bps / SECTOR != restore_sectors ||
		    tot < old_tot) {
			fprintf(stderr, "ctr-part: FAT32 restore is out of range\n");
			return 1;
		}
	}

	data_start = (uint64_t)reserved + (uint64_t)nfats * fatsz;
	if (old_tot <= data_start) {
		fprintf(stderr, "ctr-part: FAT has no data area\n");
		return 1;
	}
	clusters = (old_tot - data_start) / spc;
	if (clusters < 1024) {
		fprintf(stderr, "ctr-part: FAT has only %llu clusters\n",
			(unsigned long long)clusters);
		return 1;
	}

	/* Scan the first FAT in bounded chunks; a full-FAT allocation OOMs on a
	 * 128 MiB Old 3DS with a 128 GB card. */
	scan.free = 0;
	scan.max_used = 0;
	scan.next_free = 0xffffffffu;
	if (scan_fat(fd, p1_start, reserved, bps, 2, clusters + 1,
		     scan_count_free, &scan) < 0) {
		fprintf(stderr, "ctr-part: cannot read FAT: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	free_old = (uint32_t)scan.free;
	max_used = scan.max_used;
	if (max_used == 0) {
		fprintf(stderr, "ctr-part: FAT has no allocated clusters; refusing\n");
		close(fd);
		return 1;
	}


	ext4_sectors = ext4_mib * (1024ULL * 1024ULL / SECTOR);
	/* Keep both partition boundaries on 1 MiB (2048-sector) boundaries. */
	p2_end = align_down(disk_sectors, 2048);
	if (p2_end <= ext4_sectors + p1_start + 2048) {
		fprintf(stderr, "ctr-part: card too small for a %llu MiB ext4 "
			"partition\n", (unsigned long long)ext4_mib);
		close(fd);
		return 1;
	}
	p2_start = align_down(p2_end - ext4_sectors, 2048);
	p1_new_start = p1_start;
	p1_new_sectors = p2_start - p1_new_start;
	p1_new_tot = (p1_new_sectors * SECTOR) / bps;
	if (p1_new_tot > tot) {
		fprintf(stderr, "ctr-part: new FAT would be larger than the "
			"available card space\n");
		close(fd);
		return 1;
	}
	if (p1_new_tot <= data_start) {
		fprintf(stderr, "ctr-part: no room left for FAT metadata\n");
		close(fd);
		return 1;
	}
	new_clusters = (p1_new_tot - data_start) / spc;
	/* FAT32 needs at least 65525 clusters; below that the volume is really a
	 * FAT12/16 and some FAT drivers (including the 3DS') refuse it. */
	if (new_clusters < 65525) {
		fprintf(stderr,
			"ctr-part: refusing to shrink: the new FAT would have only "
			"%llu clusters (FAT32 needs at least 65525).  Use a smaller "
			"ext4 partition or a larger card.\n",
			(unsigned long long)new_clusters);
		close(fd);
		return 1;
	}
	if (max_used > new_clusters + 1) {
		fprintf(stderr,
			"ctr-part: refusing to shrink: highest allocated cluster %llu "
			"is past the new end (%llu clusters).  Defragment the card "
			"(copy everything off, format, copy back) and retry.\n",
			(unsigned long long)max_used,
			(unsigned long long)new_clusters);
		close(fd);
		return 1;
	}
	/* Pass 2: scan 2 .. min(clusters, new_clusters) + 1 for free_new and
	 * next_free; in recreate mode any clusters past the old FAT end are free. */
	scan.free = 0;
	scan.next_free = 0xffffffffu;
	if (scan_fat(fd, p1_start, reserved, bps, 2,
		     (new_clusters < clusters ? new_clusters : clusters) + 1,
		     scan_new_free, &scan) < 0) {
		fprintf(stderr, "ctr-part: cannot read FAT: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	free_new = scan.free;
	next_free = scan.next_free;
	if (new_clusters > clusters) {
		free_new += new_clusters - clusters;
		if (next_free == 0xffffffffu)
			next_free = clusters + 2;
	}
	if (recreate && new_clusters > clusters &&
	    (new_clusters + 2) * 4 > (uint64_t)fatsz * bps) {
		fprintf(stderr, "ctr-part: the FAT32 table is too small to "
			"address the restored volume; refusing to recreate\n");
		close(fd);
		return 1;
	}
	min_free_clusters = (keep_mib * 1024ULL * 1024ULL) /
			    ((uint64_t)spc * bps);
	if (free_new < min_free_clusters) {
		fprintf(stderr,
			"ctr-part: refusing to shrink: only %.1f MiB would be free "
			"in the new FAT (want at least %llu MiB).  Delete files or "
			"use a larger FAT.\n",
			(double)free_new * spc * bps / (1024.0 * 1024.0),
			(unsigned long long)keep_mib);
		close(fd);
		return 1;
	}

	mib(s1, sizeof(s1), p1_new_sectors);
	mib(s2, sizeof(s2), ext4_sectors);
	mib(s3, sizeof(s3), (uint64_t)free_old * spc * bps / SECTOR);
	printf("ctr-part: %s%s\n", disk, recreate ? " (recreate)" : "");
	printf("  card:        %.1f MiB (%llu sectors)\n",
	       (double)disk_sectors * SECTOR / (1024.0 * 1024.0),
	       (unsigned long long)disk_sectors);
	printf("  FAT32:       partition %d, LBA %llu, %s (was %.1f MiB)\n",
	       part + 1, (unsigned long long)p1_new_start, s1,
	       (double)old_tot * bps / (1024.0 * 1024.0));
	printf("  FAT clusters: %llu total, highest allocated %llu, %llu free\n",
	       (unsigned long long)clusters, (unsigned long long)max_used,
	       (unsigned long long)free_old);
	printf("  new FAT:     %llu clusters, %llu free (%llu MiB free)\n",
	       (unsigned long long)new_clusters, (unsigned long long)free_new,
	       (unsigned long long)(free_new * spc * bps / (1024 * 1024)));
	printf("  ext4:        partition %d, LBA %llu, %s\n",
	       part + 2, (unsigned long long)p2_start, s2);
	printf("  free after ext4: %.1f MiB\n",
	       (double)(p2_end - p2_start - ext4_sectors) * SECTOR /
	       (1024.0 * 1024.0));

	if (dry) {
		printf("ctr-part: dry run, nothing written\n");
		close(fd);
		return 0;
	}

	/* 1. Shrink (or recreate) the FAT volume.  The FAT tables stay where they
	 *    are; only the newly exposed tail (on recreate) and the volume's total
	 *    sector count / free-space hints change. */
	if (recreate && clear_fat_tail(fd, p1_start, reserved, nfats, fatsz, bps,
				       clusters, new_clusters) < 0) {
		fprintf(stderr, "ctr-part: cannot clear FAT tail: %s\n",
			strerror(errno));
		close(fd);
		return 1;
	}
	put32(boot + 0x20, (uint32_t)p1_new_tot);
	if (write_at(fd, p1_start * SECTOR, boot, sizeof(boot)) < 0) {
		fprintf(stderr, "ctr-part: cannot write FAT boot sector: %s\n",
			strerror(errno));
		close(fd);
		return 1;
	}
	bkboot = le16(boot + 0x32);
	if (bkboot > 0 && (uint32_t)bkboot < reserved) {
		if (write_at(fd, p1_start * SECTOR + (uint64_t)bkboot * bps,
			     boot, sizeof(boot)) < 0) {
			fprintf(stderr, "ctr-part: cannot write FAT backup boot "
				"sector: %s\n", strerror(errno));
			close(fd);
			return 1;
		}
	}
	fsinfo = le16(boot + 0x30);
	if (fsinfo != 0 && fsinfo != 0xffff && (uint32_t)fsinfo < reserved) {
		uint64_t fsinfo_off = p1_start * SECTOR + (uint64_t)fsinfo * bps;

		if (read_at(fd, fsinfo_off, sec, sizeof(sec)) < 0) {
			fprintf(stderr, "ctr-part: cannot read FAT FSInfo: %s\n",
				strerror(errno));
			close(fd);
			return 1;
		}
		if (!valid_fsinfo(sec)) {
			fprintf(stderr, "ctr-part: invalid primary FSInfo "
				"signatures; leaving FSInfo unchanged\n");
		} else {
			put32(sec + 0x1e8, (uint32_t)free_new);
			put32(sec + 0x1ec, (uint32_t)next_free);
			if (write_at(fd, fsinfo_off, sec, sizeof(sec)) < 0) {
				fprintf(stderr, "ctr-part: cannot write FAT FSInfo: %s\n",
					strerror(errno));
				close(fd);
				return 1;
			}
		}
		if (bkboot > 0 && (uint32_t)bkboot + 1 < reserved) {
			uint64_t bk_off = p1_start * SECTOR +
					  ((uint64_t)bkboot + 1) * bps;

			if (read_at(fd, bk_off, bsec, sizeof(bsec)) < 0 ||
			    !valid_fsinfo(bsec)) {
				fprintf(stderr, "ctr-part: invalid or unreadable "
					"backup FSInfo; leaving it unchanged\n");
			} else {
				put32(bsec + 0x1e8, (uint32_t)free_new);
				put32(bsec + 0x1ec, (uint32_t)next_free);
				if (write_at(fd, bk_off, bsec, sizeof(bsec)) < 0) {
					fprintf(stderr, "ctr-part: cannot write FAT "
						"backup FSInfo: %s\n", strerror(errno));
					close(fd);
					return 1;
				}
			}
		}
	}

	/* 2. Rewrite the MBR: shrink entry `part`, add ext4 after it. */
	{
		uint8_t *e1 = mbr + 446 + part * 16;
		uint8_t *e2 = mbr + 446 + (part + 1) * 16;
		memset(e2, 0, 16);
		put32(e1 + 8, (uint32_t)p1_new_start);
		put32(e1 + 12, (uint32_t)p1_new_sectors);
		e1[5] = 0xfe; e1[6] = 0xff; e1[7] = 0xff;	/* end: LBA */
		e2[0] = 0x00;					/* not bootable */
		e2[1] = 0xfe; e2[2] = 0xff; e2[3] = 0xff;	/* start: LBA */
		e2[4] = 0x83;					/* Linux */
		e2[5] = 0xfe; e2[6] = 0xff; e2[7] = 0xff;	/* end: LBA */
		put32(e2 + 8, (uint32_t)p2_start);
		put32(e2 + 12, (uint32_t)ext4_sectors);
		/* Clear any entries after the new ext4 partition. */
		for (i = (uint64_t)part + 2; i < 4; i++)
			memset(mbr + 446 + i * 16, 0, 16);
	}
	if (write_at(fd, 0, mbr, sizeof(mbr)) < 0) {
		fprintf(stderr, "ctr-part: cannot write MBR: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	if (fsync(fd) < 0) {
		fprintf(stderr, "ctr-part: cannot sync disk: %s\n", strerror(errno));
		close(fd);
		return 1;
	}

	if (reread_parttable(fd) < 0) {
		close(fd);
		return 1;
	}
	printf("ctr-part: done; partition table updated\n");
	close(fd);
	return 0;
}
