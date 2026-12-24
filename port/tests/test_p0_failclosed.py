#!/usr/bin/env python3
"""P0 fail-closed fixes from the improvement audit.

Boot probes that could hang before Android starts are timeout-bounded
and the hardware inventory is diag-only; Android init's exit status is
its own (wrapper subshell + fifo, not tee's); the FAT-only /data saver
syncs before tarring and the pre-suspend hook out-waits it (then kills it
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

hook = heredoc(init, "presuspend")
check(hook is not None and "[ $i -lt 120 ]" in hook and "kill -9 $pid" in hook,
      "/bin/presuspend does not out-wait then kill the saver")
check(hook is not None and "/bin/dataflush presuspend" in hook,
      "/bin/presuspend does not save /data with the presuspend reason")
check('for f in kmsg.log android-log.txt' in hook and
      'mv -f /mnt/sd/CYANO3DS/.$f.tmp /mnt/sd/CYANO3DS/$f' in hook,
      "/bin/presuspend does not flush the logs to the card with tmp+rename")
check("/bin/presuspend" in init and "presuspend_hook" in init,
      "the generic pre-suspend hook is not wired into the lid driver's presuspend_hook")
check("lid-sleep-hook" not in init and "sleep_hook" not in init,
      "the old lid sleep hook name is still referenced in /init")
check("sleep_on_close" in init and "lid_enabled" in init and
      "POWER_MODE" in init,
      "init does not wire switchable legacy sleep_on_close / android lid_enabled")

# Final shutdown from Android's power menu: flush + sync + poweroff, with no
# duplicate ACTION_SHUTDOWN broadcast / process-kill loop (Android does those).
pre = heredoc(init, "pre-shutdown")
check(pre is not None and "/bin/dataflush shutdown" in pre and "sync" in pre and
      "poweroff -f" in pre,
      "/bin/pre-shutdown does not flush /data, sync and power off")
check(pre is not None and "ACTION_SHUTDOWN" not in pre and "kill -" not in pre,
      "/bin/pre-shutdown still broadcasts/kills like the legacy shutdown helper")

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
        hp = td / "presuspend"
        hp.write_text(body)
        t0 = time.time()
        r = run(["busybox", "sh", str(hp)], timeout=30)
        check(r.returncode == 0, f"presuspend failed: {r.stderr[:200]}")
        check(time.time() - t0 >= 3 and marker.exists(),
              "presuspend did not wait for the saver to finish")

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

# CM6: Dalvik JIT must stay off: WITH_JIT:=false in the device BoardConfig
# (Froyo otherwise defaults it to true) and an interpreter execution-mode
# property in the product/system.prop, enforced by build + image verify.
_cm6_board = read(PORT / "userland/device-cm6/ctr/BoardConfig.mk")
_cm6_mk = read(PORT / "userland/device-cm6/ctr/ctr.mk")
_cm6_sysprop = read(PORT / "userland/device-cm6/ctr/system.prop")
check(re.search(r"(?m)^WITH_JIT[ \t]*:=[ \t]*false[ \t]*$", _cm6_board),
      "CM6 BoardConfig.mk does not set WITH_JIT := false")
for _where, _text in (("ctr.mk", _cm6_mk), ("system.prop", _cm6_sysprop)):
    check("dalvik.vm.execution-mode=int:fast" in _text,
          f"CM6 {_where} does not disable the Dalvik JIT at runtime")
check("dalvik.vm.execution-mode=int:fast" in read(SCRIPTS / "build-cm6-source.sh")
      and "dalvik.vm.execution-mode" in read(SCRIPTS / "verify-system-img.py"),
      "CM6 build/image verification does not gate dalvik.vm.execution-mode")

# CM6 camera profiles: Froyo keeps all ImageEncoding tags in one global
# vector (exactly 3) and exposes one camera, unlike CM7's per-camera two-
# camera file.  The device tree, initramfs and verifiers must all select it.
_cm6_mp = read(PORT / "userland/device-cm6/ctr/media_profiles.xml")
_cm7_mp = read(PORT / "userland/device/nintendo3ds/media_profiles.xml")
check(len(re.findall(r"<CamcorderProfiles\b", _cm6_mp)) == 1
      and len(re.findall(r"<ImageEncoding\b", _cm6_mp)) == 3,
      "CM6 media_profiles.xml must have 1 CamcorderProfiles and 3 ImageEncoding tags")
check(len(re.findall(r"<CamcorderProfiles\b", _cm7_mp)) == 2
      and len(re.findall(r"<ImageEncoding\b", _cm7_mp)) == 6,
      "CM7 media_profiles.xml must keep 2 CamcorderProfiles (3 levels each)")
_cm6_apply = read(SCRIPTS / "apply-cm6-device.sh")
check("cp \"$REPO/port/userland/device/nintendo3ds/media_profiles.xml\"" not in _cm6_apply,
      "apply-cm6-device.sh still overwrites CM6 media_profiles with the CM7 file")
check('cm6|froyo)' in read(SCRIPTS / "mkinitramfs.sh")
      and "device-cm6/ctr/media_profiles.xml" in read(SCRIPTS / "mkinitramfs.sh"),
      "mkinitramfs.sh does not select the CM6 media_profiles for cm6/froyo")
check("n_enc != 3" in read(SCRIPTS / "build-cm6-source.sh")
      and "n_enc != 3" in read(SCRIPTS / "verify-system-img.py"),
      "CM6 build/image verification does not gate the Froyo media_profiles count")


def code_only(text):
    return "\n".join(
        ln for ln in text.splitlines() if not ln.strip().startswith("#"))


packaging = {}
for _name in ("mksd.sh", "build-cm6-source.sh", "build-cm7-source.sh"):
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
        (out / "android/apklib").mkdir(parents=True)
        (out / "android/apklib/keep.so").write_bytes(b"stale runtime lib")
        (out / "android/data").mkdir()
        (out / "android/data/keep.txt").write_text("stale runtime data")
        (out / "android/system.img").write_bytes(b"stale image")
        (out / "installer").mkdir()
        (out / "installer/keep.me").write_text("not mksd's")
        (out / "ANDROID-3DS-README.txt").write_text("previous card staging\n")

        def mksd_at(outdir, dstdir, env=None, *args):
            e = dict(os.environ)
            if env:
                e.update(env)
            return subprocess.run(
                ["bash", str(repo / "port/scripts/mksd.sh"), str(outdir),
                 f"--dist={dstdir}", *args],
                capture_output=True, text=True, env=e)

        def stage_card(env=None, *args):
            return mksd_at(out, dist, env, *args)

        # Clean staging: stale other-flavor DTB and image gone, foreign
        # files/runtime dirs untouched, this flavor's files present.
        r = stage_card()
        check(r.returncode == 0, f"mksd clean staging failed: {r.stderr[:300]}")
        check(not (out / "linux/nintendo3ds_ctr.dtb").exists() and
              (out / "linux/nintendo3ds_ktr.dtb").exists(),
              "mksd kept the stale other-flavor DTB")
        check(not (out / "android/system.img").exists(),
              "mksd kept a stale android image")
        check((out / "installer/keep.me").exists(),
              "mksd cleaned a directory it does not own")
        check((out / "android/apklib/keep.so").exists() and
              (out / "android/data/keep.txt").exists(),
              "mksd removed runtime android/{apklib,data} directories")

        # Unknown/mistyped flavors must fail (never fall back to cm7) and
        # must leave the previous staging tree untouched.
        readme_before = (out / "ANDROID-3DS-README.txt").read_text()
        for bad in ("CM6", "cm10", "froyo2"):
            r = stage_card({"ANDROID_FLAVOR": bad})
            check(r.returncode != 0,
                  f"mksd accepted unknown ANDROID_FLAVOR={bad!r} (rc=0)")
            check("ANDROID_FLAVOR" in (r.stderr + r.stdout) or
                  "unknown" in (r.stderr + r.stdout).lower(),
                  f"mksd unknown-flavor error unclear for {bad!r}: "
                  f"{(r.stderr + r.stdout)[:200]}")
            check((out / "linux/nintendo3ds_ktr.dtb").exists() and
                  (out / "ANDROID-3DS-README.txt").read_text() == readme_before,
                  f"mksd touched staging tree on unknown flavor {bad!r}")

        # A legacy alias is normalized instead of being accepted and then
        # rejected by the canonical FIRM/INIT self-check.
        r = stage_card({"ANDROID_FLAVOR": "gingerbread"})
        check(r.returncode == 0,
              f"mksd gingerbread alias failed: {r.stderr[:300]}")
        check("Android 2.3.7" in
              (out / "ANDROID-3DS-README.txt").read_text(),
              "mksd gingerbread alias did not stage a canonical cm7 card")

        # Helper: build a tiny dist dir with a given initramfs init text.
        def make_dist(name, init_text, firm_bytes,
                      dtb="nintendo3ds_ktr.dtb"):
            d = td / name
            (d / "root").mkdir(parents=True)
            (d / "root/init").write_text(init_text)
            for f in ("zImage", dtb):
                (d / f).write_bytes(b"x")
            (d / "arm9linuxfw.bin").write_bytes(b"a")
            (d / "Cyano3DS.firm").write_bytes(firm_bytes)
            rr = subprocess.run(
                "cd root && find . -name init | cpio -o -H newc "
                "2>/dev/null | gzip > ../initramfs.cpio.gz",
                shell=True, cwd=d, capture_output=True, text=True)
            check(rr.returncode == 0 and
                  (d / "initramfs.cpio.gz").stat().st_size > 0,
                  f"make_dist({name}) failed: {rr.stderr[:200]}")
            return d

        # A truncated/foreign initramfs without an 'Android X.Y' marker must
        # fail with a clear error (not die silently in set -e command
        # substitution) and leave the previous staging tree alone.
        dist_bad = make_dist("dist-badinit", "#!/bin/sh\nsay bring-up only\n",
                             b"x linux/nintendo3ds_ktr.dtb y")
        r = mksd_at(out, dist_bad)
        check(r.returncode != 0,
              "mksd accepted an initramfs without an Android version marker")
        check(bool((r.stderr + r.stdout).strip()) and
              "Android" in (r.stderr + r.stdout),
              "mksd failed silently/unclearly on a markerless initramfs: "
              f"stderr={r.stderr[:200]!r}")
        check((out / "linux/nintendo3ds_ktr.dtb").exists() and
              (out / "ANDROID-3DS-README.txt").read_text() == readme_before,
              "mksd touched the previous staging tree on a bad initramfs")

        # froyo -> cm6 alias: stages the CM6 card layout (CTR DTB, cm6
        # images) instead of quietly using the cm7 IMG_DIR.
        dist6 = make_dist("dist6", "#!/bin/sh\n"
                          "say Android 2.2 (CyanogenMod 6) bring-up\n",
                          b"x linux/nintendo3ds_ctr.dtb y",
                          dtb="nintendo3ds_ctr.dtb")
        out6 = td / "card6"
        r = mksd_at(out6, dist6,
                    {"ANDROID_FLAVOR": "froyo",
                     "ALLOW_EMPTY_ANDROID": "1"}, "--with-android")
        check(r.returncode == 0,
              f"mksd froyo alias failed: {r.stderr[:300]}")
        check((out6 / "linux/nintendo3ds_ctr.dtb").exists() and
              (out6 / "android/system.img").exists() and
              "Android 2.2" in (out6 / "ANDROID-3DS-README.txt").read_text(),
              "mksd froyo alias did not stage a canonical cm6 card")

        # Refuse a non-staging directory that does not carry our README or
        # partial-run marker; it could be a build tree.
        other = td / "not-staging"
        (other / "linux").mkdir(parents=True)
        (other / "linux/important").write_text("keep me")
        r = mksd_at(other, dist)
        check(r.returncode != 0,
              "mksd cleaned a non-empty directory with no staging marker")
        check((other / "linux/important").exists(),
              "mksd deleted files from a non-staging directory")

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

            # Missing data.img with --with-android must fail in the
            # pre-check, before the clean: the previous card tree and its
            # staged images stay intact (no half-staged card).
            old_z = (out / "linux/zImage").read_bytes()
            old_sys = (out / "android/system.img").stat()
            old_data = (out / "android/data.img").stat()
            (repo / "out/android/data.img").unlink()
            r = stage_card(None, "--with-android")
            check(r.returncode != 0,
                  "mksd staged --with-android without data.img")
            check("data.img" in (r.stderr + r.stdout) or
                  "missing" in (r.stderr + r.stdout).lower(),
                  f"mksd missing-data error unclear: {r.stderr[:200]}")
            check((out / "linux/zImage").exists() and
                  (out / "linux/zImage").read_bytes() == old_z and
                  (out / "android/system.img").exists() and
                  (out / "android/system.img").stat().st_size == old_sys.st_size and
                  (out / "android/data.img").exists() and
                  (out / "android/data.img").stat().st_size == old_data.st_size,
                  "mksd wiped/partial-staged the old card before failing on "
                  "missing data.img")
            fresh_data_img(repo / "out/android/data.img")

            # Refuse to clean the build output directories themselves:
            # `mksd.sh out` must not delete out/android (the CM7 images),
            # and `mksd.sh out/cm6` must not delete out/cm6/android.
            (repo / "out/linux").mkdir(parents=True, exist_ok=True)
            (repo / "out/linux/keep.out").write_text("build output")
            out_sys_stat = (repo / "out/android/system.img").stat()
            r = mksd_at(repo / "out", dist, None, "--with-android")
            check(r.returncode != 0,
                  "mksd accepted the build output root out/ as staging dir")
            check("refusing" in (r.stderr + r.stdout).lower(),
                  f"mksd build-root refusal message unclear: {r.stderr[:200]}")
            check((repo / "out/android/system.img").exists() and
                  (repo / "out/android/system.img").stat().st_size == out_sys_stat.st_size and
                  (repo / "out/linux/keep.out").exists(),
                  "mksd deleted content from the build output root out/")
            (repo / "out/cm6/android").mkdir(parents=True, exist_ok=True)
            (repo / "out/cm6/android/system.img").write_bytes(b"cm6 package image")
            r = mksd_at(repo / "out/cm6", dist)
            check(r.returncode != 0,
                  "mksd accepted out/cm6 (CM6 package dir) as staging dir")
            check((repo / "out/cm6/android/system.img").read_bytes() ==
                  b"cm6 package image",
                  "mksd deleted content from the CM6 package dir out/cm6")

done()
