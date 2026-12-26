#!/usr/bin/env python3
"""Installer scripts: host-build the helpers and exercise init.sh.

The installer repartitions and writes the card from port/installer/init.sh
(busybox sh).  This compiles all four C helpers with -Wall -Wextra -Werror on
the host, checks the build-time placeholder substitution and safety ordering
(confirm and verify before ctr-part), runs the real checksum-verification
functions from init.sh against a temporary SD-card directory, and exercises
partmgr / ctr-part -r / install-menu on a synthetic FAT32 + ext4 card.
"""
import hashlib
import shutil
import struct
import tempfile
from t3ds import *

INSTALLER = PORT / "installer"

if not have("gcc"):
    skip("no host gcc for installer helpers")

have_disk_tools = all(have(t) for t in
                      ("mkfs.vfat", "fsck.vfat", "mcopy", "mtype", "mke2fs"))

with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    for name in ("ctr-part", "install-menu", "install-progress", "partmgr"):
        r = run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-o",
                 str(td / name), str(INSTALLER / (name + ".c"))])
        check(r.returncode == 0,
              f"{name}.c does not build on the host: " + r.stderr[:400])

    init = read(INSTALLER / "init.sh")
    # build-installer.sh substitutes these two tokens at build time.
    sub = (init.replace("@@EXT4_MIB@@", "512")
               .replace("@@EXT4_SIZES@@", "192 256 320 384 512 768 1024"))
    check("@@EXT4" not in sub, "init.sh still has @@EXT4 placeholders after substitution")
    check("EXT4_MIB=512" in sub, "EXT4_MIB substitution failed")
    check('EXT4_SIZES="192 256 320 384 512 768 1024"' in sub,
          "EXT4_SIZES substitution failed")
    script = td / "init"
    script.write_text(sub)
    r = run(["sh", "-n", str(script)])
    check(r.returncode == 0, "substituted installer init.sh fails sh -n: " + r.stderr)

    # Safety ordering: confirmation and verification must happen before the
    # partition table is touched.
    pos_install = init.find("--ask-install")
    pos_verify = init.find("--ask-verify")
    pos_verify_files = init.find("verify_rel installer/production-initramfs.cpio.gz")
    pos_part = init.find("/bin/ctr-part -e")
    check(min(pos_install, pos_verify, pos_verify_files, pos_part) >= 0,
          "installer init.sh lost its confirmation/verification/partition steps")
    if min(pos_install, pos_verify, pos_verify_files, pos_part) >= 0:
        check(pos_install < pos_part, "install confirmation is not before ctr-part")
        check(pos_verify < pos_part, "checksum prompt is not before ctr-part")
        check(pos_verify_files < pos_part, "checksum verification is not before ctr-part")

    # build-installer.sh must read the system image from the chosen out-dir.
    bi = read(SCRIPTS / "build-installer.sh")
    check('SYSTEM_IMG="$OUT/android/system.img"' in bi,
          "build-installer.sh ignores $OUT for the CM7 system image")
    check('SYSTEM_IMG="$OUT/cm6/android/system.img"' in bi,
          "build-installer.sh ignores $OUT for the CM6 system image")

    # Run the real checksum functions from init.sh against a temp card root.
    start = init.index("SUMS=/mnt/sd/installer/SHA256SUMS")
    end = init.index("# The kernel starts this script as PID 1")
    block = init[start:end].replace("/mnt/sd", str(td / "sd"))

    sd = td / "sd"
    (sd / "installer").mkdir(parents=True)
    good = sd / "installer/production-initramfs.cpio.gz"
    good.write_bytes(b"good image\n")
    goodsum = hashlib.sha256(good.read_bytes()).hexdigest()
    bad = sd / "bad.bin"
    bad.write_bytes(b"tampered\n")
    (sd / "extra.txt").write_bytes(b"not listed\n")
    (sd / "installer/SHA256SUMS").write_text(
        f"{goodsum}  installer/production-initramfs.cpio.gz\n"
        f"{'0' * 64}  bad.bin\n")
    two_mib = sd / "two.bin"
    with open(two_mib, "wb") as f:
        f.truncate(2 * 1024 * 1024)
    one_kib = sd / "one.bin"
    one_kib.write_bytes(b"x" * 1024)

    shell = ["busybox", "sh"] if have("busybox") else ["sh"]

    def harness(commands, name="h.sh"):
        path = td / name
        path.write_text("#!/bin/sh\n"
                        'die() { echo "DIE: $*" >&2; exit 99; }\n'
                        'say() { echo "say: $*"; }\n'
                        + block + "\n" + commands)
        return run(shell + [str(path)])

    r = harness(
        "verify_rel installer/production-initramfs.cpio.gz || exit 1\n"
        'echo "VERIFIED=$VERIFIED"\n'
        f'printf "H1=%s\\n" "$(hsize \'{two_mib}\')"\n'
        f'printf "H2=%s\\n" "$(hsize \'{one_kib}\')"\n',
        "good.sh")
    check(r.returncode == 0, f"verify_rel rejected a matching file: {r.stdout}{r.stderr}")
    check("VERIFIED= installer/production-initramfs.cpio.gz" in r.stdout,
          "verify_rel did not record the verified file: " + r.stdout)
    check("H1=2 MiB" in r.stdout, "hsize for a 2 MiB file is wrong: " + r.stdout)
    check("H2=1 KiB" in r.stdout, "hsize for a 1 KiB file is wrong: " + r.stdout)

    # Missing file: verify_rel returns 1 (caller decides whether optional).
    r = harness("verify_rel installer/missing.bin; echo RC=$?\n", "missing.sh")
    check("RC=1" in r.stdout, "verify_rel on a missing file should return 1: "
          + r.stdout + r.stderr)

    # File present but not listed: warns and continues.
    r = harness("verify_rel extra.txt; echo RC=$?\n", "extra.sh")
    check("RC=0" in r.stdout, "verify_rel on an unlisted file should return 0: "
          + r.stdout + r.stderr)
    check("WARNING: extra.txt is not in installer/SHA256SUMS" in r.stdout,
          "verify_rel did not warn about an unlisted file: " + r.stdout)

    # Checksum mismatch: die (rc 99 in the harness) names the file.
    r = harness("verify_rel bad.bin\n", "bad.sh")
    check(r.returncode == 99, f"checksum mismatch did not call die (rc={r.returncode})")
    check("checksum mismatch: bad.bin" in r.stderr,
          "checksum mismatch message does not name the file: " + r.stderr)

    # install-menu timeouts: only non-destructive prompts have a positive
    # default; every destructive confirmation times out to "cancel".
    menu = td / "install-menu"
    for args, want in (
        (["--ask-mode"], "install"),
        (["--ask-verify"], "verify"),
        (["--partmgr"], "exit"),
        (["--ask-install", "512"], "cancel"),
        (["--ask-refresh"], "cancel"),
        (["--ask-wipe", "512"], "cancel"),
        (["--ask-recreate", "512"], "cancel"),
        (["--ask-delete"], "cancel"),
    ):
        r = run([str(menu), "--timeout", "1"] + args)
        check(r.returncode == 0 and r.stdout.strip() == want,
              f"install-menu {' '.join(args)} timed out with {r.stdout.strip()!r}, "
              f"want {want!r}")

    if have_disk_tools:
        def sha256(path):
            h = hashlib.sha256()
            with open(path, "rb") as f:
                while True:
                    b = f.read(1 << 20)
                    if not b:
                        break
                    h.update(b)
            return h.hexdigest()

        SECTOR = 512
        P1 = 2048
        DISK_SECTORS = 512 * 2048
        FULL_P1 = DISK_SECTORS - P1

        # A factory-like card: FAT32 formatted for the whole card (as on a
        # retail 3DS SD card), so the FAT table can address a restored volume.
        fat_img = td / "fat.img"
        with open(fat_img, "wb") as f:
            f.truncate(FULL_P1 * SECTOR)
        r = run(["mkfs.vfat", "-F", "32", "-S", "512", "-s", "1",
                 "-n", "TEST", str(fat_img)])
        check(r.returncode == 0, "mkfs.vfat failed: " + r.stderr[:200])
        payload = "hello cyano3ds\n"
        (td / "hello.txt").write_text(payload)
        r = run(["mcopy", "-i", str(fat_img), str(td / "hello.txt"),
                 "::/hello.txt"])
        check(r.returncode == 0, "mcopy failed: " + r.stderr[:200])

        ext_img = td / "ext4.img"
        with open(ext_img, "wb") as f:
            f.truncate(256 * 1024 * 1024)
        r = run(["mke2fs", "-q", "-t", "ext4", "-F", "-L", "CYANO3DS",
                 "-m", "0", "-b", "4096",
                 "-O", "^orphan_file,^metadata_csum_seed,^64bit", str(ext_img)])
        check(r.returncode == 0, "mke2fs failed: " + r.stderr[:200])

        disk = td / "disk.img"
        with open(disk, "wb") as f:
            f.truncate(DISK_SECTORS * SECTOR)
            mbr = bytearray(SECTOR)
            mbr[450] = 0x0c
            mbr[451:454] = b"\xfe\xff\xff"
            struct.pack_into("<II", mbr, 454, P1, FULL_P1)
            mbr[510:512] = b"\x55\xaa"
            f.seek(0)
            f.write(mbr)
            f.seek(P1 * SECTOR)
            with open(fat_img, "rb") as pf:
                shutil.copyfileobj(pf, f, 1 << 20)

        ctr, pm = td / "ctr-part", td / "partmgr"

        def fat_check(label):
            part = td / ("fat-" + label + ".img")
            with open(disk, "rb") as d, open(part, "wb") as o:
                mbr = d.read(SECTOR)
                sz = struct.unpack_from("<I", mbr, 458)[0]
                d.seek(P1 * SECTOR)
                left = sz * SECTOR
                while left:
                    chunk = d.read(min(1 << 20, left))
                    if not chunk:
                        break
                    o.write(chunk)
                    left -= len(chunk)
                check(left == 0, f"{label}: extracted FAT is shorter than MBR")
            with open(part, "rb") as p:
                bpb = p.read(SECTOR)
            check(struct.unpack_from("<I", bpb, 0x20)[0] == sz,
                  f"{label}: BPB total sectors disagrees with MBR")
            r = run(["fsck.vfat", "-n", str(part)])
            check(r.returncode == 0,
                  f"{label}: fsck.vfat failed: {r.stdout} {r.stderr}")
            r = run(["mtype", "-i", str(part), "::/hello.txt"])
            check(r.returncode == 0 and r.stdout == payload,
                  f"{label}: FAT file lost: rc={r.returncode} out={r.stdout!r}")

        # Fresh shrink, then place the ext4 image at the new partition 2.
        r = run([str(ctr), "-e", "256", "-m", "64", str(disk)])
        check(r.returncode == 0,
              "ctr-part fresh shrink failed: " + r.stdout + r.stderr)
        with open(disk, "rb") as f:
            mbr = f.read(SECTOR)
        p2 = struct.unpack_from("<I", mbr, 470)[0]
        with open(disk, "r+b") as f, open(ext_img, "rb") as e:
            f.seek(p2 * SECTOR)
            shutil.copyfileobj(e, f, 1 << 20)
        fat_check("initial")

        # partmgr info reports card size, MBR entries, FAT free, ext4 usage
        # and the read-only ext4 check result.
        r = run([str(pm), "info", str(disk)])
        check(r.returncode == 0, "partmgr info failed: " + r.stdout + r.stderr)
        for want in ("card:", "MBR 1: FAT32", "MBR 2: ext4", "FAT32 free:",
                     "ext4: 256.0 MiB", "ext4 check: clean"):
            check(want in r.stdout,
                  f"partmgr info is missing {want!r}: " + r.stdout)
        before = sha256(disk)
        r = run([str(pm), "check", str(disk)])
        check(r.returncode == 0 and "ext4 check: clean" in r.stdout,
              "partmgr check rejected a clean ext4: " + r.stdout + r.stderr)
        check(sha256(disk) == before, "partmgr check modified the card")

        # Corrupt the ext4 magic on a copy: check must refuse, read-only.
        bad = td / "bad.img"
        shutil.copyfile(disk, bad)
        with open(bad, "r+b") as f:
            f.seek(p2 * SECTOR + 1024 + 0x38)
            f.write(b"\x00\x00")
        r = run([str(pm), "check", str(bad)])
        check(r.returncode != 0 and "no valid ext4 superblock" in
              r.stdout + r.stderr,
              "partmgr check accepted a corrupted ext4 superblock")

        # Recreate dry run is byte-identical; real runs change the ext4 size
        # while keeping FAT32 and its files valid in both directions.
        r = run([str(ctr), "-n", "-r", "-e", "320", "-m", "64", str(disk)])
        check(r.returncode == 0 and sha256(disk) == before,
              "ctr-part -r dry run altered the card or failed")
        r = run([str(ctr), "-r", "-e", "320", "-m", "64", str(disk)])
        check(r.returncode == 0,
              "ctr-part -r to 320 MiB failed: " + r.stdout + r.stderr)
        with open(disk, "rb") as f:
            mbr = f.read(SECTOR)
        check(struct.unpack_from("<I", mbr, 474)[0] == 320 * 2048,
              "ctr-part -r did not set the requested ext4 size")
        fat_check("recreate320")
        r = run([str(ctr), "-r", "-e", "192", "-m", "64", str(disk)])
        check(r.returncode == 0,
              "ctr-part -r to 192 MiB failed: " + r.stdout + r.stderr)
        with open(disk, "rb") as f:
            mbr = f.read(SECTOR)
        check(struct.unpack_from("<I", mbr, 474)[0] == 192 * 2048,
              "ctr-part -r shrinking ext4 did not set the requested size")
        fat_check("recreate192")

        # delete needs --yes; afterwards FAT32 fills the card again and the
        # regular fresh-install path still works.
        before = sha256(disk)
        r = run([str(pm), "delete", str(disk)])
        check(r.returncode == 2 and sha256(disk) == before,
              "partmgr delete without --yes was not refused")
        r = run([str(pm), "delete", "--yes", str(disk)])
        check(r.returncode == 0,
              "partmgr delete --yes failed: " + r.stdout + r.stderr)
        with open(disk, "rb") as f:
            mbr = f.read(SECTOR)
        check(struct.unpack_from("<II", mbr, 470) == (0, 0),
              "partmgr delete left an ext4 MBR entry")
        check(struct.unpack_from("<I", mbr, 458)[0] == FULL_P1,
              "partmgr delete did not restore the FAT32 partition size")
        fat_check("delete")
        r = run([str(ctr), "-e", "256", "-m", "64", str(disk)])
        check(r.returncode == 0,
              "fresh ctr-part after delete failed: " + r.stdout + r.stderr)
        fat_check("fresh_after_delete")

done()
