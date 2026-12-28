#!/usr/bin/env python3
"""Installer partition shrinker: run the real ctr-part on a synthetic FAT32 disk.

ctr-part is the only code that repartitions the SD card in place, so it is the
most dangerous part of the installer.  This builds it for the host, creates a
288 MiB disk image with a FAT32 partition and a file on it, and then checks a
dry run, a refusal (which must leave the image byte-for-byte unchanged), the
real shrink (MBR entries, FAT32 total-sector field, fsck.fat, file content),
and idempotence.
"""
import hashlib
import os
import shutil
import struct
import tempfile
from t3ds import *

if not have("gcc"):
    skip("no host gcc for ctr-part")
for tool in ("mkfs.vfat", "fsck.vfat", "mcopy", "mtype"):
    if not have(tool):
        skip(f"missing {tool} (dosfstools/mtools)")

SECTOR = 512
P1_START = 2048
P1_SECTORS = 195584          # just over the ~95 MiB the 288 MiB disk leaves
DISK_SECTORS = 288 * 2048
NEW_P1 = 194560              # 288 MiB - 192 MiB ext4, both boundaries aligned
NEW_P2 = 196608
EXT4_SECTORS = 192 * 2048


def read_at(fd, off, n):
    os.lseek(fd, off, os.SEEK_SET)
    out = bytearray()
    while len(out) < n:
        chunk = os.read(fd, n - len(out))
        if not chunk:
            break
        out += chunk
    return bytes(out)


