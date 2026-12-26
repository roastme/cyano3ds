# Headless boot smoke CI (3Beans)

`.github/workflows/boot-smoke.yml` boots CI-built canary cards in a pinned
[3Beans](https://github.com/roastme/3Beans) headless build and asserts that both
CM7 and CM6 reach Android's `system ready!` state. It publishes only logs,
screenshots and a summary as Actions artifacts — no releases, tags or pushes.

## Triggers

- `workflow_run` on successful completion of **Canary zips**: automatically
  boots both flavors from that run's `canary-zips-*` artifact.
- `workflow_dispatch` (from any branch, including a pushed public patch branch):
  optionally pass `canary_run_id` (blank = latest successful `Canary zips` run),
  `flavor` (`both`, `cm7`, `cm6`) and `max_frames`.

The workflow downloads the canary artifact by run ID (`actions: read`), verifies
its `SHA256SUMS`, extracts the requested flavor zip, and stages it as an SD-card
folder with the documented bring-up flags `CYANO3DS/allow-fat-boot` (FAT-only
boot, no ext4 partition needed) and `CYANO3DS/nopredexopt` (skip the cold
pre-dexopt pass). CM7 boots as New 3DS (`--system-type 2`, KTR DTB); CM6 as Old
3DS (`--system-type 1`, CTR DTB).

## Synthetic boot-ROM rig

No Nintendo boot ROM dumps are used or stored in CI. `port/ci/boot-smoke-rig.sh`
clones `roastme/3Beans` at `THREE_BEANS_COMMIT` from `port/pins.sh`, builds
`make headless` and runs `make test`, then synthesizes:

- `boot9.bin` (64 KiB): ARM9 high-vector exception dispatcher forwarding to the
  ARM9 RAM vector table at `0x08000000` (required by `arm9linuxfw`'s IRQ/FIQ
  and SD/PXI handling); all other bytes are branch-to-self filler.
- `boot11.bin` (64 KiB): branch-to-self (`0xEAFFFFFE`) filler; the direct FIRM
  handoff supplies its own ARM11 secondary-core standby stub.
- `nand.bin` (128 KiB): zero-filled NAND backing for the CID/OTP reads.

3Beans' direct homebrew FIRM handoff (`--firm`) skips boot-ROM execution, so no
boot-ROM code is required beyond the ARM9 exception vectors.

## Boot driver and assertions

`port/ci/boot-smoke.lua` runs `emu:start()` and advances frames up to
`MAX_FRAMES` (also bounded by `--timeout 2400`), capturing periodic screenshots.
When `port/ci/check_shot.py --launcher` sees a full launcher frame it saves
`launcher.png` and continues for `POST_VISUAL_FRAMES` (default 2400, ~40 guest
seconds) so sysmon has time to write `CYANO3DS/BOOT-OK.txt` before
`--sd-commit` mirrors the guest-written virtual SD overlay back to the host card
folder. All card logs survive the run even on failure.

`port/ci/verify-smoke.py` then asserts:

- `BOOT-SMOKE PASS` from the Lua driver,
- `CYANO3DS/init.log`: Android version, `android-init is ALIVE`, and
  `sysmon: system_server pid ... up`,
- framework boot completion in `CYANO3DS/android-log.txt`:
  `PowerManagerService: bootCompleted` (CM7 canary) or
  `PowerManagerService: system ready!` (CM6 / builds that emit sysmon BOOT-OK),
- `CYANO3DS/kmsg.log` written and no `Kernel panic`,
- `launcher.png` (or the latest screenshot) showing a fully rendered bottom
  screen (>5% non-black and >16 colors, not just the early touch-calibration
  targets).

`CYANO3DS/BOOT-OK.txt` / `sysmon: BOOT-OK` are recorded in the summary when the
framework emits `system ready!`, but are not required because the current CM7
canary framework logs `bootCompleted` instead.

Evidence is uploaded as `boot-smoke-<flavor>-<canary-run-id>-<run-number>`
(14-day retention): console log, summary, screenshots and `CYANO3DS/*.log|txt`.

## Local dry run

The rig helper works standalone (it needs `git`, `make`, `g++`, `python3`):

```bash
bash port/ci/boot-smoke-rig.sh "$(mktemp -d)"
```

The full boot additionally needs a canary zip's `SHA256SUMS` and a 3Beans
headless binary; the workflow is the supported way to run it end to end.
