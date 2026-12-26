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
import os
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

    # Non-positive / non-numeric option values must be usage errors: atoi()
    # used to eat the next option (e.g. --ask-wipe --timeout 30 -> 0 MiB).
    for args in (
        ["--ask-wipe", "--timeout", "1"],
        ["--ask-recreate", "--timeout", "1"],
        ["--ask-install", "--timeout", "1"],
        ["--ask-wipe", "0", "--timeout", "1"],
        ["--ask-recreate", "-512", "--timeout", "1"],
        ["--ask-install", "abc"],
        ["--ask-wipe"],
        ["--ask-recreate"],
        ["--ask-install"],
        ["--timeout", "0", "--ask-mode"],
        ["--timeout", "abc", "--ask-mode"],
        ["--timeout"],
        ["--default", "0", "256"],
        ["--default", "abc", "256"],
        ["--ask-mode", "--bogus"],
    ):
        r = run([str(menu), "--timeout", "1"] + args if "--timeout" not in args
                else [str(menu)] + args)
        check(r.returncode == 2 and "usage:" in r.stderr,
              f"install-menu {' '.join(args)} was not rejected: "
              f"rc={r.returncode} out={r.stdout!r} err={r.stderr[:120]!r}")

    # BLKRRPART failure on a block device must be fatal in both C helpers.
    for name in ("partmgr.c", "ctr-part.c"):
        src = read(INSTALLER / name)
        check("warning: BLKRRPART failed" not in src and
              "reread_parttable(" in src,
              f"{name} still treats BLKRRPART failure as a warning")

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

        def bpb_fields(path, p1_start):
            with open(path, "rb") as f:
                f.seek(p1_start * SECTOR)
                b = f.read(SECTOR)
            return dict(bps=struct.unpack_from("<H", b, 0x0b)[0],
                        spc=b[0x0d],
                        reserved=struct.unpack_from("<H", b, 0x0e)[0],
                        nfats=b[0x10],
                        fatsz=struct.unpack_from("<I", b, 0x24)[0],
                        tot=struct.unpack_from("<I", b, 0x20)[0])

        def negative(label, cmd, expect):
            before = sha256(disk)
            r = run(cmd)
            check(r.returncode != 0,
                  f"{label}: refused run unexpectedly succeeded: {r.stdout} {r.stderr}")
            check(expect in r.stderr or expect in r.stdout,
                  f"{label}: refusal did not explain '{expect}': {r.stdout} {r.stderr}")
            check(sha256(disk) == before, f"{label}: refused run modified the card")

        # Known-good FAT32 + 192 MiB ext4 layout for partmgr delete tests.
        layout = td / "layout.img"
        shutil.copyfile(disk, layout)
        bpb = bpb_fields(layout, P1)
        fat_off = P1 * SECTOR + bpb["reserved"] * bpb["bps"]
        data_start = bpb["reserved"] + bpb["nfats"] * bpb["fatsz"]
        p1_new_sectors = (DISK_SECTORS - 256 * 2048) - P1
        new_clusters = ((p1_new_sectors * SECTOR // bpb["bps"]) - data_start) // bpb["spc"]
        small_fatsz = 4096
        small_data = bpb["reserved"] + bpb["nfats"] * small_fatsz
        small_tot = small_data + (small_fatsz * bpb["bps"] // 4 - 102) * bpb["spc"]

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
        fresh = td / "fresh.img"
        shutil.copyfile(disk, fresh)
        r = run([str(ctr), "-e", "256", "-m", "64", str(disk)])
        check(r.returncode == 0,
              "fresh ctr-part after delete failed: " + r.stdout + r.stderr)
        fat_check("fresh_after_delete")

        # Negative paths for the fresh shrink: an allocated cluster beyond the
        # new FAT end, and too little free space in the shrunk FAT.  Both must
        # refuse with a byte-identical card.
        shutil.copyfile(fresh, disk)
        with open(disk, "r+b") as f:
            f.seek(fat_off + (new_clusters + 10 + 2) * 4)
            f.write(struct.pack("<I", 0x0fffffff))
        negative("max_used in cut-off region",
                 [str(ctr), "-e", "256", "-m", "64", str(disk)],
                 "highest allocated cluster")

        shutil.copyfile(fresh, disk)
        with open(disk, "r+b") as f:
            f.seek(fat_off + 2 * 4)
            f.write(struct.pack("<I", 0x0fffffff) * (new_clusters - 101))
        negative("free_new low",
                 [str(ctr), "-e", "256", "-m", "64", str(disk)],
                 "would be free")

        # A FAT table too small to address the restored volume: ctr-part -r
        # must refuse to recreate, again without writing a single byte.
        shutil.copyfile(fresh, disk)
        with open(disk, "r+b") as f:
            f.seek(P1 * SECTOR + 0x20)
            f.write(struct.pack("<I", small_tot))
            f.seek(P1 * SECTOR + 0x24)
            f.write(struct.pack("<I", small_fatsz))
        negative("FAT table too small (recreate)",
                 [str(ctr), "-r", "-e", "192", "-m", "64", str(disk)],
                 "FAT32 table is too small")

        # partmgr delete restore range checks: all must refuse and leave the
        # card byte-identical.
        shutil.copyfile(layout, disk)
        with open(disk, "r+b") as f:
            f.seek(474)
            f.write(struct.pack("<I", 0xffffffff))
        negative("partmgr delete ext4 past end of card",
                 [str(pm), "delete", "--yes", str(disk)],
                 "card geometry is out of range")

        shutil.copyfile(layout, disk)
        with open(disk, "r+b") as f:
            f.seek(P1 * SECTOR + 0x20)
            f.write(struct.pack("<I", FULL_P1 + 65536))
        negative("partmgr delete FAT past restored end",
                 [str(pm), "delete", "--yes", str(disk)],
                 "allocated data past the restored end")

        shutil.copyfile(layout, disk)
        with open(disk, "r+b") as f:
            f.seek(498)
            f.write(b"\x83")
        negative("partmgr delete unexpected MBR layout",
                 [str(pm), "delete", "--yes", str(disk)],
                 "expected FAT32 + ext4 only")

        shutil.copyfile(layout, disk)
        with open(disk, "r+b") as f:
            f.seek(P1 * SECTOR + 0x20)
            f.write(struct.pack("<I", small_tot))
            f.seek(P1 * SECTOR + 0x24)
            f.write(struct.pack("<I", small_fatsz))
        negative("partmgr delete FAT table too small",
                 [str(pm), "delete", "--yes", str(disk)],
                 "FAT32 table is too small")

    # -----------------------------------------------------------------------
    # Shell harness for init.sh's partition-manager helpers: exercises mount
    # cleanup, repartition ordering, forced partprobe and MBR-vs-/sys checks
    # without needing a block device or root.
    # -----------------------------------------------------------------------
    start = init.index("SUMS=/mnt/sd/installer/SHA256SUMS")
    end = init.index("# The kernel starts this script as PID 1")
    pm_block = init[start:end]
    for old, new in (
        ("/bin/partmgr", "$PM_BIN"),
        ("/bin/ctr-part", "$CTR_BIN"),
        ("/bin/install-menu", "$MENU_BIN"),
        ("/bin/install-progress", "$PROG_BIN"),
        ("/sys/class/block", "$SYS_BLOCK"),
        ("/proc/mounts", "$PROCMOUNTS"),
        ("/mnt/sd", "$SD"),
        ("/mnt/", "$MNT/"),
        ('[ ! -b "$PART2" ]', '! is_block "$PART2"'),
        ('[ -b "$PART2" ]', 'is_block "$PART2"'),
    ):
        pm_block = pm_block.replace(old, new)

    pmroot = td / "pm"
    pmsd = pmroot / "sd"
    pmmnt = pmroot / "mnt"
    pmsys = pmroot / "sys"
    for d in (pmsd / "installer", pmsd / "android", pmmnt / "system/bin",
              pmsys / "vda2"):
        d.mkdir(parents=True)
    (pmmnt / "system/bin/app_process").write_bytes(b"x")
    (pmmnt / "system/bin/app_process").chmod(0o755)
    (pmsd / "android/system.img").write_bytes(b"system")
    (pmsd / "installer/SHA256SUMS").write_text("")
    for size in (192, 256, 320):
        (pmsd / f"installer/ext4-{size}.img.gz").write_bytes(b"gz")
    (pmsd / "installer/production-initramfs.cpio.gz").write_bytes(b"init")

    def write_stub(name, body):
        p = td / name
        p.write_text("#!/bin/sh\n" + body)
        p.chmod(0o755)
        return p

    prog_bin = write_stub("stub-progress",
                          'case "$1" in\n'
                          '  watch) sleep 60 ;;\n'
                          '  *) echo 0 ;;\n'
                          'esac\n')
    pm_bin = write_stub("stub-partmgr",
                        'case "$1" in\n'
                        '  info)\n'
                        '    echo "MBR 1: FAT32 LBA 2048, 511.0 MiB (type 0c)"\n'
                        '    [ "${PM_NO_EXT4:-}" = 1 ] || {\n'
                        '      echo "MBR 2: ext4 LBA ${MBR_START}, ${MBR_MIB}.0 MiB (type 83)"\n'
                        '      echo "EXT4-GEOM LBA ${MBR_START} SECTORS ${MBR_SECTORS}"\n'
                        '    }\n'
                        '    ;;\n'
                        '  delete) echo "PM-DELETE: $*" >> "$CALLLOG" ;;\n'
                        'esac\n')
    ctr_bin = write_stub("stub-ctr-part",
                         'echo "CTR-PART: $*" >> "$CALLLOG"\n'
                         'if grep -Eq " $PART2 " "$PROCMOUNTS"; then\n'
                         '  echo "CTR_UNMOUNTED=no" >> "$CALLLOG"\n'
                         'else\n'
                         '  echo "CTR_UNMOUNTED=yes" >> "$CALLLOG"\n'
                         'fi\n'
                         'exit "${CTR_RC:-0}"\n')
    menu_bin = write_stub("stub-menu",
                          'case "$1" in\n'
                          '  --default) echo "${MENU_SIZE:-256}" ;;\n'
                          '  *) echo "${MENU_ANS:-cancel}" ;;\n'
                          'esac\n')

    def pm_harness(commands, name="pm.sh", extra_env=None, mounts=""):
        path = td / name
        path.write_text("#!/bin/sh\n"
                        'die() { echo "DIE: $*" >&2; exit 99; }\n'
                        'say() { echo "say: $*"; }\n'
                        'step() { say "step: $*"; }\n'
                        'is_block() { return "${IS_BLOCK_RC:-0}"; }\n'
                        'mknod() { :; }\n'
                        'sync() { :; }\n'
                        'unmount_sd() { sync; umount "$SD"; LOG=""; }\n'
                        'mount() {\n'
                        '  echo "MOUNT: $*" >> "$CALLLOG"\n'
                        '  [ "${MOUNT_RC:-0}" = 0 ] || return "${MOUNT_RC}"\n'
                        '  _mnt=""\n'
                        '  for _a in "$@"; do _prev=$_mnt; _mnt=$_a; done\n'
                        '  echo "$_prev $_mnt rw 0 0" >> "$PROCMOUNTS"\n'
                        '  return 0\n'
                        '}\n'
                        'umount() {\n'
                        '  echo "UMOUNT: $*" >> "$CALLLOG"\n'
                        '  [ "${UMOUNT_RC:-0}" = 0 ] || return "${UMOUNT_RC}"\n'
                        '  grep -v " $1 " "$PROCMOUNTS" > "$PROCMOUNTS.tmp" || :\n'
                        '  mv "$PROCMOUNTS.tmp" "$PROCMOUNTS"\n'
                        '  return 0\n'
                        '}\n'
                        'partprobe() { echo "PARTPROBE: $*" >> "$CALLLOG"; return 0; }\n'
                        'blockdev() { echo "${BLOCKDEV_SIZE:-}"; }\n'
                        + pm_block + "\n" + commands)
        env = dict(os.environ)
        env.update(
            SD=str(pmsd), MNT=str(pmmnt), SYS_BLOCK=str(pmsys),
            PROCMOUNTS=str(pmroot / "mounts"), CALLLOG=str(pmroot / "calls.log"),
            PM_BIN=str(pm_bin), CTR_BIN=str(ctr_bin),
            MENU_BIN=str(menu_bin), PROG_BIN=str(prog_bin),
            SDDEV="/dev/vda1", WHOLE="/dev/vda", PART2="/dev/vda2",
            MBR_START="524288", MBR_SECTORS="524288", MBR_MIB="256",
            EXT4_SIZES="192 256 320", EXT4_DEFAULT="256",
        )
        if extra_env:
            env.update(extra_env)
        (pmroot / "mounts").write_text(mounts or "/dev/vda1 " + str(pmsd) + " rw 0 0\n")
        (pmroot / "calls.log").write_text("")
        return run(shell + [str(path)], env=env)

    # refresh_system unmounts /mnt/ext4, /mnt/system and /mnt/data on success
    # and on both early and late error paths.
    r = pm_harness(
        'refresh_system; echo RC=$?\n'
        'echo "MOUNTS=$(cat "$PROCMOUNTS")"\n',
        "refresh-ok.sh",
        {"SYS_START": "524288", "SYS_SIZE": "524288"},
    )
    check(r.returncode == 0 and "RC=0" in r.stdout,
          "PM harness refresh_system failed: " + r.stdout + r.stderr)
    calllog = (pmroot / "calls.log").read_text()
    check(("UMOUNT: " + str(pmmnt / "ext4")) in calllog and
          ("UMOUNT: " + str(pmmnt / "system")) in calllog and
          ("UMOUNT: " + str(pmmnt / "data")) in calllog and
          (str(pmmnt / "ext4") not in (pmroot / "mounts").read_text()),
          "refresh_system left mounts behind: " + calllog)

    (pmsd / "android/system.img").unlink()
    r = pm_harness('refresh_system; echo RC=$?\n', "refresh-err.sh")
    check(r.returncode == 99 and "system.img is missing" in r.stderr and
          (str(pmmnt / "ext4") not in (pmroot / "mounts").read_text()),
          "refresh_system error path left a mount behind: "
          + r.stdout + r.stderr + (pmroot / "calls.log").read_text())
    (pmsd / "android/system.img").write_bytes(b"system")

    (pmmnt / "system/bin/app_process").unlink()
    r = pm_harness('refresh_system; echo RC=$?\n', "refresh-late-err.sh")
    check(r.returncode == 99 and "app_process is missing" in r.stderr and
          (str(pmmnt / "ext4") not in (pmroot / "mounts").read_text()),
          "refresh_system late error path left a mount behind: " + r.stderr)
    (pmmnt / "system/bin/app_process").write_bytes(b"x")
    (pmmnt / "system/bin/app_process").chmod(0o755)

    # repartition actions must unmount /mnt/ext4 before calling ctr-part or
    # partmgr delete, and refuse if a mount cannot be cleared.
    ext4_mount = "/dev/vda2 " + str(pmmnt / "ext4") + " rw 0 0\n"
    r = pm_harness('( pm_action_recreate ) || :\n',
                   "recreate-order.sh",
                   {"MENU_ANS": "recreate", "CTR_RC": "1",
                    "SYS_START": "524288", "SYS_SIZE": "524288"},
                   mounts="/dev/vda1 " + str(pmsd) + " rw 0 0\n" + ext4_mount)
    calllog = (pmroot / "calls.log").read_text()
    check("CTR_UNMOUNTED=yes" in calllog and
          calllog.index("UMOUNT: " + str(pmmnt / "ext4")) <
          calllog.index("CTR-PART:"),
          "pm_action_recreate repartitioned with ext4 mounted: " + calllog)

    r = pm_harness('( pm_action_delete ) || :\n',
                   "delete-order.sh",
                   {"MENU_ANS": "delete"},
                   mounts="/dev/vda1 " + str(pmsd) + " rw 0 0\n" + ext4_mount)
    calllog = (pmroot / "calls.log").read_text()
    check("PM-DELETE:" in calllog and
          calllog.index("UMOUNT: " + str(pmmnt / "ext4")) <
          calllog.index("PM-DELETE:"),
          "pm_action_delete deleted while ext4 was mounted: " + calllog)

    r = pm_harness('assert_unmounted_for_repartition\n', "mounted-refuse.sh",
                   {"UMOUNT_RC": "1"},
                   mounts="/dev/vda1 " + str(pmsd) + " rw 0 0\n" + ext4_mount)
    check(r.returncode == 99 and "still mounted" in r.stderr and
          "CTR-PART:" not in (pmroot / "calls.log").read_text(),
          "assert_unmounted_for_repartition ignored a busy mount: "
          + f"rc={r.returncode} out={r.stdout!r} err={r.stderr!r} "
          + f"mounts={(pmroot / 'mounts').read_text()!r} "
          + f"calls={(pmroot / 'calls.log').read_text()!r}")

    # wait_for_part2 forces partprobe and refuses stale /sys geometry.
    (pmsys / "vda2/start").write_text("2048\n")
    (pmsys / "vda2/size").write_text("1048576\n")
    r = pm_harness('wait_for_part2; echo RC=$?\n', "stale-node.sh")
    check(r.returncode == 0 and "RC=1" in r.stdout and
          "PARTPROBE: /dev/vda" in (pmroot / "calls.log").read_text(),
          "wait_for_part2 accepted a stale partition node: "
          + r.stdout + r.stderr)
    (pmsys / "vda2/start").write_text("524288\n")
    (pmsys / "vda2/size").write_text("524288\n")
    r = pm_harness('wait_for_part2; echo RC=$?\n', "fresh-node.sh")
    check(r.returncode == 0 and "RC=0" in r.stdout,
          "wait_for_part2 rejected MBR-matching geometry: "
          + r.stdout + r.stderr)

    # pm_prep_image takes MBR start/sectors, cross-checks /sys and refuses
    # a stale partition size before selecting an image.
    (pmsys / "vda2/size").write_text("393216\n")
    r = pm_harness('pm_prep_image; echo RC=$?\n', "prep-stale.sh")
    check(r.returncode == 99 and "does not match the MBR ext4 geometry" in r.stderr,
          "pm_prep_image trusted a stale /sys size: " + r.stderr)
    (pmsys / "vda2/size").write_text("524288\n")
    r = pm_harness('pm_prep_image; echo "RC=$? MIB=$EXT4_MIB START=$EXT4_START SECTORS=$EXT4_SECTORS IMG=$IMG"\n',
                   "prep-ok.sh")
    check(r.returncode == 0 and
          "RC=0 MIB=256 START=524288 SECTORS=524288" in r.stdout and
          "ext4-256.img.gz" in r.stdout,
          "pm_prep_image did not use MBR geometry: " + r.stdout + r.stderr)
    r = pm_harness('pm_prep_image; echo RC=$?\n', "prep-none.sh",
                   {"PM_NO_EXT4": "1"})
    check(r.returncode == 99 and "no ext4 partition" in r.stderr,
          "pm_prep_image accepted a card with no ext4 in the MBR: " + r.stderr)

done()
