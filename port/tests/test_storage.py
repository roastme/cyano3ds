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
             "-o", str(exe), str(USERLAND / "storage/fakevold.c"),
             str(USERLAND / "storage/md5.c")])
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
            check(ask("share status ums", 0 + 1)[0].startswith("210 ums unavailable"),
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

# ARM9 virtio-blk SD card driver (port/arm9linuxfw/sdcard.c): compile it on
# the host against minimal virtqueue/sdmmc stubs and drive sdmc_process_vqueue
# with Linux's virtio_blk_outhdr layout (type at offset 0, ioprio at offset 4,
# sector at offset 8).  Catching a swapped header field here prevents every
# VIRTIO_BLK_T_OUT write from failing with VIRTIO_BLK_S_IOERR.
sdcard_c = PORT / "arm9linuxfw/sdcard.c"
check(sdcard_c.exists(), f"missing {sdcard_c}")
with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    (td / "hw").mkdir()
    (td / "virt").mkdir()
    (td / "common.h").write_text(
        "#pragma once\n"
        "#include <stdbool.h>\n"
        "#include <stddef.h>\n"
        "#include <stdint.h>\n"
        "typedef uint8_t u8;\n"
        "typedef uint16_t u16;\n"
        "typedef uint32_t u32;\n"
        "typedef uint64_t u64;\n"
        "typedef unsigned int uint;\n"
        "#define PACKED __attribute__((packed))\n"
    )
    (td / "hw/sdmmc.h").write_text(
        "#pragma once\n"
        "#include \"common.h\"\n"
        "void sdmmc_sdcard_init(void);\n"
        "u32 sdmmc_sdcard_size(void);\n"
        "int sdmmc_sdcard_readsectors(u32 sector_no, u32 numsectors, u8 *out);\n"
        "int sdmmc_sdcard_writesectors(u32 sector_no, u32 numsectors, const u8 *in);\n"
    )
    (td / "virt/manager.h").write_text(
        "#pragma once\n"
        "#include \"common.h\"\n"
        "#define HOST_TO_VDEV 0\n"
        "#define VDEV_TO_HOST 1\n"
        "#define VDEV_T_BLOCK 2\n"
        "#define VIRQ_VQUEUE 1\n"
        "typedef struct { int dummy; } vdev_s;\n"
        "typedef struct { u8 *data; u32 length; int dir; } vdesc_s;\n"
        "typedef struct { int idx; int count; u32 written; } vjob_s;\n"
        "typedef struct { vdesc_s *descs; int count; int pending; u32 pushed_written; } vqueue_s;\n"
        "int vqueue_fetch_job_new(vqueue_s *vq, vjob_s *job);\n"
        "void vqueue_get_job_desc(vqueue_s *vq, vjob_s *job, vdesc_s *desc);\n"
        "int vqueue_fetch_job_next(vqueue_s *vq, vjob_s *job);\n"
        "void vjob_add_written(vjob_s *job, u32 len);\n"
        "void vqueue_push_job(vqueue_s *vq, vjob_s *job);\n"
        "void vman_add_pending(vqueue_s *vq);\n"
        "void vman_notify_host(vdev_s *vdev, u32 irq);\n"
        "void vdev_cfg_write_stub(vdev_s *vdev, uint offset, u8 val);\n"
        "#define DECLARE_VIRTDEV(name, priv, type, feat, nq, reset, cfgr, cfgw, proc) \\\n"
        "    static void (*const _test_reset)(vdev_s *) = (reset); \\\n"
        "    static u8 (*const _test_cfgr)(vdev_s *, uint) = (cfgr); \\\n"
        "    static void (*const _test_proc)(vdev_s *, vqueue_s *) = (proc);\n"
    )
    harness = td / "test_sdcard.c"
    harness.write_text(
        "#include <assert.h>\n"
        "#include <string.h>\n"
        "#include \"common.h\"\n"
        "#include \"hw/sdmmc.h\"\n"
        "#include \"virt/manager.h\"\n"
        "static int g_reads, g_writes;\n"
        "static u32 g_last_sector, g_last_count;\n"
        "static u8 g_last_byte;\n"
        "void sdmmc_sdcard_init(void) {}\n"
        "u32 sdmmc_sdcard_size(void) { return 4096; }\n"
        "int sdmmc_sdcard_readsectors(u32 s, u32 n, u8 *out) {\n"
        "    g_reads++; g_last_sector = s; g_last_count = n;\n"
        "    memset(out, 0x5A, n * 512); return 0;\n"
        "}\n"
        "int sdmmc_sdcard_writesectors(u32 s, u32 n, const u8 *in) {\n"
        "    g_writes++; g_last_sector = s; g_last_count = n; g_last_byte = in[0];\n"
        "    return 0;\n"
        "}\n"
        "int vqueue_fetch_job_new(vqueue_s *vq, vjob_s *job) {\n"
        "    if (!vq->pending) return -1;\n"
        "    vq->pending = 0; job->idx = 0; job->count = vq->count; job->written = 0;\n"
        "    return 0;\n"
        "}\n"
        "void vqueue_get_job_desc(vqueue_s *vq, vjob_s *job, vdesc_s *desc) {\n"
        "    *desc = vq->descs[job->idx];\n"
        "}\n"
        "int vqueue_fetch_job_next(vqueue_s *vq, vjob_s *job) {\n"
        "    (void)vq;\n"
        "    if (job->idx + 1 < job->count) return ++job->idx;\n"
        "    return -1;\n"
        "}\n"
        "void vjob_add_written(vjob_s *job, u32 len) { job->written += len; }\n"
        "void vqueue_push_job(vqueue_s *vq, vjob_s *job) { vq->pushed_written = job->written; }\n"
        "void vman_add_pending(vqueue_s *vq) { (void)vq; }\n"
        "void vman_notify_host(vdev_s *vdev, u32 irq) { (void)vdev; (void)irq; }\n"
        "void vdev_cfg_write_stub(vdev_s *vdev, uint offset, u8 val) { (void)vdev; (void)offset; (void)val; }\n"
        f"#include \"{sdcard_c}\"\n"
        "struct linux_virtio_blk_outhdr { u32 type; u32 ioprio; u64 sector; } PACKED;\n"
        "int main(void) {\n"
        "    vdev_s dev = {0};\n"
        "    (void)_test_reset; (void)_test_cfgr;\n"
        "    u8 buf[512];\n"
        "    u8 st;\n"
        "    assert(sizeof(vblk_t) == 16);\n"
        "    assert(offsetof(vblk_t, type) == offsetof(struct linux_virtio_blk_outhdr, type));\n"
        "    assert(offsetof(vblk_t, sector_offset) == offsetof(struct linux_virtio_blk_outhdr, sector));\n"
        "    /* 1. Write (VIRTIO_BLK_T_OUT = 1) with ioprio = 0 must succeed */\n"
        "    struct linux_virtio_blk_outhdr hdr = { 1, 0, 2048 };\n"
        "    memset(buf, 0xA5, sizeof(buf)); st = 0xFF;\n"
        "    vdesc_s wdescs[3] = {\n"
        "        { (u8*)&hdr, sizeof(hdr), HOST_TO_VDEV },\n"
        "        { buf, sizeof(buf), HOST_TO_VDEV },\n"
        "        { &st, 1, VDEV_TO_HOST },\n"
        "    };\n"
        "    vqueue_s vq = { wdescs, 3, 1, 0 };\n"
        "    _test_proc(&dev, &vq);\n"
        "    assert(st == VIRTIO_BLK_S_OK && g_writes == 1 && g_last_sector == 2048 && g_last_count == 1 && g_last_byte == 0xA5 && vq.pushed_written == 1);\n"
        "    /* 2. Read (VIRTIO_BLK_T_IN = 0) must succeed */\n"
        "    hdr.type = 0; hdr.ioprio = 0; hdr.sector = 128; memset(buf, 0, sizeof(buf)); st = 0xFF;\n"
        "    vdesc_s rdescs[3] = {\n"
        "        { (u8*)&hdr, sizeof(hdr), HOST_TO_VDEV },\n"
        "        { buf, sizeof(buf), VDEV_TO_HOST },\n"
        "        { &st, 1, VDEV_TO_HOST },\n"
        "    };\n"
        "    vq = (vqueue_s){ rdescs, 3, 1, 0 };\n"
        "    _test_proc(&dev, &vq);\n"
        "    assert(st == VIRTIO_BLK_S_OK && g_reads == 1 && g_last_sector == 128 && buf[0] == 0x5A && vq.pushed_written == 513);\n"
        "    /* 3. Flush (VIRTIO_BLK_T_FLUSH = 4) must succeed */\n"
        "    hdr.type = 4; hdr.ioprio = 0; hdr.sector = 0; st = 0xFF;\n"
        "    vdesc_s fdescs[2] = {\n"
        "        { (u8*)&hdr, sizeof(hdr), HOST_TO_VDEV },\n"
        "        { &st, 1, VDEV_TO_HOST },\n"
        "    };\n"
        "    vq = (vqueue_s){ fdescs, 2, 1, 0 };\n"
        "    _test_proc(&dev, &vq);\n"
        "    assert(st == VIRTIO_BLK_S_OK && vq.pushed_written == 1);\n"
        "    /* 4. Unknown type (VIRTIO_BLK_T_GET_ID = 8) must return UNSUPP */\n"
        "    hdr.type = 8; hdr.ioprio = 0; hdr.sector = 0; st = 0xFF;\n"
        "    vq = (vqueue_s){ fdescs, 2, 1, 0 };\n"
        "    _test_proc(&dev, &vq);\n"
        "    assert(st == VIRTIO_BLK_S_UNSUPP && vq.pushed_written == 1);\n"
        "    /* 5. Direction mismatch (IN header with HOST_TO_VDEV data) must return IOERR */\n"
        "    hdr.type = 0; hdr.ioprio = 0; hdr.sector = 0; st = 0xFF;\n"
        "    vq = (vqueue_s){ wdescs, 3, 1, 0 };\n"
        "    _test_proc(&dev, &vq);\n"
        "    assert(st == VIRTIO_BLK_S_IOERR && g_writes == 1);\n"
        "    return 0;\n"
        "}\n"
    )
    exe = td / "test_sdcard"
    r = run(["gcc", "-O2", "-Wall", "-Werror", "-I", str(td), "-o", str(exe), str(harness)])
    check(r.returncode == 0, "arm9 sdcard.c host harness failed to compile: " + r.stderr[:400])
    if r.returncode == 0:
        r2 = run([str(exe)])
        check(r2.returncode == 0, "arm9 sdcard.c host harness failed: " + r2.stderr[:400])
done()
