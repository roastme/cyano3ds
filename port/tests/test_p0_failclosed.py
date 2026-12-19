#!/usr/bin/env python3
"""P0 fail-closed fixes from the improvement audit.

Boot probes that could hang before Android starts are timeout-bounded
and the hardware inventory is diag-only; Android init's exit status is
its own (wrapper subshell + fifo, not tee's); the FAT-only /data saver
syncs before tarring and the lid hook out-waits it (then kills it
instead of suspending mid-write); the installer dies on a failed /data
seed, size-checks parallel-inflate chunks, and discovers the card by
glob like the production init; mksd.sh and the build-cm*-source.sh pack
scripts are verify-only (no post-build image/binary mutation, no local-only
inputs), mksd.sh fails closed on images without the source-build
stamp/markers, cleans the trees it owns, and refreshes
ALLOW_EMPTY_ANDROID placeholders when the script keeps that test hatch.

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

# --- mksd.sh / build-cm*-source.sh: verify-only packaging -------------------
# No post-build image/binary mutation anywhere in the packaging path: the
# former image fixers are deleted, Android fixes land as source patches via
# apply-cm*-device.sh before `make`, and packaging only packs + verifies
# (scan-cm-source.py before pack, read-only verify-system-img.py after pack
# and in mksd.sh before staging). Comment lines are stripped first, so prose
# explaining the removal does not trip the checks — executable references do.
import os


def code_only(text):
    return "\n".join(
        ln for ln in text.splitlines() if not ln.strip().startswith("#"))


packaging = {}
for _name in ("mksd.sh", "build-cm6-source.sh", "build-cm7-source.sh",
              "build-cm9-source.sh"):
    _p = SCRIPTS / _name
    check(_p.is_file(), f"packaging script {_name} is missing")
    packaging[_name] = code_only(read(_p)) if _p.is_file() else ""

FORBIDDEN_MUTATION = (
    "fix-su.sh", "fix-installd.sh", "fix-throttle-services.py",
    "fix-platform-xml-gid.py", "fix-cm6-ime-fullscreen.py",
    "fix-cm7-ime-fullscreen.py", "install-system-hals.sh",
    "build-cm6-hals.sh", "build-camera-hal.sh", "build-sensors-hal.sh",
    "build-lights-hal.sh", "--from-image", "--bake", "tmpfx", "write_bytes",
    "tools/smali.jar", "tools/baksmali.jar",
)
for _name, _code in packaging.items():
    for _bad in FORBIDDEN_MUTATION:
        check(_bad not in _code,
              f"{_name} still references {_bad} (packaging is verify-only)")
    check(not re.search(r"debugfs\s+-\w", _code),
          f"{_name} still writes an image with debugfs -w")
    check(not re.search(r"\b(bak)?smali\b", _code),
          f"{_name} still invokes smali/baksmali")
    check('b"tmpfs"' not in _code and "b'tmpfs'" not in _code,
          f"{_name} still byte-patches init (tmpfs staging)")

mksd = read(SCRIPTS / "mksd.sh")
check("verify-system-img.py" in packaging["mksd.sh"],
      "mksd.sh does not run the read-only verify-system-img.py")
check('rm -rf "$OUT/linux"' in mksd,
      "mksd.sh does not clean the trees it owns")

for _name in ("build-cm6-source.sh", "build-cm7-source.sh"):
    _code = packaging[_name]
    check("scan-cm-source.py" in _code,
          f"{_name} does not scan source markers before packing")
    check("verify-system-img.py" in _code,
          f"{_name} does not verify the packed image read-only")
    _scan_call = 'python3 "$REPO/port/scripts/scan-cm-source.py"'
    if _scan_call in _code and "mke2fs -q -t ext4" in _code:
        check(_code.index(_scan_call) < _code.index("mke2fs -q -t ext4"),
              f"{_name} scans markers only after packing (must fail before mke2fs)")
check("verify-system-img.py" in packaging["build-cm9-source.sh"],
      "build-cm9-source.sh does not verify the packed image read-only")

# Build/package paths must not require local-only inputs: no machine-local
# trees, no source-tree-in-an-image testkey extraction, no card staging dir
# as a required input, no local smali jars.
for _name in ("mksd.sh", "build-cm6-source.sh", "build-cm7-source.sh"):
    _code = packaging[_name]
    for _local in ("/mnt/" "Movies", "CM7_IMAGE", "sd-staging"):
        check(_local not in _code,
              f"{_name} depends on local-only input {_local}")

# The terminal tool is an output-only dev helper now: it writes a standalone
# .apk, never bakes into (or otherwise writes) a system image, takes no
# testkey from a local source-tree image, and has no --bake mode.
_ate_p = USERLAND / "terminal/build-ate.sh"
check(_ate_p.is_file(), "port/userland/terminal/build-ate.sh is missing")
if _ate_p.is_file():
    _ate = code_only(read(_ate_p))
    check("--bake" not in _ate and "BAKE" not in _ate,
          "terminal build-ate.sh still has a --bake image mode")
    check(not re.search(r"debugfs\s+-\w", _ate),
          "terminal build-ate.sh still writes an image with debugfs -w")
    check("CM7_IMAGE" not in _ate,
          "terminal build-ate.sh still extracts a testkey from CM7_IMAGE")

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
            e = dict(os.environ)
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

        # A valid but unmarked data.img fixture, for the --with-android runs.
        def fresh_data_img(path):
            run(["mkfs.ext4", "-q", "-F", str(path), "64M"], timeout=60)

        if "ALLOW_EMPTY_ANDROID" in mksd:
            # Placeholder is recreated on every run (never a stale image).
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
        else:
            # No ALLOW_EMPTY_ANDROID hatch in this mksd: a missing image is
            # a hard failure and no placeholder may be staged instead.
            r = stage_card(None, "--with-android")
            check(r.returncode != 0,
                  "mksd staged a card with NO system.img (and has no ALLOW_EMPTY_ANDROID)")
            check(not (out / "android/system.img").exists(),
                  "mksd left a placeholder system.img behind")

        # Fail-closed: an unmarked system.img (no source-build stamp/markers)
        # must stop the staging with a rebuild-from-source message, never
        # print "done" over a staged unpatched image.
        garbage = b"not an ext filesystem"
        (repo / "out/android/system.img").write_bytes(garbage)
        fresh_data_img(repo / "out/android/data.img")
        r = stage_card(None, "--with-android")
        check(r.returncode != 0,
              f"mksd staged a card with an unmarked system.img (rc={r.returncode})")
        check("done" not in r.stdout.lower().split("creating")[-1],
              "mksd printed done after refusing the image")
        _verdict = (r.stderr + r.stdout).lower()
        check(any(w in _verdict for w in
                  ("refusing", "rebuild", "verify", "stamp", "marker", "source")),
              f"mksd refusal lacks a rebuild/verify message: {r.stderr[:300]}")
        _staged = out / "android/system.img"
        check(not _staged.exists() or _staged.read_bytes() != garbage,
              "mksd staged the unmarked image anyway")

        # Accepted fixture: a source-built-shaped ext4 image carrying the
        # stamp/markers verify-system-img.py checks must stage cleanly.
        # Needs debugfs (in verify) + fakeroot (su 0:0 in the image); skip
        # gracefully when e2fsprogs/fakeroot are unavailable.
        _verify = SCRIPTS / "verify-system-img.py"
        if have("debugfs") and have("mke2fs") and have("fakeroot") and _verify.is_file():
            sysroot = td / "sysroot"

            def put(rel, data, mode=None):
                p = sysroot / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                if isinstance(data, bytes):
                    p.write_bytes(data)
                else:
                    p.write_text(data)
                if mode is not None:
                    os.chmod(p, mode)
                return p

            put("etc/cyano3ds-source-build",
                "Cyano3DS source build (apply-cm*-device.sh before make)\n")
            put("etc/cyano3ds-installd-dexopt-root", "dexopt child runs as root\n")
            put("etc/permissions/platform.xml",
                '<permissions><group gid="1300" /></permissions>\n')
            put("etc/permissions/android.hardware.sensor.accelerometer.xml",
                '<permissions><feature name="android.hardware.sensor.accelerometer" /></permissions>\n')
            put("etc/permissions/android.hardware.sensor.gyroscope.xml",
                '<permissions><feature name="android.hardware.sensor.gyroscope" /></permissions>\n')
            put("etc/media_profiles.xml", "<MediaProfiles />\n")
            put("lib/libEGL.so", b"\x7fELF fake libEGL\n")
            put("lib/egl/libGLES_android.so", b"\x7fELF fake GLES_android\n")
            put("lib/hw/gralloc.default.so", b"\x7fELF fake gralloc\n")
            # The cm7 property set verify-system-img.py expects in /build.prop.
            put("build.prop", "".join(
                f"{k}={v}\n" for k, v in [
                    ("ro.product.model", "Nintendo 3DS"),
                    ("ro.product.brand", "nintendo"),
                    ("ro.product.name", "nintendo3ds"),
                    ("ro.product.device", "nintendo3ds"),
                    ("ro.product.board", "nintendo3ds"),
                    ("ro.product.manufacturer", "nintendo"),
                    ("ro.product.locale.language", "en"),
                    ("ro.product.locale.region", "US"),
                    ("ro.sf.lcd_density", "120"),
                    ("qemu.sf.lcd_density", "120"),
                    ("ro.opengles.version", "65536"),
                    ("ro.hardware", "nintendo3ds"),
                    ("ro.board.platform", "nintendo3ds"),
                    ("ro.telephony.default_network", "0"),
                    ("ro.com.google.locationfeatures", "0"),
                    ("ro.com.google.networklocation", "0"),
                    ("ro.kernel.android.checkjni", "0"),
                    ("ro.setupwizard.mode", "DISABLED"),
                    ("dalvik.vm.heapsize", "64m"),
                    ("dalvik.vm.heapgrowthlimit", "64m"),
                    ("dalvik.vm.dexopt-data-only", "1"),
                    ("dalvik.vm.stack-trace-file", "/data/anr/traces.txt"),
                    ("wifi.interface", "wlan0"),
                ]))
            put("xbin/su", b"\x7fELF fake su\n", 0o4755)
            put("lib/libcameraservice.so",
                b"\x7fELF fake libcameraservice /dev/ctr_cam N3DS_CAMERA_HAL rgb565\n")
            put("lib/hw/lights.nintendo3ds.so", b"\x7fELF fake lights\n")
            put("lib/hw/sensors.nintendo3ds.so", b"\x7fELF fake sensors\n")
            put("lib/hw/lights.ctr.so", b"\x7fELF fake lights\n")
            put("lib/hw/sensors.ctr.so", b"\x7fELF fake sensors\n")
            rmk = run(["fakeroot", "mke2fs", "-q", "-t", "ext4", "-O", "^has_journal",
                       "-b", "4096", "-L", "system", "-d", str(sysroot),
                       str(repo / "out/android/system.img"), "192M"], timeout=120)
            check(rmk.returncode == 0,
                  f"fixture system.img build failed: {rmk.stderr[:300]}")
            fresh_data_img(repo / "out/android/data.img")
            r = stage_card(None, "--with-android")
            check(r.returncode == 0,
                  f"mksd refused a marked source-built fixture image: {r.stderr[:400]}")
            check((out / "android/system.img").exists(),
                  "mksd did not stage the marked fixture image")

done()
