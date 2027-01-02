#!/usr/bin/env python3
"""Inspect a built initramfs (INITRAMFS=path): what the fixes need is in it,
and it fits the loader's 8 MiB window."""
import gzip
import io
import os
from t3ds import *

path = os.environ.get("INITRAMFS")
if not path or not os.path.exists(path):
    skip("set INITRAMFS=path/to/initramfs.cpio.gz")
blob = pathlib.Path(path).read_bytes()
check(len(blob) < 8 * 1024 * 1024, f"initramfs is {len(blob)} bytes, over the 8 MiB loader window")
raw = gzip.decompress(blob)
files, i = {}, 0
while i + 110 <= len(raw):
    hdr = raw[i:i + 110]
    if hdr[:6] != b"070701":
        break
    fsize, nsize = int(hdr[54:62], 16), int(hdr[94:102], 16)
    mode = int(hdr[14:22], 16)
    name = raw[i + 110:i + 110 + nsize - 1].decode()
    off = (i + 110 + nsize + 3) & ~3
    files[name] = (mode, raw[off:off + fsize])
    i = (off + fsize + 3) & ~3
    if name == "TRAILER!!!":
        break
flavor = os.environ.get("ANDROID_FLAVOR", "cm7")
required = ["init", "bin/fakevold", "bin/selftest", "init.rc",
            "lib/firmware/ath6k/AR6002/nwm/stub_data.bin", "lib/firmware/ath6k/AR6002/nwm/stub_code.bin",
            "lib/firmware/ath6k/AR6002/nwm/main_type4.bin", "lib/firmware/ath6k/AR6002/nwm/database.bin"]
if flavor != "cm6":
    # mkinitramfs.sh drops the diagnostic-only bench tools (including pcmtest)
    # from the CM6 rootfs to save RAM on the 128 MB Old 3DS.
    required.append("bin/pcmtest")
required.extend(["bin/dataflush", "bin/presuspend", "bin/pre-shutdown", "bin/shutdown"])
for f in required:
    check(f in files, f"initramfs lacks /{f}")
for helper in ("bin/dataflush", "bin/presuspend", "bin/pre-shutdown", "bin/shutdown"):
    if helper in files:
        check(files[helper][1].startswith(b"#!/bin/sh"),
              f"initramfs /{helper} is not a shell script")
check(b"@@DATATAR@@" not in files.get("bin/dataflush", (0, b""))[1],
      "initramfs /bin/dataflush has an unsubstituted @@DATATAR@@")
check(b"data-on-ext4" in files.get("bin/dataflush", (0, b""))[1],
      "initramfs /bin/dataflush lacks the ext4 early-exit check")
init = norm(files.get("init", (0, b""))[1].decode(errors="replace"))
check("/bin/dataflush" in init or "data-on-ext4" in init,
      "initramfs /init does not mark ext4 mode for dataflush")
for needle in ["/bin/presuspend", "/bin/pre-shutdown", "/bin/dataflush periodic",
               "/bin/logdump", "android-log.txt",
               "mount -o bind /mnt/sd /mnt/sdcard", "ctr_cam", "/bin/selftest",
               "echo 0 > /proc/sys/kernel/panic_on_oops",
               "echo 0 > /proc/sys/kernel/panic"]:
    check(needle in init, f"initramfs /init lacks {needle!r}")
for gone in ("porthelper", "lid-sleep-hook", "svc power stayon true"):
    check(gone not in init, f"initramfs /init still contains the removed {gone!r} path")
check("bin/powerkey" in files, "initramfs is missing /bin/powerkey")
check("sleep_on_close" in init and "lid_enabled" in init,
      "initramfs /init does not wire switchable sleep_on_close / lid_enabled")
rc = files.get("init.rc", (0, b""))[1].decode(errors="replace")
check(b"service vold /bin/fakevold" in rc.encode(), "initramfs init.rc still starts vold")
# Issue #6: fakevold reports the pre-mounted card only via "volume list", so
# MountService never broadcasts ACTION_MEDIA_MOUNTED.  The packed init.rc must
# fire the sh-wrapped am broadcast after boot completion (init execve()s the
# program directly, so calling /system/bin/am without sh fails with ENOEXEC).
check("on property:sys.boot_completed=1\n    start media_mounted" in rc,
      "initramfs init.rc lacks the boot-completed media_mounted trigger")
if flavor == "cm7":
    # Wireless ADB: mkinitramfs.sh hard-requires $AD/adbd for CM7 and packs
    # it at /sbin/adbd; init.rc enables it only on service.adb.tcp.port=5555.
    check("sbin/adbd" in files, "initramfs lacks /sbin/adbd (wireless ADB)")
    if "sbin/adbd" in files:
        check(files["sbin/adbd"][0] & 0o111, "/sbin/adbd is not executable")
    for needle in ("service adbd /sbin/adbd",
                   "on property:service.adb.tcp.port=5555",
                   "on property:service.adb.tcp.port=0",
                   "on property:service.adb.tcp.port=-1",
                   "start adbd", "stop adbd"):
        check(needle in rc, f"initramfs init.rc lacks {needle!r}")
check("service media_mounted /system/bin/sh /system/bin/am broadcast "
      "-a android.intent.action.MEDIA_MOUNTED -d file:///mnt/sdcard" in rc,
      "initramfs init.rc lacks the sh-wrapped MEDIA_MOUNTED broadcast service")
prop = files.get("default.prop", (0, b""))[1].decode(errors="replace")
if flavor == "cm6":
    # CM6's bootanimation checks debug.sf.nobootanimation and would exit
    # without drawing its built-in Android logo fallback.
    check("debug.sf.nobootanimation" not in prop,
          "CM6 initramfs default.prop disables the boot animation")
else:
    check("debug.sf.nobootanimation=1" in prop,
          "initramfs default.prop lacks debug.sf.nobootanimation=1")
for name, (mode, _) in files.items():
    if name == "init" or name in ("bin/fakevold", "bin/pcmtest", "bin/selftest",
                                  "bin/dataflush", "bin/presuspend",
                                  "bin/pre-shutdown", "bin/shutdown"):
        check(mode & 0o111, f"/{name} is not executable")
done()
