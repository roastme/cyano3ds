#!/usr/bin/env python3
"""3Beans boot-smoke helper checks: pinned emulator, synthetic rig, screenshot
booth marker and the verifier's pass/fail assertions (stdlib only)."""
import json
import struct
import zlib

from t3ds import *

CI = PORT / "ci"
check_shot = CI / "check_shot.py"
verify_smoke = CI / "verify-smoke.py"

for rel in ("boot-smoke-rig.sh", "make-smoke-card.sh", "boot-smoke.lua",
            "check_shot.py", "verify-smoke.py"):
    check((CI / rel).is_file(), f"port/ci/{rel} is missing")

# No local workstation paths or private boot ROM blobs in public helpers.
for f in sorted(CI.iterdir()) if CI.is_dir() else []:
    if not f.is_file():
        continue
    text = read(f)
    for bad in ("/media/", "/mnt/", "../3Beans", "boot9.bin.bak"):
        check(bad not in text, f"port/ci/{f.name} references local path {bad}")

for f in ("boot-smoke-rig.sh", "make-smoke-card.sh"):
    r = run(["bash", "-n", str(CI / f)])
    check(r.returncode == 0, f"port/ci/{f}: bash -n failed: {r.stderr.strip()}")

pins = read(PORT / "pins.sh")
check('THREE_BEANS_REPO_URL="https://github.com/roastme/3Beans.git"' in pins,
      "port/pins.sh: 3Beans fork URL is not pinned")
rig = read(CI / "boot-smoke-rig.sh")
check(". \"$PORT/pins.sh\"" in rig and "$THREE_BEANS_COMMIT" in rig,
      "boot-smoke-rig.sh does not use the pinned 3Beans commit")
check("0xEAFFFFFE" in rig and "0x20000" in rig,
      "boot-smoke-rig.sh must synthesize 64 KiB boot ROM fillers and a NAND")
check("0xE51FF004" in rig and "0x08000000" in rig,
      "boot-smoke-rig.sh boot9 must dispatch high vectors to 0x08000000")
check("make -C \"$SRC\" headless" in rig and "make -C \"$SRC\" test" in rig,
      "boot-smoke-rig.sh must build and self-test 3Beans headless")


def make_png(path, bottom_rgb, multi=False):
    """Write a 400x480 RGBA PNG with a black top screen and given bottom color.

    With ``multi``, vary the bottom-screen color across x to mimic a launcher.
    """
    w, h = 400, 480
    stride = w * 4
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        if y < h // 2:
            raw += bytes((0, 0, 0, 255)) * w
        elif multi:
            row = bytearray()
            for x in range(w):
                row += bytes(((bottom_rgb[0] + x) & 255,
                              (bottom_rgb[1] + x // 2) & 255, bottom_rgb[2], 255))
            raw += row
        else:
            raw += bytes(bottom_rgb + (255,)) * w

    def chunk(kind, data):
        return (struct.pack('>I', len(data)) + kind + data +
                struct.pack('>I', zlib.crc32(kind + data) & 0xFFFFFFFF))

    png = b'\x89PNG\r\n\x1a\n'
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(bytes(raw), 6))
    png += chunk(b'IEND', b'')
    path.write_bytes(png)


if check_shot.is_file() and verify_smoke.is_file():
    import tempfile
    with tempfile.TemporaryDirectory(prefix='boot-smoke-test-') as tmp:
        root = pathlib.Path(tmp)
        black = root / 'black.png'
        lit = root / 'lit.png'
        make_png(black, (0, 0, 0))
        make_png(lit, (220, 40, 30), multi=True)
        r = run([sys.executable, str(check_shot), str(black)])
        check(r.returncode == 1 and json.loads(r.stdout)['rendered'] is False,
              "check_shot.py accepted a black bottom screen")
        r = run([sys.executable, str(check_shot), str(lit)])
        stats = json.loads(r.stdout)
        check(r.returncode == 0 and stats['bottom_nonblack_pct'] > 50 and stats['launcher'],
              "check_shot.py rejected a rendered launcher screen")
        r = run([sys.executable, str(check_shot), '--launcher', str(black)])
        check(r.returncode == 1, "check_shot.py --launcher accepted a black bottom screen")

        card = root / 'card'
        logs = card / 'CYANO3DS'
        logs.mkdir(parents=True)
        shots = root / 'shots'
        shots.mkdir()
        (shots / 'launcher.png').write_bytes(lit.read_bytes())
        emulog = root / 'emu.log'
        emulog.write_text('[boot-smoke] done\nBOOT-SMOKE PASS\n')
        (logs / 'init.log').write_text(
            'SD card mounted from /dev/vda (writable)\n'
            'android-init is ALIVE (pid 372)\n'
            '--- Android 2.3.7 (CyanogenMod 7.2) handover ---\n'
            'sysmon: system_server pid 840 up\n')
        android_log = logs / 'android-log.txt'
        android_log.write_text(
            'PowerManagerService: bootCompleted\n'
            'BootReceiver: Got intent with action android.intent.action.MEDIA_MOUNTED\n'
            'MediaScannerService: start scanning volume external\n'
            'MediaScannerService: done scanning volume external\n')
        (logs / 'kmsg.log').write_text('Booting Linux\n')
        summary = root / 'summary.txt'
        cmd = [sys.executable, str(verify_smoke), '--card', str(card),
               '--shots', str(shots), '--emulog', str(emulog),
               '--flavor', 'cm7', '--summary', str(summary)]
        r = run(cmd)
        check(r.returncode == 0 and '-> PASS' in read(summary),
              f"verify-smoke.py rejected a good boot: {r.stdout} {r.stderr}")
        android_log.write_text('ActivityManager: Starting: Intent { cat=[HOME] }\n')
        r = run(cmd)
        check(r.returncode == 1 and 'FAIL framework boot completed' in read(summary),
              "verify-smoke.py accepted a boot with no framework completion marker")
        android_log.write_text('PowerManagerService: bootCompleted\n')
        r = run(cmd)
        check(r.returncode == 1 and 'FAIL external media scan ran' in read(summary),
              "verify-smoke.py accepted a boot with no external media scan")

done()
