#!/usr/bin/env python3
"""P0 fail-closed fixes from the improvement audit.

Boot probes that could hang before Android starts are timeout-bounded
and the hardware inventory is diag-only; Android init's exit status is
its own (wrapper subshell + fifo, not tee's); the FAT-only /data saver
syncs before tarring and the lid hook out-waits it (then kills it
instead of suspending mid-write); the installer dies on a failed /data
seed, size-checks parallel-inflate chunks, and discovers the card by
glob like the production init; mksd.sh fails closed on image patches,
cleans the trees it owns, and refreshes ALLOW_EMPTY_ANDROID placeholders.

Behavioural parts run the real lid hook and the real mksd.sh (against a
fake repo/dist tree in a temp dir) where the host tools exist.
"""
import re
import subprocess
import tempfile
import time
from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")
ninit = norm(init)

# --- boot probes are bounded -------------------------------------------------
for needle, what in [
    ("timeout 60 androidtest", "androidtest"),
    ("timeout 20 sh -c", "/data write+sync+drop_caches test"),
    ("timeout 30 /bin/alsaprobe", "alsaprobe"),
    ("timeout 10 /bin/i2cdetect", "per-bus i2cdetect"),
]:
    check(needle in init, f"init.sh.in does not bound {what} ({needle!r} missing)")

# --- hardware inventory is diag-only (brightness flags are not) -------------
check('if [ -n "$DIAG" ]; then dump \'cat /proc/version\'' in ninit or
      "hardware inventory skipped" in init,
      "init.sh.in inventory is not gated on DIAG")
check("CYANO3DS/brightness_top" in init and "bl_value brightness" in init,
      "backlight card flags were gated away with the inventory")
check("[ -n \"$DIAG\" ] && sleep 4" in init,
      "the pre-Android sleep 4 is not diag-only")

# --- android-init status is init's own ---------------------------------------
check("/bin/android-init 2>&1 | tee" not in init,
      "init.sh.in still reports tee's status for android-init")
check("mkfifo" in init and "android-init.status" in init,
      "android-init wrapper subshell/fifo/status file missing")

# sh -n on the whole template (placeholders substituted away).
sub = re.sub(r"@@[^@]+@@", "X", init)
with tempfile.TemporaryDirectory() as td:
    p = pathlib.Path(td) / "init"
    p.write_text(sub)
    r = run(["busybox", "sh", "-n", str(p)] if have("busybox") else ["sh", "-n", str(p)])
    check(r.returncode == 0, f"init.sh.in fails sh -n: {r.stderr[:300]}")

# --- FAT-only data saver ------------------------------------------------------
df = heredoc(init, "dataflush", contains="@@DATATAR@@")
check(df is not None and "$BB sync" in df.split("changed()")[0],
      "dataflush does not sync before tarring")
if df:
    check("[ $i -ge 60 ]" in df, "dataflush lid-close flock wait is not 60 s")

hook = heredoc(init, "lid-sleep-hook")
check(hook is not None and "[ $i -lt 120 ]" in hook and "kill -9 $pid" in hook,
      "lid-sleep-hook does not out-wait then kill the saver")

if have("busybox") and hook:
    with tempfile.TemporaryDirectory() as td:
        td = pathlib.Path(td)
        (td / "probe").mkdir()
        (td / "sd/CYANO3DS").mkdir(parents=True)
        marker = td / "saved"
        stub = td / "dataflush"
        stub.write_text(f"#!/bin/sh\nsleep 3\ntouch {marker}\n")
        stub.chmod(0o755)
        body = (hook.replace("/bin/dataflush", str(stub))
                      .replace("/mnt/sd/CYANO3DS/", f"{td}/sd/CYANO3DS/")
                      .replace("/mnt/probe/", f"{td}/probe/"))
        hp = td / "lid-sleep-hook"
        hp.write_text(body)
        t0 = time.time()
        r = run(["busybox", "sh", str(hp)], timeout=30)
        check(r.returncode == 0, f"lid-sleep-hook failed: {r.stderr[:200]}")
        check(time.time() - t0 >= 3 and marker.exists(),
              "lid-sleep-hook did not wait for the saver to finish")

# --- installer ----------------------------------------------------------------
inst = read(PORT / "installer/init.sh")
check("/dev/vd[a-z]*" in inst and "/dev/mmcblk*" in inst,
      "installer card discovery is not glob-based like init's")
check("/dev/vda1 /dev/vdb1" not in inst,
      "installer still uses the hardcoded card device list")
check('die "cannot mount android/data.img to seed /data' in inst,
      "installer does not die on a failed /data seed mount")
check('die "seeding /data from android/data.img failed' in inst,
      "installer discards the /data seed copy's status")
check("!= \"$RLEN\"" in inst and "stat -c %s" in inst,
      "parallel inflate does not size-check chunks against the index")

