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
import gzip
import os
import re
import shutil
import struct
import tempfile
from t3ds import *

INSTALLER = PORT / "installer"

# Compiled C helpers live in the temp dir; ctr-part is also used outside the
# disk-tools block (ctr-part -m argument validation).
ctr = None

def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            h.update(b)
    return h.hexdigest()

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
    ctr = td / "ctr-part"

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
        check(pos_verify < pos_install, "checksum option is not before final install confirmation")
        check(pos_install < pos_part, "install confirmation is not before ctr-part")
        check(pos_verify < pos_part, "checksum prompt is not before ctr-part")
        check(pos_verify_files < pos_part, "checksum verification is not before ctr-part")
    # The CM7->CM6 downgrade warning must ask before /system or /data is
    # replaced, so declining leaves the card untouched.
    pos_downgrade = init.find("--ask-downgrade")
    pos_rm_system = init.find("rm -rf /mnt/ext4/system")
    pos_rm_data = init.find("rm -rf /mnt/ext4/data")
    check(min(pos_downgrade, pos_rm_system, pos_rm_data) >= 0,
          "installer lost the downgrade prompt or the /system//data wipe")
    if min(pos_downgrade, pos_rm_system, pos_rm_data) >= 0:
        check(pos_downgrade < pos_rm_system and pos_downgrade < pos_rm_data,
              "downgrade prompt is not before the destructive /system//data wipe")

    # build-installer.sh must read the system image from the chosen out-dir.
    bi = read(SCRIPTS / "build-installer.sh")
    check('SYSTEM_IMG="$OUT/android/system.img"' in bi,
          "build-installer.sh ignores $OUT for the CM7 system image")
    check('SYSTEM_IMG="$OUT/cm6/android/system.img"' in bi,
          "build-installer.sh ignores $OUT for the CM6 system image")

    # build-installer.sh must clean stale .idx sidecars before regenerating
    # them, otherwise a changed image can be paired with an old index.
    check(any(ln.startswith("rm -f ") and "ext4*.img.gz.idx" in ln
              for ln in bi.splitlines()),
          "build-installer.sh does not remove stale ext4*.img.gz.idx")

    # Parse the exact busybox applet list symlinked into the installer
    # initramfs, so a command used by init.sh that build-installer.sh forgot
    # to link (e.g. sed for MBR geometry) is caught before hardware.
    m = re.search(r'for a in (.*?); do\n\tln -sf busybox "\$ROOT/bin/\$a"',
                  bi, re.S)
    check(m is not None, "build-installer.sh lost its busybox applet loop")
    applets = m.group(1).replace("\\\n", " ").split() if m else []
    check(bool(applets), "build-installer.sh busybox applet list is empty")
    check("sed" in applets,
          "build-installer.sh does not symlink sed into the installer /bin")

    bb_armel = PORT.parent / "tools/busybox-armel"
    if bb_armel.is_file() and have("qemu-arm-static"):
        r = run(["qemu-arm-static", str(bb_armel), "--list"])
        check(r.returncode == 0,
              "busybox-armel --list failed: " + r.stderr[:300])
        listed = set(r.stdout.splitlines())
        missing = [a for a in applets if a not in listed]
        check(not missing, f"busybox-armel is missing applets: {missing}")

    # Restrict PATH to exactly those applets when running init.sh's helpers,
    # so any other external command fails immediately.
    core_applets = {
        "sed", "awk", "grep", "stat", "sha256sum", "tr", "cut", "head",
        "tail", "dd", "gzip", "gunzip", "cat", "sh", "[", "test", "echo",
        "sleep", "sync", "mount", "umount", "mkdir", "rm", "mv", "cp",
        "chmod", "chown", "date", "uname", "kill", "ls", "wc",
    }
    applet_bin = td / "applet_bin"
    applet_bin.mkdir()
    host_busybox = shutil.which("busybox") if have("busybox") else None
    for a in applets:
        target = host_busybox or shutil.which(a)
        if target is None:
            check(a not in core_applets,
                  f"no host binary for core applet {a!r}")
            continue
        (applet_bin / a).symlink_to(target)
    missing_core = sorted(core_applets - {p.name for p in applet_bin.iterdir()})
    check(not missing_core,
          f"core applets missing from installer /bin or host: {missing_core}")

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

    # Resolve the shell by absolute path before restricting PATH.
    shell = ([shutil.which("busybox"), "sh"] if have("busybox")
             else [shutil.which("sh")])
    applet_env = dict(os.environ)
    applet_env["PATH"] = str(applet_bin)

    def harness(commands, name="h.sh"):
        path = td / name
        path.write_text("#!/bin/sh\n"
                        'cls() { :; }\n'
                        'log_only() { [ -n "$LOG" ] && echo "say: $*" >> "$LOG" 2>/dev/null; return 0; }\n'
                        'die() { echo "DIE: $*" >&2; exit 99; }\n'
                        'say() { echo "say: $*"; [ -n "$LOG" ] && echo "say: $*" >> "$LOG" 2>/dev/null; return 0; }\n'
                        + block + "\n" + commands)
        return run(shell + [str(path)], env=applet_env)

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
        (["--ask-mode", "--update", "--info", "Card: 2048 MiB"], "install"),
        (["--ask-verify", "--info", "Target: 384 MiB"], "verify"),
        (["--partmgr"], "exit"),
        (["--partmgr", "--from-main"], "exit"),
        (["--ask-install", "512"], "cancel"),
        (["--ask-install", "512", "--skip-verify"], "cancel"),
        (["--ask-refresh"], "cancel"),
        (["--ask-wipe", "512"], "cancel"),
        (["--ask-recreate", "512"], "cancel"),
        (["--ask-delete"], "cancel"),
        (["--ask-downgrade", "10", "8"], "cancel"),
        (["--pause"], "ok"),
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
        ["--ask-downgrade"],
        ["--ask-downgrade", "10"],
        ["--ask-downgrade", "10", "abc"],
        ["--ask-downgrade", "0", "8"],
        ["--info"],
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
        ("/sys/devices/system/cpu/online", "$CPU_ONLINE"),
        ("/proc/mounts", "$PROCMOUNTS"),
        ("/tmp/chunk.", "$PM_TMP/chunk."),
        ("/tmp/repart.log", "$PM_TMP/repart.log"),
        ("/tmp/ext4-img.bad", "$PM_TMP/ext4-img.bad"),
        ("/mnt/sd", "$SD"),
        ("/mnt/", "$MNT/"),
        ('[ ! -b "$PART2" ]', '! is_block "$PART2"'),
        ('[ -b "$PART2" ]', 'is_block "$PART2"'),
        ('of="$PART2"', 'of="$PART2_FILE"'),
    ):
        pm_block = pm_block.replace(old, new)

    pmroot = td / "pm"
    pmsd = pmroot / "sd"
    pmmnt = pmroot / "mnt"
    pmsys = pmroot / "sys"
    pmtmp = pmroot / "tmp"
    for d in (pmsd / "installer", pmsd / "android", pmmnt / "system/bin",
              pmsys / "vda2", pmsd / "CYANO3DS", pmtmp):
        d.mkdir(parents=True)
    (pmsys / "vda2/dev").write_text("254:2\n")
    (pmroot / "cpu-online").write_text("0\n")
    (pmmnt / "system/bin/app_process").write_bytes(b"x")
    (pmmnt / "system/bin/app_process").chmod(0o755)
    (pmsd / "android/system.img").write_bytes(b"system")
    (pmsd / "installer/SHA256SUMS").write_text("")
    for size in (192, 256, 320):
        (pmsd / f"installer/ext4-{size}.img.gz").write_bytes(gzip.compress(b""))
    (pmsd / "installer/production-initramfs.cpio.gz").write_bytes(b"init")

    def write_stub(name, body):
        p = td / name
        p.write_text("#!/bin/sh\n" + body)
        p.chmod(0o755)
        return p

    prog_bin = write_stub("stub-progress",
                          'case "$1" in\n'
                          '  watch) exec sleep 60 ;;\n'
                          '  write) echo "PROGRESS-WRITE: $*" >> "$CALLLOG"; cat >/dev/null; echo 0 ;;\n'
                          '  *) echo 0 ;;\n'
                          'esac\n')
    pm_bin = write_stub("stub-partmgr",
                        'case "$1" in\n'
                        '  info)\n'
                        '    echo "card: 2048.0 MiB (4194304 sectors)"\n'
                        '    echo "MBR 1: FAT32 LBA 2048, 511.0 MiB (type 0c)"\n'
                        '    echo "FAT32 free: 1770.2 MiB (3625408 free clusters, highest used 100)"\n'
                        '    if [ "${PM_NO_EXT4:-}" = 1 ]; then\n'
                        '      echo "ext4: none"\n'
                        '    else\n'
                        '      echo "MBR 2: ext4 LBA ${MBR_START}, ${MBR_MIB}.0 MiB (type 83)"\n'
                        '      echo "EXT4-GEOM LBA ${MBR_START} SECTORS ${MBR_SECTORS}"\n'
                        '      echo "ext4: ${MBR_MIB}.0 MiB, 78.1 MiB used, 177.9 MiB free, label \'CYANO3DS\'"\n'
                        '      echo "ext4 check: clean"\n'
                        '    fi\n'
                        '    ;;\n'
                        '  delete) echo "PM-DELETE: $*" >> "$CALLLOG"; [ "${CTR_VERBOSE:-0}" = 1 ] && echo "PM-DELETE: $*" ;;\n'
                        'esac\n')
    ctr_bin = write_stub("stub-ctr-part",
                         'echo "CTR-PART: $*" >> "$CALLLOG"\n'
                         '[ "${CTR_VERBOSE:-0}" = 1 ] && echo "CTR-PART: $*"\n'
                         'if grep -Eq "(^| )$PART2 " "$PROCMOUNTS"; then\n'
                         '  echo "CTR_UNMOUNTED=no" >> "$CALLLOG"\n'
                         'else\n'
                         '  echo "CTR_UNMOUNTED=yes" >> "$CALLLOG"\n'
                         'fi\n'
                         'exit "${CTR_RC:-0}"\n')
    menu_bin = write_stub("stub-menu",
                          'echo "MENU: $*" >> "$CALLLOG"\n'
                          'case "$1" in\n'
                          '  --default) echo "${MENU_SIZE:-256}" ;;\n'
                          '  *) echo "${MENU_ANS:-cancel}" ;;\n'
                          'esac\n')

    def pm_harness(commands, name="pm.sh", extra_env=None, mounts=""):
        path = td / name
        path.write_text("#!/bin/sh\n"
                        'cls() { :; }\n'
                        'log_only() { [ -n "$LOG" ] && echo "say: $*" >> "$LOG" 2>/dev/null; return 0; }\n'
                        'die() { echo "DIE: $*" >&2; exit 99; }\n'
                        'say() { echo "say: $*"; [ -n "$LOG" ] && echo "say: $*" >> "$LOG" 2>/dev/null; return 0; }\n'
                        'step() { say "step: $*"; }\n'
                        'is_block() { [ "$1" = "$PART2" ] && [ "${IS_BLOCK_RC:-0}" = 0 ]; }\n'
                        'mknod() { echo "MKNOD: $*" >> "$CALLLOG"; return 1; }\n'
                        'stat() {\n'
                        '  if [ "$1" = "-c" ] && [ "$2" = "%t:%T" ] && [ "$3" = "$PART2" ]; then\n'
                        '    echo "${PART2_STAT_HEX-fe:2}"; return 0;\n'
                        '  fi\n'
                        '  command stat "$@"\n'
                        '}\n'
                        'sync() { :; }\n'
                        'mount_sd() { mount -t vfat -o rw /dev/vda1 "$SD"; }\n'
                        'unmount_sd() { sync; umount "$SD"; LOG=""; }\n'
                        'mount() {\n'
                        '  echo "MOUNT: $*" >> "$CALLLOG"\n'
                        '  [ "${MOUNT_RC:-0}" = 0 ] || return "${MOUNT_RC}"\n'
                        '  echo "MOUNT-FIRST: $1" >> "$CALLLOG"\n'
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
                        'partprobe() {\n'
                        '  echo "PARTPROBE: $*" >> "$CALLLOG"\n'
                        '  if grep -Eq "(^| )($PART2|$SDDEV|$WHOLE) " "$PROCMOUNTS"; then\n'
                        '    echo "PARTPROBE: busy" >> "$CALLLOG"\n'
                        '    return 1\n'
                        '  fi\n'
                        '  if [ "${PARTPROBE_SYNC_START:-0}" = 1 ]; then\n'
                        '    echo "$MBR_START" > "$SYS_BLOCK/vda2/start"\n'
                        '    echo "$MBR_SECTORS" > "$SYS_BLOCK/vda2/size"\n'
                        '  fi\n'
                        '  return 0\n'
                        '}\n'
                        'blockdev() { echo "${BLOCKDEV_SIZE:-}"; }\n'
                        + pm_block + "\n" + commands)
        env = dict(applet_env)
        env.update(
            PM_MODE="1",
            SD=str(pmsd), MNT=str(pmmnt), SYS_BLOCK=str(pmsys),
            PM_TMP=str(pmtmp), CPU_ONLINE=str(pmroot / "cpu-online"),
            PART2_FILE=str(pmroot / "vda2"),
            PROCMOUNTS=str(pmroot / "mounts"), CALLLOG=str(pmroot / "calls.log"),
            PROD_INIT=str(pmsd / "installer/production-initramfs.cpio.gz"),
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
        for f in pmtmp.iterdir():
            f.unlink()
        (pmsd / "CYANO3DS/partmgr.log").write_text("")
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

    # Switching to an older Android release (e.g. CM7 API 10 -> CM6 API 8)
    # must wipe /data, otherwise MediaProvider dies on the DB version
    # downgrade.  Same SDK and upgrades must keep /data intact.
    old_data = pmmnt / "ext4/data"
    old_prop = pmmnt / "ext4/system/build.prop"
    new_prop = pmmnt / "system/build.prop"

    def sdk_refresh(old_sdk, new_sdk, name, menu_ans=None):
        (old_prop.parent).mkdir(parents=True, exist_ok=True)
        (old_prop).write_text(
            "ro.build.version.release=2.3.7\n"
            + (f"ro.build.version.sdk={old_sdk}\n" if old_sdk is not None else ""))
        (new_prop).write_text(
            "ro.build.version.release=2.2\n"
            + (f"ro.build.version.sdk={new_sdk}\n" if new_sdk is not None else ""))
        (old_data).mkdir(parents=True, exist_ok=True)
        (old_data / "marker").write_text("old-data")
        extra = {"MENU_ANS": menu_ans} if menu_ans is not None else None
        r = pm_harness('refresh_system; echo RC=$?\n', name, extra_env=extra)
        kept = (old_data / "marker").is_file()
        return r, kept

    r, kept = sdk_refresh(8, 8, "refresh-sdk-same.sh")
    check(r.returncode == 0 and "RC=0" in r.stdout and kept and
          "existing /data kept" in r.stdout and
          "SDK downgrade" not in r.stdout,
          "same SDK did not keep /data: " + r.stdout + r.stderr)

    r, kept = sdk_refresh(8, 10, "refresh-sdk-upgrade.sh")
    check(r.returncode == 0 and "RC=0" in r.stdout and kept and
          "existing /data kept" in r.stdout and
          "SDK downgrade" not in r.stdout,
          "SDK upgrade did not keep /data: " + r.stdout + r.stderr)

    # A downgrade must ask the user (destructive, default/timeout cancel):
    # declining cancels with the card unchanged and /data intact.
    r, kept = sdk_refresh(10, 8, "refresh-sdk-downgrade-cancel.sh", "cancel")
    calllog = (pmroot / "calls.log").read_text()
    check(r.returncode == 0 and "RC=2" in r.stdout and kept and
          "MENU: --ask-downgrade 10 8" in calllog and
          "cancelled at the downgrade warning" in r.stdout and
          "wiping incompatible /data" not in r.stdout,
          "SDK downgrade cancel did not keep /data: "
          + r.stdout + r.stderr + calllog)
    check(str(pmmnt / "ext4") not in (pmroot / "mounts").read_text(),
          "SDK downgrade cancel left a mount behind: "
          + (pmroot / "mounts").read_text())

    r, kept = sdk_refresh(10, 8, "refresh-sdk-downgrade.sh", "downgrade")
    calllog = (pmroot / "calls.log").read_text()
    check(r.returncode == 0 and "RC=0" in r.stdout and not kept and
          "MENU: --ask-downgrade 10 8" in calllog and
          "WARNING: Android SDK downgrade (API 10 -> 8); wiping incompatible /data" in r.stdout and
          (old_data).is_dir(),
          "SDK downgrade did not wipe and recreate /data: "
          + r.stdout + r.stderr + calllog)
    check(str(pmmnt / "ext4") not in (pmroot / "mounts").read_text(),
          "SDK downgrade refresh_system left a mount behind: "
          + (pmroot / "mounts").read_text())

    # Automated installs (CYANO3DS/install-yes) accept the wipe without a
    # menu prompt, but still log the downgrade warning.
    (pmsd / "CYANO3DS/install-yes").write_text("")
    r, kept = sdk_refresh(10, 8, "refresh-sdk-downgrade-yes.sh", "cancel")
    calllog = (pmroot / "calls.log").read_text()
    (pmsd / "CYANO3DS/install-yes").unlink()
    check(r.returncode == 0 and "RC=0" in r.stdout and not kept and
          "CYANO3DS/install-yes present; accepting the /data wipe" in r.stdout and
          "MENU: --ask-downgrade" not in calllog,
          "install-yes SDK downgrade did not wipe /data: "
          + r.stdout + r.stderr + calllog)

    # A missing or non-numeric SDK in either build.prop must preserve /data.
    for old_sdk, new_sdk, name in ((None, 8, "refresh-sdk-no-old.sh"),
                                   (10, None, "refresh-sdk-no-new.sh"),
                                   ("abc", 8, "refresh-sdk-bad-old.sh"),
                                   (10, "abc", "refresh-sdk-bad-new.sh")):
        r, kept = sdk_refresh(old_sdk, new_sdk, name)
        check(r.returncode == 0 and "RC=0" in r.stdout and kept and
              "existing /data kept" in r.stdout and
              "SDK downgrade" not in r.stdout,
              f"missing/non-numeric SDK ({old_sdk} -> {new_sdk}) wiped /data: "
              + r.stdout + r.stderr)
    (old_prop).unlink()
    (new_prop).unlink()

    # repartition actions must unmount /mnt/ext4 before calling ctr-part or
    # partmgr delete, and refuse if a mount cannot be cleared.
    ext4_mount = "/dev/vda2 " + str(pmmnt / "ext4") + " rw 0 0\n"
    # Stale sysfs is synced only by partprobe once everything is unmounted.
    # wait_for_part2 must run before mount_sd so BLKRRPART is not EBUSY.
    (pmsys / "vda2/start").write_text("2048\n")
    (pmsys / "vda2/size").write_text("1048576\n")
    r = pm_harness('pm_action_recreate\n'
                   'echo "RECREATE_RC=$?"\n',
                   "recreate-order.sh",
                   {"MENU_ANS": "recreate", "CTR_RC": "0",
                    "PARTPROBE_SYNC_START": "1",
                    "CTR_VERBOSE": "1"},
                   mounts="/dev/vda1 " + str(pmsd) + " rw 0 0\n" + ext4_mount)
    calllog = (pmroot / "calls.log").read_text()
    check("CTR_UNMOUNTED=yes" in calllog and
          calllog.index("UMOUNT: " + str(pmmnt / "ext4")) <
          calllog.index("CTR-PART:"),
          "pm_action_recreate repartitioned with ext4 mounted: " + calllog)
    check("RECREATE_RC=0" in r.stdout and
          r.returncode == 0 and
          "DIE:" not in r.stderr and
          "PARTPROBE: busy" not in calllog and
          "MKNOD:" not in calllog and
          calllog.index("PARTPROBE: /dev/vda") <
          calllog.index("MOUNT-FIRST: -t"),
          "pm_action_recreate did not wait for part2 before mount_sd: "
          + r.stdout + r.stderr + calllog)
    check("CTR-PART: -r -e 256 -m 512 /dev/vda" in
          (pmsd / "CYANO3DS/partmgr.log").read_text(),
          "ctr-part output was not mirrored into CYANO3DS/partmgr.log")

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
    r = pm_harness('wait_for_part2; echo RC=$?\n', "no-ext4-geom.sh",
                   {"PM_NO_EXT4": "1"})
    check(r.returncode == 0 and "RC=1" in r.stdout and
          "wait_for_part2: no valid ext4 geometry" in r.stdout,
          "wait_for_part2 did not log a diagnostic when mbr_ext4_geom failed: "
          + r.stdout + r.stderr)

    # partprobe must detect a mounted device even at column 0 of PROCMOUNTS.
    r = pm_harness('partprobe "$WHOLE"; echo RC=$?\n', "partprobe-busy.sh",
                   mounts="/dev/vda1 " + str(pmsd) + " rw 0 0\n")
    check(r.returncode == 0 and "RC=1" in r.stdout and
          "PARTPROBE: busy" in (pmroot / "calls.log").read_text(),
          "partprobe did not report busy for a column-0 mount: "
          + r.stdout + r.stderr + (pmroot / "calls.log").read_text())

    # ctr-part must detect a mounted ext4 partition at column 0 too.
    r = pm_harness('CALLLOG="$PM_TMP/ctr-calls" sh "$CTR_BIN" -r\n',
                   "ctr-busy.sh",
                   mounts="/dev/vda2 " + str(pmmnt / "ext4") + " rw 0 0\n")
    check("CTR_UNMOUNTED=no" in (pmtmp / "ctr-calls").read_text(),
          "stub-ctr-part missed a column-0 ext4 mount: "
          + r.stdout + r.stderr + (pmtmp / "ctr-calls").read_text())

    # H4: wait_for_part2 diagnostics must be buffered into /tmp/repart.log
    # while /mnt/sd is unmounted, then flushed into CYANO3DS/partmgr.log.
    (pmsys / "vda2/start").write_text("2048\n")
    (pmsys / "vda2/size").write_text("1048576\n")
    r = pm_harness('pm_action_recreate\n', "recreate-wait-fail.sh",
                   {"MENU_ANS": "recreate", "CTR_RC": "0",
                    "CTR_VERBOSE": "1"})
    log = (pmsd / "CYANO3DS/partmgr.log").read_text()
    check(r.returncode == 99 and "failed to remount" not in r.stderr and
          "CTR-PART: -r -e 256 -m 512 /dev/vda" in log and
          "does not match the MBR ext4 geometry" in log,
          "recreate did not flush wait_for_part2 diagnostics into partmgr.log: "
          + r.stdout + r.stderr + log)
    (pmsys / "vda2/start").write_text("524288\n")
    (pmsys / "vda2/size").write_text("524288\n")

    # M4: a failed remount after repartition must die and echo the buffered
    # /tmp/repart.log to the console instead of losing it on tmpfs.
    for action, marker in (
        ("recreate", "CTR-PART: -r -e 256 -m 512 /dev/vda"),
        ("delete", "PM-DELETE:"),
    ):
        r = pm_harness('pm_action_' + action + '\n',
                       "remount-fail-" + action + ".sh",
                       {"MENU_ANS": action, "MOUNT_RC": "1",
                        "CTR_VERBOSE": "1"})
        check(r.returncode == 99 and "failed to remount" in r.stderr and
              marker in r.stdout,
              f"{action} ignored a failed remount or lost the buffered log: "
              + r.stdout + r.stderr)
        check(not (pmtmp / "repart.log").exists(),
              f"{action} left /tmp/repart.log behind after remount failure")

    # sysfs dev must match the node's major:minor, not just start/size.
    r = pm_harness('wait_for_part2; echo RC=$?\n', "dev-mismatch.sh",
                   {"PART2_STAT_HEX": "fe:3"})
    check(r.returncode == 0 and "RC=1" in r.stdout,
          "wait_for_part2 accepted a mismatched device number: "
          + r.stdout + r.stderr)
    r = pm_harness('wait_for_part2; echo RC=$?\n', "dev-match.sh",
                   {"PART2_STAT_HEX": "fe:2"})
    check(r.returncode == 0 and "RC=0" in r.stdout,
          "wait_for_part2 rejected the matching device number: "
          + r.stdout + r.stderr)

    # Malformed stat hex must be rejected directly (no 10s wait loop).
    for bad_hex in ("fe", "", "fe:2:3", "zz:2", ":2", "fe:"):
        r = pm_harness('sys_geom_matches "$MBR_START" "$MBR_SECTORS"; '
                       'echo RC=$?\n', "dev-malformed.sh",
                       {"PART2_STAT_HEX": bad_hex})
        check(r.returncode == 0 and "RC=1" in r.stdout,
              f"sys_geom_matches accepted malformed PART2_STAT_HEX={bad_hex!r}: "
              + r.stdout + r.stderr)

    # validate_idx: 3 args (max, gzmax), strictly monotonic M from 0,
    # non-overlapping COFF within gzmax, and CLEN > 0 unconditionally.
    idx = td / "test.idx"
    idx.write_text("# blocked-gzip index\n"
                   "0 0 0 10 0 1048576\n"
                   "1 1048576 10 10 1 1048576\n")
    r = pm_harness('validate_idx "$IDX" 2097152 20; echo RC=$?\n',
                   "idx-ok.sh", {"IDX": str(idx)})
    check(r.returncode == 0 and "RC=0" in r.stdout,
          "validate_idx rejected a valid index: " + r.stdout + r.stderr)
    for label, rows in (
        ("unaligned", "0 512 0 10 0 1048576\n"),
        ("overlap", "0 0 0 10 0 2097152\n"
                     "1 1048576 10 10 0 1048576\n"),
        ("out-of-bounds", "0 0 0 10 0 3145728\n"),
        ("gz-out-of-bounds", "0 0 15 10 0 1048576\n"),
        ("overlap-coff", "0 0 0 10 0 1048576\n"
                          "1 1048576 5 10 0 1048576\n"),
        ("dup-m", "0 0 0 10 0 1048576\n"
                   "0 1048576 10 10 0 1048576\n"),
        ("gap-m", "0 0 0 10 0 1048576\n"
                   "2 1048576 10 10 0 1048576\n"),
        ("start-at-1", "1 0 0 10 0 1048576\n"),
        ("zero-clen", "0 0 0 0 1 1048576\n"),
        ("bad-max", "0 0 0 10 0 1048576\n"),
        ("bad-gzmax", "0 0 0 10 0 1048576\n"),
        ("extra-field", "0 0 0 10 0 1048576 extra\n"),
        ("non-numeric", "0 0 0 10 0 abc\n"),
        ("zero-length", "0 0 0 10 0 0\n"),
        ("empty", "# only a comment\n"),
    ):
        if label == "bad-max":
            args = '0 20'
        elif label == "bad-gzmax":
            args = '2097152 0'
        else:
            args = '2097152 20'
        idx.write_text(rows)
        r = pm_harness(f'validate_idx "$IDX" {args}; echo RC=$?\n',
                       "idx-" + label + ".sh", {"IDX": str(idx)})
        check(r.returncode == 0 and "RC=1" in r.stdout,
              f"validate_idx accepted {label} index: " + r.stdout + r.stderr)

    # M6: exercise write_ext4_image() with NCPU > 1 on a real blocked-gzip
    # index: verified parallel inflate, plus unverified and invalid fallbacks.
    raw = td / "ext4-2.raw"
    raw.write_bytes(bytes(range(256)) * 4096 + bytes(1024 * 1024))
    gz = td / "ext4-2.img.gz"
    idx2 = td / "ext4-2.img.gz.idx"
    r = run([sys.executable, str(SCRIPTS / "blocked-gzip.py"),
             str(raw), str(gz), str(idx2), "1048576"])
    check(r.returncode == 0, "blocked-gzip.py failed: " + r.stdout + r.stderr)
    shutil.copyfile(gz, pmsd / "installer/ext4-2.img.gz")
    shutil.copyfile(idx2, pmsd / "installer/ext4-2.img.gz.idx")
    (pmroot / "cpu-online").write_text("0-3\n")
    sums = pmsd / "installer/SHA256SUMS"
    gzsum = sha256(gz)
    idxsum = sha256(idx2)
    sums.write_text(f"{gzsum}  installer/ext4-2.img.gz\n"
                    f"{idxsum}  installer/ext4-2.img.gz.idx\n")
    write_cmd = ('IMG="$SD/installer/ext4-2.img.gz"\n'
                 'EXT4_MIB=2\nIMG_BYTES=2097152\n'
                 'dd if=/dev/zero of="$PART2_FILE" bs=1048576 count=2 2>/dev/null\n'
                 'verify_rel installer/ext4-2.img.gz\n'
                 'verify_rel installer/ext4-2.img.gz.idx\n'
                 'write_ext4_image\n')
    r = pm_harness(write_cmd, "write-idx-ok.sh")
    check(r.returncode == 0 and "writing the ext4 image in parallel" in r.stdout,
          "write_ext4_image did not use the index for parallel inflate: "
          + r.stdout + r.stderr)
    with open(pmroot / "vda2", "rb") as f:
        check(f.read(1024 * 1024) == raw.read_bytes()[:1024 * 1024],
              "parallel inflate wrote the wrong first 1 MiB to $PART2")
    check("PROGRESS-WRITE:" not in (pmroot / "calls.log").read_text(),
          "parallel inflate unexpectedly ran single-stream install-progress")

    # Unverified .idx (omitted from SHA256SUMS) must fall back.
    sums.write_text(f"{gzsum}  installer/ext4-2.img.gz\n")
    r = pm_harness(write_cmd, "write-idx-unverified.sh")
    check(r.returncode == 0 and
          "is unverified or invalid; falling back to single-stream gunzip" in r.stdout and
          "PROGRESS-WRITE:" in (pmroot / "calls.log").read_text(),
          "write_ext4_image did not fall back for an unverified index: "
          + r.stdout + r.stderr)

    # Invalid .idx even when its checksum is listed must fall back.
    bad_idx = idx2.read_text().replace("0 0 ", "0 0 999999 ", 1)
    bad_idx_path = pmsd / "installer/ext4-2.img.gz.idx"
    bad_idx_path.write_text(bad_idx)
    sums.write_text(f"{gzsum}  installer/ext4-2.img.gz\n"
                    f"{sha256(bad_idx_path)}  installer/ext4-2.img.gz.idx\n")
    r = pm_harness(write_cmd, "write-idx-invalid.sh")
    check(r.returncode == 0 and
          "is unverified or invalid; falling back to single-stream gunzip" in r.stdout and
          "PROGRESS-WRITE:" in (pmroot / "calls.log").read_text(),
          "write_ext4_image did not fall back for an invalid index: "
          + r.stdout + r.stderr)
    (pmsd / "installer/SHA256SUMS").write_text("")
    (pmroot / "cpu-online").write_text("0\n")
    (pmroot / "vda2").unlink()

    # ctr-part must reject non-numeric and out-of-range -m values with rc 2.
    for bad_m in ("abc", "999999999"):
        r = run([str(ctr), "-e", "256", "-m", bad_m, str(td / "disk-none")])
        check(r.returncode == 2,
              f"ctr-part -m {bad_m} was not rejected with rc 2: "
              f"rc={r.returncode} out={r.stdout!r} err={r.stderr[:120]!r}")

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

    # refresh_card_status builds compact <=48-char status lines for both
    # fresh and installed cards.
    r = pm_harness('refresh_card_status; echo "L1=$CARD_INFO_1"; echo "L2=$CARD_INFO_2"\n',
                   "status-ext4.sh")
    check(r.returncode == 0 and
          "L1=Card: 2048 MiB  FAT free: 1770 MiB" in r.stdout and
          "L2=ext4: 256 MiB (78 used, clean)" in r.stdout,
          "refresh_card_status failed for installed card: " + r.stdout + r.stderr)
    r = pm_harness('refresh_card_status; echo "L1=$CARD_INFO_1"; echo "L2=$CARD_INFO_2"\n',
                   "status-fresh.sh", {"PM_NO_EXT4": "1"})
    check(r.returncode == 0 and
          "L1=Card: 2048 MiB  FAT free: 1770 MiB" in r.stdout and
          "L2=ext4: none" in r.stdout,
          "refresh_card_status failed for fresh card: " + r.stdout + r.stderr)

    # pm_action_recreate cancels cleanly (rc=2) when B (back) is pressed at size picker.
    r = pm_harness('pm_action_recreate; echo RC=$?\n', "recreate-back.sh",
                   {"MENU_SIZE": "back"})
    check(r.returncode == 0 and "RC=2" in r.stdout and
          "CTR-PART:" not in (pmroot / "calls.log").read_text(),
          "pm_action_recreate did not cancel on back: " + r.stdout + r.stderr)

done()
