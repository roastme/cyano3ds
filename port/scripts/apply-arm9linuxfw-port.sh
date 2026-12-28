#!/bin/bash
# apply-arm9linuxfw-port.sh - give Linux a writable SD card
#
# Usage: apply-arm9linuxfw-port.sh [arm9linuxfw-tree]
#        (or set ARM9FW / SRC to the parent src dir; defaults to ./arm9linuxfw)
#
# Replaces source/vdev/sdcard.c with the port's version, which implements
# VIRTIO_BLK_T_OUT (writes) and stops advertising VIRTIO_BLK_F_RO, so Linux
# sees a read-write /dev/vda (upstream implements reads only).
#
# The SDMMC hardware layer already had a working sdmmc_sdcard_writesectors()
# (firm_linux_loader's FAT stack uses the same routine), so this only wires it
# up to virtio.
#
# Idempotent: running it twice changes nothing.

set -euo pipefail

PORT="$(cd "$(dirname "$0")/.." && pwd)"

die() { echo "error: $*" >&2; exit 1; }

if [ "$#" -gt 0 ]; then
	FW="$1"
elif [ -n "${ARM9FW:-}" ]; then
	FW="$ARM9FW"
elif [ -n "${SRC:-}" ]; then
	FW="$SRC/arm9linuxfw"
else
	FW="./arm9linuxfw"
fi

[ -f "$FW/source/vdev/sdcard.c" ] || die "no arm9linuxfw tree at $FW"
[ -f "$PORT/arm9linuxfw/sdcard.c" ] || die "missing $PORT/arm9linuxfw/sdcard.c"

# NOTE: match the actual upstream *define* (`^#define VIRTIO_BLK_F_RO`), not
# the bare string (the patched file mentions it in comments).
if grep -q '^#define VIRTIO_BLK_F_RO' "$FW/source/vdev/sdcard.c"; then
	cp "$FW/source/vdev/sdcard.c" "$FW/source/vdev/sdcard.c.upstream"
	install -m 644 "$PORT/arm9linuxfw/sdcard.c" "$FW/source/vdev/sdcard.c"
	echo "    sdcard.c: replaced (writes enabled, VIRTIO_BLK_F_RO removed)"
elif grep -q "no VIRTIO_BLK_F_RO" "$FW/source/vdev/sdcard.c"; then
	if cmp -s "$PORT/arm9linuxfw/sdcard.c" "$FW/source/vdev/sdcard.c"; then
		echo "    sdcard.c: already patched"
	else
		install -m 644 "$PORT/arm9linuxfw/sdcard.c" "$FW/source/vdev/sdcard.c"
		echo "    sdcard.c: updated from port/arm9linuxfw/sdcard.c"
	fi
else
	die "$FW/source/vdev/sdcard.c is neither upstream nor the patched version"
fi

grep -q "sdmmc_sdcard_writesectors" "$FW/source/vdev/sdcard.c" || \
	die "patched sdcard.c does not reference sdmmc_sdcard_writesectors"
echo "    verified: write path present"

# ARM9 capture: the ARM9 polls a page of ARM11 DRAM and
# mirrors it straight to the card, bypassing the Linux block layer.  See
# port/arm9linuxfw/capture.c and ctr_lcd_fb.c.
install -m 644 "$PORT/arm9linuxfw/capture.c" "$FW/source/capture.c"
install -m 644 "$PORT/arm9linuxfw/capture.h" "$FW/include/capture.h"
python3 "$PORT/scripts/fix-arm9-capture.py" "$FW"

# Bound the SD/MMC busy-waits: an unbounded wait in the ARM9 stops it draining
# the PXI FIFO, which stalls every Linux block request and (with the pxi
# transport's IRQ-off FIFO poll) freezes the whole machine.
python3 "$PORT/scripts/fix-arm9-sdmmc-timeout.py" "$FW"

# Bound the *PXI* FIFO waits in the RX interrupt handler too: the same class of
# bug, but it deadlocks the ARM9 inside its own IRQ handler (see the script).
python3 "$PORT/scripts/fix-arm9-pxi-timeout.py" "$FW"

# Do not hold the ARM9 critical section (interrupts disabled) across a whole
# run of SD transfers: while it transfers, the PXI RX interrupt cannot run, so
# an ARM11 register transaction (a virtio notify, or the IRQ-bank read in
# vpxi_irq_worker) hits its 1 s timeout and is flushed - losing the virtio
# completion and stalling every later block request behind it.  Service one
# request per critical section instead (see the script).
python3 "$PORT/scripts/fix-arm9-sdcard-jobbound.py" "$FW"
