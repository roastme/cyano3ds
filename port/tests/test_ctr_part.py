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

done()
