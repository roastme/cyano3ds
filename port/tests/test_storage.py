#!/usr/bin/env python3
"""External storage: fakevold answers Android's MountService.

The init mounts the card with vold's ownership/masks and binds it at
/mnt/sdcard, and fakevold stands in for vold to report it mounted (the card is
mounted by the init, not by vold).  This builds fakevold for the host and
speaks the vold socket protocol to it, so the checks are the replies a real
MountService would read.  When a patched kernel tree is present it also
confirms the VFAT_IOCTL_GET_VOLUME_ID patch actually landed there (that ioctl
is what keeps MediaProvider from crashing).
"""
import socket
import tempfile
import time
from t3ds import *

if not have("gcc"):
    skip("no host gcc for fakevold")

ft = KERNEL_TREE / "fs/fat/file.c"
if ft.exists():
    check("VFAT_IOCTL_GET_VOLUME_ID" in read(ft), f"{ft} lacks the Android volume-id ioctl")

with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    exe = td / "fakevold"
    r = run(["gcc", "-O2", "-Wall", "-Werror", "-D_FILE_OFFSET_BITS=64",
             "-o", str(exe), str(USERLAND / "storage/fakevold.c")])
    check(r.returncode == 0, "fakevold.c does not build: " + r.stderr[:400])
    if r.returncode == 0:
        path = str(td / "vold")
        # Point the asec machinery at temp dirs (also skips the bind mounts).
        secure, asecmp, sdcard = td / "secure", td / "asec", td / "sdcard"
        for d in (secure, asecmp, sdcard):
            d.mkdir()
        ls = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        ls.bind(path)
        p = subprocess.Popen([str(exe)], env={
            "ANDROID_SOCKET_vold": str(ls.fileno()),
            "FAKEVOLD_SECURE_DIR": str(secure),
            "FAKEVOLD_ASEC_DIR": str(asecmp),
            "FAKEVOLD_SDCARD_DIR": str(sdcard),
        }, pass_fds=[ls.fileno()])
        try:
            c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            for _ in range(50):
                try:
                    c.connect(path)
                    break
                except OSError:
                    time.sleep(0.05)
            c.settimeout(3)

            def ask(cmd, finals):
                c.sendall(cmd.encode() + b"\0")
                got, buf = [], b""
                while len([g for g in got if 200 <= int(g.split()[0]) < 600]) < finals:
                    buf += c.recv(4096)
                    *done_, buf = buf.split(b"\0")
                    got += [d.decode() for d in done_ if d]
                return got
            check(ask("volume list", 1) == ["110 sdcard /mnt/sdcard 4", "200 Volumes listed."],
                  "volume list does not report sdcard mounted at /mnt/sdcard")
            check(ask("share status ums", 0 + 1)[0].startswith("212 ums unavailable"),
                  "UMS must be reported unavailable")
            check(ask("volume unmount /mnt/sdcard force", 1)[0].startswith("405 "),
                  "unmounting the card must be refused")
            check(ask("asec list", 1) == ["200 asec operation succeeded"],
                  "asec list of an empty dir must be a bare 200")
            check(ask("asec path com.example-1", 1) == ["406 asec operation failed"],
                  "asec path of a missing container must be 406 (StorageNotFound)")
            check(ask("asec create com.example-1", 1)[0].startswith("500 "),
                  "asec create with wrong argc must be a syntax error")
            # Reject path-traversal / malformed ASEC IDs on every command that
            # takes a container id, not just create/rename.
            for cmd in (
                "asec mount ../escape none 1000",
                "asec finalize ../escape",
                "asec unmount ../escape force",
                "asec destroy ../escape force",
                "asec path ../escape",
                "asec path /etc/passwd",
                "asec destroy .hidden force",
            ):
                got = ask(cmd, 1)
                check(len(got) == 1 and got[0].startswith("400 "),
                      f"{cmd} must reject invalid id (got {got})")
            # Reject zero, negative, overflowing, non-numeric and huge sizes.
            for size in ("0", "-1", "999999999999",
                         "999999999999999999999999999999", "abc", "8abc",
                         "32769"):
                got = ask(f"asec create com.example-8 {size} fat "
                          "00112233445566778899aabbccddeeff 1000", 1)
                check(len(got) == 1 and got[0].startswith("400 "),
                      f"asec create with size_mb={size} must fail (got {got})")
            check(ask("volume list", 1) == ["110 sdcard /mnt/sdcard 4", "200 Volumes listed."],
                  "fakevold stopped responding after invalid requests")
            # A container file on the card shows up in list/path, renames, destroys.
            (secure / "com.example-1.asec").write_bytes(b"x")
            check(ask("asec list", 1) == ["111 com.example-1", "200 asec operation succeeded"],
                  "asec list must report each container as a 111 line")
            check(ask("asec path com.example-1", 1) == [f"211 {asecmp}/com.example-1"],
                  "asec path must answer a lone 211 with the mountpoint")
            check(ask("asec rename com.example-1 com.example-2", 1) == ["200 asec operation succeeded"],
                  "asec rename failed")
            check(ask("asec list", 1)[0] == "111 com.example-2", "rename did not take effect")
            check(ask("asec destroy com.example-2 force", 1) == ["200 asec operation succeeded"],
                  "asec destroy failed")
            check(ask("asec list", 1) == ["200 asec operation succeeded"],
                  "destroyed container still listed")
            # A full create needs loop+dm+newfs_msdos (root on the guest);
            # on a plain host it must fail cleanly and leave nothing behind.
            got = ask("asec create com.example-9 8 fat 00112233445566778899aabbccddeeff 1000", 1)
            if got == ["200 asec operation succeeded"]:
                check(ask("asec list", 1)[0] == "111 com.example-9", "created container not listed")
                check(ask("asec destroy com.example-9 force", 1)[0].startswith("200 "), "cleanup destroy failed")
            else:
                check(got[0][:3] in {"400", "401", "403", "405", "406"},
                      f"asec create on host gave unexpected reply {got}")
                check(ask("asec list", 1) == ["200 asec operation succeeded"],
                      "failed asec create left a container behind")
        finally:
            p.kill()
            p.wait()
done()
