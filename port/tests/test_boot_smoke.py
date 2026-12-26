#!/usr/bin/env python3
"""3Beans boot-smoke helper checks: pinned emulator, synthetic rig, screenshot
booth marker and the verifier's pass/fail assertions (stdlib only)."""
import json
import shutil
import struct
import zlib

from t3ds import *

CI = PORT / "ci"
sys.path.insert(0, str(CI))
import ocr_top
check_shot = CI / "check_shot.py"
verify_smoke = CI / "verify-smoke.py"

for rel in ("boot-smoke-rig.sh", "make-smoke-card.sh", "make-smoke-sd.sh",
            "boot-smoke.lua", "check_shot.py", "ocr_top.py", "verify-smoke.py"):
    check((CI / rel).is_file(), f"port/ci/{rel} is missing")

# No local workstation paths or private boot ROM blobs in public helpers.
for f in sorted(CI.iterdir()) if CI.is_dir() else []:
    if not f.is_file():
        continue
    text = read(f)
    for bad in ("/media/", "/mnt/", "../3Beans", "boot9.bin.bak"):
        check(bad not in text, f"port/ci/{f.name} references local path {bad}")

for f in ("boot-smoke-rig.sh", "make-smoke-card.sh", "make-smoke-sd.sh"):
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
check("-DLOG_LEVEL=3" in rig,
      "boot-smoke-rig.sh must build 3Beans with LOG_LEVEL=3 for SD/PXI diagnostics")
sd_helper = read(CI / "make-smoke-sd.sh")
check("--extract" in sd_helper and "mkfs.vfat" in sd_helper,
      "make-smoke-sd.sh must build a FAT32 image and extract guest logs")


def make_png(path, bottom_rgb, multi=False, top_lines=()):
    """Write a 400x480 RGBA PNG with given bottom color and optional top text.

    With ``multi``, vary the bottom-screen color across x to mimic a launcher.
    ``top_lines`` entries are rendered with Linux's VGA8x8 font (font8x8.h).
    """
    w, h = 400, 480
    stride = w * 4
    font = ocr_top.load_font() if top_lines else None
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        if y < h // 2:
            row = bytearray(bytes((0, 0, 0, 255)) * w)
            ty, gy = divmod(y, 8)
            if ty < len(top_lines):
                for gx, ch in enumerate(top_lines[ty][:50]):
                    bits = font[ord(ch)][gy] if 32 <= ord(ch) < 127 else 0
                    for c in range(8):
                        if bits & (0x80 >> c):
                            off = (gx * 8 + c) * 4
                            row[off:off + 3] = bytes((255, 255, 255))
            raw += row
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

        # Top-screen console OCR: a refusal banner must be decoded and reported
        # even when the SD card logs are empty.
        refusal = root / 'refusal.png'
        banner = ('candidate block devices:', 'SD device: none',
                  'ext4 partition: none (FAT-only boot)', 'powering off in 20 s')
        make_png(refusal, (0, 0, 0), top_lines=banner)
        decoded = ocr_top.top_text(refusal)
        check(all(line in decoded for line in banner),
              f"ocr_top.py failed to decode top-screen refusal console: {decoded!r}")
        (shots / 'final.png').write_bytes(refusal.read_bytes())
        (shots / 'launcher.png').unlink()
        r = run(cmd)
        check(r.returncode == 1 and 'FAIL guest SD card enumerated' in read(summary)
              and 'SD device: none' in read(summary),
              "verify-smoke.py did not surface the top-screen SD refusal banner")
        check((shots / 'top-console.txt').is_file(),
              "verify-smoke.py did not write top-console.txt")

        # A missing emulator log (earlier step failed) must not crash the
        # verifier; it must still write the summary and fail cleanly.
        emulog.unlink()
        summary.unlink()
        r = run(cmd)
        check(r.returncode == 1 and summary.is_file()
              and 'FAIL emulator reported boot marker' in read(summary),
              "verify-smoke.py crashed or skipped summary when emulog was missing")
        emulog.write_text('[boot-smoke] done\nBOOT-SMOKE PASS\n')

        # A truncated PNG must be reported cleanly (not struct.error), and
        # failed OCR must never let the SD check pass without a decoded console.
        truncated = root / 'truncated.png'
        truncated.write_bytes(lit.read_bytes()[:24])
        r = run([sys.executable, str(check_shot), str(truncated)])
        check(r.returncode == 2 and 'struct.error' not in r.stderr
              and 'truncated' in r.stderr,
              f"check_shot.py mishandled a truncated PNG: {r.stderr.strip()}")
        (shots / 'final.png').write_bytes(truncated.read_bytes())
        r = run(cmd)
        summary_text = read(summary) if summary.is_file() else ''
        check(r.returncode == 1
              and 'FAIL top-screen OCR succeeded' in summary_text
              and 'FAIL guest SD card enumerated' in summary_text,
              "verify-smoke.py passed SD check on an undecoded top screen")

        # FAT32 SD image helper (build + guest log extraction), when tools exist.
        if all(shutil.which(t) for t in ('mkfs.vfat', 'mcopy', 'mdir', 'truncate')):
            fixture = root / 'sd-card'
            (fixture / 'CYANO3DS').mkdir(parents=True)
            (fixture / 'CYANO3DS' / 'allow-fat-boot').write_bytes(b'')
            (fixture / 'Cyano3DS.firm').write_bytes(b'FIRM')
            img = root / 'sd.img'
            helper = CI / 'make-smoke-sd.sh'
            r = run(['bash', str(helper), '--card', str(fixture),
                     '--img', str(img), '--mib', '16'])
            check(r.returncode == 0, f"make-smoke-sd.sh failed to build image: {r.stderr.strip()}")
            guest_log = root / 'guest.log'
            guest_log.write_text('guest wrote this\n')
            r = run(['mcopy', '-i', str(img), str(guest_log), '::CYANO3DS/init.log'])
            check(r.returncode == 0, f"mcopy into SD image failed: {r.stderr.strip()}")
            out = root / 'extracted'
            r = run(['bash', str(helper), '--img', str(img), '--extract', str(out)])
            check(r.returncode == 0 and
                  (out / 'CYANO3DS' / 'init.log').read_text() == 'guest wrote this\n',
                  "make-smoke-sd.sh --extract did not recover guest logs")

done()