def write_at(fd, off, data):
    os.lseek(fd, off, os.SEEK_SET)
    os.write(fd, data)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    exe = td / "ctr-part"
    r = run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-o", str(exe),
             str(PORT / "installer/ctr-part.c")])
    check(r.returncode == 0, "ctr-part.c does not build: " + r.stderr[:400])

    if r.returncode == 0:
        part = td / "part.img"
        with open(part, "wb") as f:
            f.truncate(P1_SECTORS * SECTOR)
        r = run(["mkfs.vfat", "-F", "32", "-S", "512", "-s", "1",
                 "-n", "TEST", str(part)])
        check(r.returncode == 0, "mkfs.vfat failed: " + r.stderr[:200])
        payload = "hello cyano3ds\n"
        (td / "hello.txt").write_text(payload)
        r = run(["mcopy", "-i", str(part), str(td / "hello.txt"), "::/hello.txt"])
        check(r.returncode == 0, "mcopy failed: " + r.stderr[:200])

        disk = td / "disk.img"
        with open(disk, "wb") as f:
            f.truncate(DISK_SECTORS * SECTOR)
            mbr = bytearray(512)
            e = 446
            mbr[e + 4] = 0x0c              # FAT32 LBA
            mbr[e + 5:e + 8] = b"\xfe\xff\xff"
            mbr[e + 8:e + 12] = struct.pack("<I", P1_START)
            mbr[e + 12:e + 16] = struct.pack("<I", P1_SECTORS)
            mbr[510:512] = b"\x55\xaa"
            f.seek(0)
            f.write(mbr)
            f.seek(P1_START * SECTOR)
            with open(part, "rb") as pf:
                shutil.copyfileobj(pf, f, 1 << 20)

        # Dry run: success, image unchanged.
        before = sha256(disk)
        r = run([str(exe), "-n", "-e", "192", "-m", "64", str(disk)])
        check(r.returncode == 0, f"dry run failed: {r.stdout}{r.stderr}")
        check(sha256(disk) == before, "dry run modified the disk image")

        # Refusal: 280 MiB leaves fewer than 65525 FAT32 clusters, and nothing
        # may be written.
        r = run([str(exe), "-e", "280", "-m", "64", str(disk)])
        check(r.returncode != 0, "ctr-part accepted an impossible size")
        check("65525" in r.stderr or "refusing" in r.stderr.lower(),
              "refusal does not explain the FAT32 cluster limit: " + r.stderr)
        check(sha256(disk) == before, "refused run modified the disk image")

        # Real shrink.
        r = run([str(exe), "-e", "192", "-m", "64", str(disk)])
        check(r.returncode == 0, f"shrink failed: {r.stdout}{r.stderr}")
        with open(disk, "rb") as f:
            mbr = f.read(512)
        p1, p2 = mbr[446:462], mbr[462:478]
        check(p1[4] == 0x0c, f"partition 1 type is {p1[4]:#x}, want 0x0c")
        check(struct.unpack_from("<I", p1, 8)[0] == P1_START,
              "partition 1 start LBA changed")
        check(struct.unpack_from("<I", p1, 12)[0] == NEW_P1,
              f"partition 1 size is {struct.unpack_from('<I', p1, 12)[0]}, want {NEW_P1}")
        check(p2[4] == 0x83, f"partition 2 type is {p2[4]:#x}, want 0x83")
        check(struct.unpack_from("<I", p2, 8)[0] == NEW_P2,
              f"partition 2 start LBA is {struct.unpack_from('<I', p2, 8)[0]}, want {NEW_P2}")
        check(struct.unpack_from("<I", p2, 12)[0] == EXT4_SECTORS,
              "partition 2 size does not match the requested ext4 size")
        check(all(b == 0 for b in mbr[478:510]),
              "unrelated partition entries were not cleared")

        newp1 = td / "newp1.img"
        with open(disk, "rb") as f, open(newp1, "wb") as o:
            f.seek(P1_START * SECTOR)
            left = NEW_P1 * SECTOR
            while left:
                chunk = f.read(min(1 << 20, left))
                if not chunk:
                    break
                o.write(chunk)
                left -= len(chunk)
        check(left == 0, "the new partition is shorter than the MBR claims")
        with open(newp1, "rb") as f:
            bpb = f.read(512)
        check(bpb[0x52:0x57] == b"FAT32", "the BPB lost its FAT32 signature")
        check(struct.unpack_from("<I", bpb, 0x20)[0] == NEW_P1,
              "FAT32 total-sector field was not updated")
        r = run(["fsck.vfat", "-n", str(newp1)])
        check(r.returncode == 0, "fsck.vfat reports errors:\n" + r.stdout + r.stderr)
        r = run(["mtype", "-i", str(newp1), "::/hello.txt"])
        check(r.returncode == 0 and r.stdout == payload,
              f"file content lost after shrink: rc={r.returncode} "
              f"out={r.stdout!r} err={r.stderr!r}")

        # Idempotence: a second run must be a no-op.
        r = run([str(exe), "-e", "192", "-m", "64", str(disk)])
        check(r.returncode == 0 and "already has" in r.stdout,
              "second run is not a no-op: " + r.stdout + r.stderr)



        # Streaming FAT scan: bps=4096 exercises bps-scaled FSInfo and FAT
        # offsets, and checking FSInfo against an independently recomputed
        # free/next_free count catches off-by-one or chunk-boundary errors.
        BPS = 4096
        SPC = 1
        DISK4K = 4096 * 2048        # 4 GiB sparse disk
        P1_START_4K = 2048
        OLD_EXT4_4K = 320 * 2048
        P1_4K = DISK4K - OLD_EXT4_4K - P1_START_4K  # 1792 MiB FAT32
        FAT_SZ = 966                # 966 * 4096 / 4 = 989184 entries
        RESERVED = 32               # sector 1 = FSInfo, sector 2 = backup boot,
                                    # sector 3 = backup FSInfo
        DATA_4K = RESERVED + 2 * FAT_SZ
        TOT_4K = P1_4K * SECTOR // BPS
        CLUSTERS_4K = TOT_4K - DATA_4K
        USED = 10                   # cluster 2 + 8 EOCs + 1 bad cluster (cluster 9)
        EXT4_4K = 384 * 2048
        NEW_P1_4K = DISK4K - EXT4_4K - P1_START_4K
        NEW_TOT_4K = NEW_P1_4K * SECTOR // BPS
        NEW_CLUSTERS_4K = NEW_TOT_4K - DATA_4K
        NEW_FREE = NEW_CLUSTERS_4K - USED

        disk4k = td / "disk4k.img"
        with open(disk4k, "wb") as f:
            f.truncate(DISK4K * SECTOR)
            mbr = bytearray(512)
            mbr[446 + 4] = 0x0c
            mbr[447:450] = b"\xfe\xff\xff"
            struct.pack_into("<II", mbr, 454, P1_START_4K, P1_4K)
            mbr[510:512] = b"\x55\xaa"
            write_at(f.fileno(), 0, mbr)

            boot = bytearray(512)
            boot[0x0b:0x0d] = struct.pack("<H", BPS)
            boot[0x0d] = 1
            boot[0x0e:0x10] = struct.pack("<H", RESERVED)
            boot[0x10] = 2
            boot[0x20:0x24] = struct.pack("<I", TOT_4K)
            boot[0x24:0x28] = struct.pack("<I", FAT_SZ)
            boot[0x30:0x32] = struct.pack("<H", 1)   # FSInfo at reserved 1
            boot[0x32:0x34] = struct.pack("<H", 2)   # backup boot at reserved 2
            boot[510:512] = b"\x55\xaa"
            boot[0x52:0x57] = b"FAT32"
            p1off = P1_START_4K * SECTOR
            for r in (0, 2):
                write_at(f.fileno(), p1off + r * BPS, boot)

            fsinfo = bytearray(512)
            struct.pack_into("<I", fsinfo, 0x000, 0x41615252)
            struct.pack_into("<II", fsinfo, 0x1e4, 0x61417272, 0xffffffff)
            struct.pack_into("<I", fsinfo, 0x1fc, 0xaa550000)
            for r in (1, 3):
                write_at(f.fileno(), p1off + r * BPS, fsinfo)

            fat = bytearray(FAT_SZ * BPS)
            struct.pack_into("<I", fat, 0, 0x0ffffff8)
            struct.pack_into("<I", fat, 4, 0x0ffffff8)
            struct.pack_into("<I", fat, 8, 0x0fffffff)  # cluster 2 allocated
            # Scatter a few allocations (including bad and EOC markers), so
            # free_new / next_free / max_used are non-trivial.
            for cl in (3, 5, 8, 13, 21, 100, 300, 1000):
                struct.pack_into("<I", fat, (cl + 2) * 4, 0x0fffffff)
            struct.pack_into("<I", fat, 9 * 4, 0x0ffffff7)  # bad cluster (not free, not max_used)
            for copy in range(2):
                write_at(f.fileno(), p1off + (RESERVED + copy * FAT_SZ) * BPS, fat)

        r = run([str(exe), "-e", "384", "-m", "64", str(disk4k)])
        check(r.returncode == 0, f"bps=4096 shrink failed: {r.stdout}{r.stderr}")
        for want in (f"highest allocated 1002, {CLUSTERS_4K - USED} free",
                     f"{NEW_CLUSTERS_4K} clusters, {NEW_FREE} free"):
            check(want in r.stdout,
                  f"streaming FAT scan output missing {want!r}: {r.stdout}")

        with open(disk4k, "rb") as f:
            p1off = P1_START_4K * SECTOR
            for label, off in (("primary", p1off + 1 * BPS),
                               ("backup", p1off + 3 * BPS)):
                s = read_at(f.fileno(), off, 512)
                check(struct.unpack_from("<I", s, 0x1e8)[0] == NEW_FREE,
                      f"{label} FSInfo free count is "
                      f"{struct.unpack_from('<I', s, 0x1e8)[0]}, want {NEW_FREE}")
                check(struct.unpack_from("<I", s, 0x1ec)[0] == 3,
                      f"{label} FSInfo next_free is "
                      f"{struct.unpack_from('<I', s, 0x1ec)[0]}, want 3")
            check(struct.unpack_from("<I", read_at(f.fileno(), p1off, 512), 0x20)[0]
                  == NEW_TOT_4K, "bps=4096 primary BPB total sectors not updated")
            check(struct.unpack_from("<I", read_at(f.fileno(), p1off + 2 * BPS, 512), 0x20)[0]
                  == NEW_TOT_4K, "bps=4096 backup BPB total sectors not updated")

        # Invalid primary FSInfo signatures must not be clobbered, and an
        # unreadable or signatureless backup FSInfo must NEVER be zero-filled
        # and written over with just the 0x1e8/0x1ec hints.
        badfsi = td / "badfsinfo.img"
        with open(badfsi, "wb") as f:
            f.truncate(DISK_SECTORS * SECTOR)
            mbr = bytearray(512)
            e = 446
            mbr[e + 4] = 0x0c              # FAT32 LBA
            mbr[e + 5:e + 8] = b"\xfe\xff\xff"
            mbr[e + 8:e + 12] = struct.pack("<I", P1_START)
            mbr[e + 12:e + 16] = struct.pack("<I", P1_SECTORS)
            mbr[510:512] = b"\x55\xaa"
            f.seek(0)
            f.write(mbr)
            f.seek(P1_START * SECTOR)
            with open(part, "rb") as pf:
                shutil.copyfileobj(pf, f, 1 << 20)
        with open(badfsi, "r+b") as f:
            p1off = P1_START * SECTOR
            prim = bytearray(read_at(f.fileno(), p1off + 1 * SECTOR, 512))
            struct.pack_into("<I", prim, 0x1e8, 0xdeadbeef)
            struct.pack_into("<I", prim, 0x1fc, 0)  # break trailing signature
            write_at(f.fileno(), p1off + 1 * SECTOR, prim)
            bk_off = struct.unpack_from("<H", read_at(f.fileno(), p1off, 512), 0x32)[0]
            bk = bytearray(read_at(f.fileno(), p1off + (bk_off + 1) * SECTOR, 512))
            bk[0x100:0x200] = b"\x5a" * 256        # arbitrary, signatureless
            struct.pack_into("<I", bk, 0x1e8, 0xcafebabe)
            write_at(f.fileno(), p1off + (bk_off + 1) * SECTOR, bk)
        before_bad = sha256(badfsi)
        r = run([str(exe), "-e", "192", "-m", "64", str(badfsi)])
        check(r.returncode == 0, f"invalid FSInfo run failed: {r.stdout}{r.stderr}")
        with open(badfsi, "rb") as f:
            p1off = P1_START * SECTOR
            check(read_at(f.fileno(), p1off + 1 * SECTOR, 512) == bytes(prim),
                  "invalid primary FSInfo was clobbered")
            check(read_at(f.fileno(), p1off + (bk_off + 1) * SECTOR, 512) == bytes(bk),
                  "invalid backup FSInfo was zeroed or overwritten")
            check(struct.unpack_from("<I", read_at(f.fileno(), p1off + bk_off * SECTOR, 512),
                                     0x20)[0] == NEW_P1,
                  "backup boot sector was not updated")
        check("FSInfo" in r.stderr,
              "no warning about invalid FSInfo: " + r.stderr)
        check(sha256(badfsi) != before_bad,
              "invalid FSInfo run did not update the partition table")

done()
