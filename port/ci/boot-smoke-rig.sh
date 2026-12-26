#!/bin/bash
# boot-smoke-rig.sh - build the pinned 3Beans headless emulator and a synthetic
# boot-ROM/NAND rig for Cyano3DS CI boot smoke tests.
#
# Usage: boot-smoke-rig.sh [work-dir]
#        default: "$RUNNER_TEMP/boot-smoke"
#
# This never uses Nintendo boot ROM blobs. 3Beans' direct homebrew FIRM handoff
# (--firm) skips boot9/boot11 execution, but arm9linuxfw / firm_linux_loader
# enable ARM9 high vectors and rely on boot9's exception dispatcher to reach
# their RAM vector table at 0x08000000 (IRQ/FIQ drive SD/PXI traffic).  So the
# synthetic boot9 implements just that 6-vector dispatcher; the remaining bytes,
# all of boot11, and the zero-filled NAND backing are synthetic filler.
#
# Outputs:
#   <work-dir>/3Beans/3beans-headless   headless emulator binary (LOG_LEVEL=3)
#   <work-dir>/rig/boot9.bin            64 KiB synthetic ARM9 boot ROM
#   <work-dir>/rig/boot11.bin           64 KiB synthetic ARM11 boot ROM
#   <work-dir>/rig/nand.bin             128 KiB synthetic NAND
#
# 3Beans' Makefile hardcodes -DLOG_LEVEL=0, which compiles out LOG_CRIT/WARN/INFO
# (defines.h enables them at LOG_LEVEL 1/2/3).  Override ARGS/CARGS (keeping the
# Makefile's base flags) with -DLOG_LEVEL=3 so virtual-SD, SDMMC and PXI
# diagnostics reach 3beans-console.log in CI.

set -euo pipefail

PORT="$(cd "$(dirname "$0")/.." && pwd)"
. "$PORT/pins.sh"

WORK="${1:-${RUNNER_TEMP:-/tmp}/boot-smoke}"
SRC="$WORK/3Beans"
RIG="$WORK/rig"

die() { printf 'FATAL: %s\n' "$*" >&2; exit 1; }
say() { printf '\n==> %s %s\n' "$(date -u +%FT%TZ)" "$*"; }

command -v git >/dev/null || die "git is required"
command -v make >/dev/null || die "make is required"
command -v g++ >/dev/null || die "g++ is required"
command -v python3 >/dev/null || die "python3 is required"

mkdir -p "$WORK" "$RIG"

say "checkout 3Beans headless at $THREE_BEANS_COMMIT"
if [ ! -d "$SRC/.git" ]; then
	git clone --quiet "$THREE_BEANS_REPO_URL" "$SRC" || die "git clone $THREE_BEANS_REPO_URL failed"
fi
# The pin lives on the public branch; fetch it explicitly so a pinned commit
# that is not on the default branch is still reachable.
git -C "$SRC" fetch --quiet "$THREE_BEANS_REPO_URL" public \
	|| die "git fetch $THREE_BEANS_REPO_URL public failed"
git -C "$SRC" checkout --quiet --detach "$THREE_BEANS_COMMIT" \
	|| die "cannot check out 3Beans at $THREE_BEANS_COMMIT"
[ "$(git -C "$SRC" rev-parse HEAD)" = "$THREE_BEANS_COMMIT" ] \
	|| die "3Beans checkout is not at $THREE_BEANS_COMMIT"

say "build 3Beans headless (make headless + make test; LOG_LEVEL=3)"
# Makefile ARGS/CARGS defaults are -O3 -flto -std=c++11 -DLOG_LEVEL=0
# (+ -no-pie on Linux). Keep those flags and only raise the log level.
LOG_MAKE_VARS=(ARGS='-O3 -flto -std=c++11 -no-pie -DLOG_LEVEL=3'
               CARGS='-O3 -flto -DLOG_LEVEL=3')
make -C "$SRC" headless "${LOG_MAKE_VARS[@]}" "-j$(nproc)" \
	|| die "make headless failed"
make -C "$SRC" test "${LOG_MAKE_VARS[@]}" \
	|| die "3Beans self-tests failed"
[ -x "$SRC/3beans-headless" ] || die "3beans-headless was not produced"

say "create synthetic boot ROMs and NAND (no Nintendo blobs)"
python3 - "$RIG" <<'PY'
import struct
import sys
from pathlib import Path

rig = Path(sys.argv[1])
spin = 0xEAFFFFFE  # ARM branch-to-self filler (3Beans scripting test convention)
# Zero-fill boot9: spin filler in unused high-vector slots wedges ARM9 if an
# unexpected exception lands there, leaving the SD/PXI bridge silent.  Only the
# reset (0x00) and reserved (0x14) vectors spin; unused slots fall through to
# the dispatcher stubs.  This matches the locally proven zero-filled dispatcher.
boot9 = bytearray(0x10000)
boot11 = bytearray(struct.pack('<I', spin) * (0x10000 // 4))
assert len(boot9) == len(boot11) == 65536
struct.pack_into('<I', boot9, 0x00, spin)
struct.pack_into('<I', boot9, 0x14, spin)

# ARM9 high vectors (0xFFFF0000..0xFFFF001C) forward exceptions into the RAM
# vector table at 0x08000000: undef=0x18, svc=0x10, pabt=0x20, dabt=0x28,
# irq=0x00, fiq=0x08.  Each vector branches to a two-word stub so its literal
# load cannot overlap the next vector.  0xE51FF004 is `ldr pc, [pc, #-4]`.
targets = {0x04: 0x08000018, 0x08: 0x08000010, 0x0C: 0x08000020,
           0x10: 0x08000028, 0x18: 0x08000000, 0x1C: 0x08000008}
stub = 0x40
for vec, target in targets.items():
    imm = (stub - vec - 8) // 4
    assert 0 <= imm < (1 << 24)
    struct.pack_into('<I', boot9, vec, 0xEA000000 | imm)
    struct.pack_into('<II', boot9, stub, 0xE51FF004, target)
    stub += 8

(rig / 'boot9.bin').write_bytes(boot9)
(rig / 'boot11.bin').write_bytes(boot11)
# 128 KiB is enough for NAND CID (0xC00), OTP (0xE00) and sect96 (0x12C00).
(rig / 'nand.bin').write_bytes(bytes(0x20000))
PY

for f in boot9.bin boot11.bin nand.bin; do
	[ -s "$RIG/$f" ] || die "synthetic rig file missing: $RIG/$f"
done
ls -l "$SRC/3beans-headless" "$RIG"/*.bin
say "rig ready"
