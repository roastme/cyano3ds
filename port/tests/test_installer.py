#!/usr/bin/env python3
"""Installer scripts: host-build the helpers and exercise init.sh.

The installer repartitions and writes the card from port/installer/init.sh
(busybox sh).  This compiles all three C helpers with -Wall -Wextra -Werror on
the host, checks the build-time placeholder substitution and safety ordering
(confirm and verify before ctr-part), and runs the real checksum-verification
functions from init.sh against a temporary SD-card directory.
"""
import hashlib
import tempfile
from t3ds import *

INSTALLER = PORT / "installer"

if not have("gcc"):
    skip("no host gcc for installer helpers")

with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    for name in ("ctr-part", "install-menu", "install-progress"):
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

done()
