#!/usr/bin/env python3
"""Assert Cyano3DS reached a real Android boot in a 3Beans headless smoke run.

Checks the committed virtual-SD card logs and the captured launcher screenshot,
then writes a compact human-readable summary.  A boot that only loaded the
FIRM/kernel, hit the touch-calibration screen, or stalled before system_server
fails here.  The optional sysmon BOOT-OK.txt marker (present when the framework
logs "system ready!") is recorded in the summary when available.
"""
import argparse
from pathlib import Path
import struct
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_shot import bottom_stats
from ocr_top import top_text

FLAVORS = {
    'cm7': ('Android 2.3', 'CyanogenMod 7'),
    'cm6': ('Android 2.2', 'CyanogenMod 6'),
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--card', required=True, help='committed card directory')
    ap.add_argument('--shots', required=True, help='screenshot directory')
    ap.add_argument('--emulog', required=True, help='3Beans stdout/stderr log')
    ap.add_argument('--flavor', required=True, choices=FLAVORS)
    ap.add_argument('--summary', required=True, help='output summary text file')
    args = ap.parse_args()

    android_version, flavor_name = FLAVORS[args.flavor]
    card = Path(args.card)
    logs = card / 'CYANO3DS'
    shots = Path(args.shots)
    emulog_path = Path(args.emulog)
    emulog = emulog_path.read_text(errors='replace') if emulog_path.is_file() else ''
    checks = []

    def check(label, ok, detail=''):
        checks.append((label, bool(ok), detail))
        print(f'{"PASS" if ok else "FAIL"}: {label}' + (f' -- {detail}' if detail else ''))

    init_log = (logs / 'init.log').read_text(errors='replace') if (logs / 'init.log').is_file() else ''
    android_log = (logs / 'android-log.txt').read_text(errors='replace') if (logs / 'android-log.txt').is_file() else ''
    kmsg_log = (logs / 'kmsg.log').read_text(errors='replace') if (logs / 'kmsg.log').is_file() else ''
    marker = (logs / 'BOOT-OK.txt').read_text(errors='replace') if (logs / 'BOOT-OK.txt').is_file() else ''

    # CM7 canary framework logs "bootCompleted"; some CM6/older builds also log
    # "system ready!", which sysmon turns into CYANO3DS/BOOT-OK.txt.
    boot_done = ('PowerManagerService: bootCompleted' in android_log or
                 'PowerManagerService: system ready!' in android_log)
    # The card is mounted by the bring-up init before Android starts, so
    # MountService never emits ACTION_MEDIA_MOUNTED itself.  init.rc's
    # media_mounted oneshot must broadcast it after boot completion;
    # without that external scan the Music and Gallery libraries stay empty
    # (issue #6) even though the SD card is mounted and writable.
    external_scan = 'MediaScannerService: start scanning volume external' in android_log

    check('emulator reported boot marker', 'BOOT-SMOKE PASS' in emulog,
          f'no emulator log at {emulog_path}' if not emulog_path.is_file() else '')
    check('guest init.log written', bool(init_log), f'{len(init_log)} bytes')
    check(f'guest is {android_version}', android_version in init_log,
          'matching Android version string in init.log')
    check('android-init alive', 'android-init is ALIVE' in init_log)
    check('system_server started', 'sysmon: system_server pid' in init_log)
    check('framework boot completed', boot_done,
          f'android-log.txt {len(android_log)} bytes')
    check('external media scan ran', external_scan,
          'MEDIA_MOUNTED broadcast scanned external storage' if external_scan else
          'no external volume scan in android-log.txt')
    check('kernel log written', bool(kmsg_log), f'{len(kmsg_log)} bytes')
    check('no kernel panic in kmsg.log', 'Kernel panic' not in kmsg_log)

    pngs = sorted(shots.glob('*.png'))
    check('screenshots captured', bool(pngs), f'{len(pngs)} PNG(s)')
    final = None
    for name in ('launcher.png', 'final.png'):
        if (shots / name).is_file():
            final = shots / name
            break
    if final is None and pngs:
        final = pngs[-1]
    console = ''
    ocr_ok = False
    if final is not None:
        try:
            stats = bottom_stats(final)
            check('bottom screen shows launcher', stats['launcher'],
                  f"{final.name}: {stats['bottom_nonblack_pct']}% non-black, "
                  f"{stats['bottom_colors']} colors")
        except (OSError, ValueError, struct.error, zlib.error) as e:
            check('bottom screen shows launcher', False, str(e))
        try:
            console = top_text(final)
            (shots / 'top-console.txt').write_text(console + ('\n' if console else ''))
            ocr_ok = True
        except (OSError, ValueError, struct.error, zlib.error, KeyError) as e:
            console = f'top-screen OCR failed: {e}'
    else:
        check('bottom screen shows launcher', False, 'no screenshot')

    check('top-screen OCR succeeded', ocr_ok,
          '' if ocr_ok else console or 'no decoded top-screen console')

    # The top-screen console is the only log when the guest never mounted the
    # SD card; surface its refusal banner explicitly instead of only reporting
    # empty init.log / kmsg.log.  Never pass this check on an undecoded console.
    refused = ('SD device: none' in console or 'boot refused' in console or
               'powering off in 20 s' in console)
    check('guest SD card enumerated', ocr_ok and not refused,
          'top-screen console reports no SD device' if refused else
          ('top-screen OCR failed' if not ocr_ok else
           ('see top-console.txt' if console else 'top screen blank')))

    ok = all(passed for _, passed, _ in checks)
    lines = [
        f'Cyano3DS boot smoke: {flavor_name} ({args.flavor}) -> {"PASS" if ok else "FAIL"}',
        f'card: {card}',
        f'screenshots: {len(pngs)}',
        f'init.log: {len(init_log)} bytes, android-log.txt: {len(android_log)} bytes, '
        f'kmsg.log: {len(kmsg_log)} bytes',
        f'BOOT-OK.txt: {marker.strip() or "(not emitted by this framework)"}',
        '',
    ]
    lines += [f'{"PASS" if passed else "FAIL"} {label}: {detail}' for label, passed, detail in checks]
    lines += ['', f'top-screen console (VGA8x8 OCR from {final.name if final else "none"}):']
    lines += [line for line in console.splitlines()[-30:] if line.strip()] or ['(blank)']
    summary = Path(args.summary)
    summary.parent.mkdir(parents=True, exist_ok=True)
    summary.write_text('\n'.join(lines) + '\n')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