# --- mksd.sh ------------------------------------------------------------------
mksd = read(SCRIPTS / "mksd.sh")
for patch in ("fix-su.sh", "fix-installd.sh", "fix-throttle-services.py",
              "fix-platform-xml-gid.py", "fix-cm6-ime-fullscreen.py"):
    at = mksd.index(f"scripts/{patch}")
    seg = mksd[at:at + 1400]
    check("exit 1" in seg, f"mksd.sh downgrades {patch} failure to a warning")
check('rm -rf "$OUT/linux" "$OUT/android"' in mksd,
      "mksd.sh does not clean the trees it owns")
check('[ -f "$OUT/android/$img.img" ] ||' not in mksd,
      "mksd.sh keeps a stale ALLOW_EMPTY_ANDROID placeholder")

if all(have(t) for t in ("cpio", "gzip", "mkfs.ext4")):
    with tempfile.TemporaryDirectory() as td:
        td = pathlib.Path(td)
        repo = td / "repo"
        (repo / "port").mkdir(parents=True)
        (repo / "port/scripts").symlink_to(SCRIPTS)
        (repo / "out/android").mkdir(parents=True)
        dist = td / "dist"
        dist.mkdir()
        (dist / "zImage").write_bytes(b"z")
        (dist / "nintendo3ds_ktr.dtb").write_bytes(b"k")
        (dist / "nintendo3ds_ctr.dtb").write_bytes(b"c")
        (dist / "arm9linuxfw.bin").write_bytes(b"a")
        (dist / "Cyano3DS.firm").write_bytes(b"x linux/nintendo3ds_ktr.dtb y")
        stage = td / "stage"
        stage.mkdir()
        (stage / "init").write_text("#!/bin/sh\n"
                                    "say Android 2.3.7 (CyanogenMod 7.2) bring-up\n")
        blob = subprocess.run("cd stage && find . -name init | cpio -o -H newc 2>/dev/null "
                              "| gzip > ../dist/initramfs.cpio.gz",
                              shell=True, cwd=td, capture_output=True, text=True)
        check(blob.returncode == 0 and (dist / "initramfs.cpio.gz").stat().st_size > 0,
              f"test initramfs build failed: {blob.stderr[:200]}")
        out = td / "card"
        (out / "linux").mkdir(parents=True)
        (out / "linux/nintendo3ds_ctr.dtb").write_bytes(b"stale other-flavor dtb")
        (out / "android").mkdir()
        (out / "android/system.img").write_bytes(b"stale image")
        (out / "installer").mkdir()
        (out / "installer/keep.me").write_text("not mksd's")

        def stage_card(env=None, *args):
            e = dict(**__import__("os").environ)
            if env:
                e.update(env)
            return subprocess.run(
                ["bash", str(repo / "port/scripts/mksd.sh"), str(out),
                 f"--dist={dist}", *args],
                capture_output=True, text=True, env=e)

        # Clean staging: stale other-flavor DTB and image gone, foreign
        # files untouched, this flavor's files present.
        r = stage_card()
        check(r.returncode == 0, f"mksd clean staging failed: {r.stderr[:300]}")
        check(not (out / "linux/nintendo3ds_ctr.dtb").exists() and
              (out / "linux/nintendo3ds_ktr.dtb").exists(),
              "mksd kept the stale other-flavor DTB")
        check(not (out / "android/system.img").exists(),
              "mksd kept a stale android image")
        check((out / "installer/keep.me").exists(),
              "mksd cleaned a directory it does not own")

        # ALLOW_EMPTY_ANDROID: placeholder is recreated on every run.
        r = stage_card({"ALLOW_EMPTY_ANDROID": "1"}, "--with-android")
        check(r.returncode == 0, f"mksd ALLOW_EMPTY staging failed: {r.stderr[:300]}")
        img = out / "android/system.img"
        want = 192 * 1024 * 1024
        check(img.exists() and img.stat().st_size == want,
              "ALLOW_EMPTY_ANDROID placeholder has the wrong size")
        if img.exists():
            with open(img, "ab") as f:
                f.write(b"junk")
            r = stage_card({"ALLOW_EMPTY_ANDROID": "1"}, "--with-android")
            check(r.returncode == 0 and img.stat().st_size == want,
                  "ALLOW_EMPTY_ANDROID placeholder was not refreshed")

        # Fail-closed: an unrecognisable system.img (fix-su fails on it)
        # must stop the staging, not print "done".
        (repo / "out/android/system.img").write_bytes(b"not an ext filesystem")
        r = stage_card(None, "--with-android")
        check(r.returncode != 0 and "done" not in r.stdout.lower().split("creating")[-1],
              f"mksd staged a card with a failed image patch (rc={r.returncode})")
        check("refusing to stage" in r.stderr,
              f"mksd patch failure lacks the fail-closed message: {r.stderr[:300]}")

done()
