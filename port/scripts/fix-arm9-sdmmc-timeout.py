#!/usr/bin/env python3
"""

fix-arm9-sdmmc-timeout.py - bound the ARM9 SD/MMC busy-waits

sdmmc.c has two unbounded waits (CMD_BUSY, and a completion loop that
exits only on an error or completion bit). A card that sets neither
spins the ARM9 forever, so the PXI FIFO stops draining and every ARM11
block request stalls.

This patch bounds both; a stuck card yields an I/O error (ctx->error |= 4).

Counter idiom: `while (cond && spin--)` wraps spin to 0xffffffff at 0,
so the post-loop `if (!spin)` never fires. Test as
`while (cond) { if (!spin--) { error; break; } ... }`.

Idempotent.
"""

import re
import sys
import pathlib

MARK = "SDMMC_CMD_TIMEOUT"

# The file uses CRLF line endings; read/write with newline='' so the patterns
# (which contain \r\n) match and the file keeps its original line endings.

OLD_ANCHOR = "static void sdmmc_send_command(struct mmcdevice *ctx, u32 cmd, u32 args)\r\n{\r\n"

NEW_ANCHOR = (
    "/*\r\n"
    " * Upper bound (loop iterations) for the SD/MMC busy-waits.  The ARM9 runs\r\n"
    " * at ~134 MHz and a 512-byte transfer takes ~150 us at 33 MHz, so this is\r\n"
    " * enormously generous - it only has to turn a hung card into an I/O error\r\n"
    " * instead of a dead ARM9 (and a frozen ARM11).\r\n"
    " */\r\n"
    "#define SDMMC_CMD_TIMEOUT\t0x200000u\r\n"
    "\r\n"
) + OLD_ANCHOR

OLD_BUSY = (
    "\tctx->error = 0;\r\n"
    "\twhile((sdmmc_read16(REG_SDSTATUS1) & TMIO_STAT1_CMD_BUSY)); //mmc working?\r\n"
)

NEW_BUSY = (
    "\tctx->error = 0;\r\n"
    "\t/* Bounded: an unbounded wait here hangs the ARM9, which stops\r\n"
    "\t * draining the PXI FIFO and therefore stalls every Linux block\r\n"
    "\t * request (see fix-arm9-sdmmc-timeout.py). */\r\n"
    "\t{\r\n"
    "\t\tu32 spin = SDMMC_CMD_TIMEOUT;\r\n"
    "\t\twhile((sdmmc_read16(REG_SDSTATUS1) & TMIO_STAT1_CMD_BUSY)) {\r\n"
    "\t\t\tif(!spin--) { ctx->error |= 4; return; }\r\n"
    "\t\t}\r\n"
    "\t}\r\n"
)

OLD_LOOP_HEAD = "\tu16 status0 = 0;\r\n\twhile(1)\r\n\t{\r\n"
NEW_LOOP_HEAD = (
    "\tu16 status0 = 0;\r\n"
    "\tu32 timeout = SDMMC_CMD_TIMEOUT;\r\n"
    "\twhile(1)\r\n"
    "\t{\r\n"
    "\t\tif(!timeout--) { ctx->error |= 4; break; }\r\n"
)

OLD_LOOP_END = "\t}\r\n\tctx->stat0 = sdmmc_read16(REG_SDSTATUS0);\r\n"
NEW_LOOP_END = "\t}\r\n\tctx->stat0 = sdmmc_read16(REG_SDSTATUS0);\r\n"


def main():
    if len(sys.argv) < 2:
        print("usage: fix-arm9-sdmmc-timeout.py <arm9linuxfw-tree>", file=sys.stderr)
        return 2
    fw = pathlib.Path(sys.argv[1])
    p = fw / "source/hw/sdmmc.c"
    if not p.exists():
        print(f"error: {p} not found", file=sys.stderr)
        return 1

    with p.open("r", newline="") as f:
        s = f.read()

    if MARK in s:
        # A previous (buggy) version of this patch may be present: verify the
        # counter idiom and repair it if needed.
        if "while(timeout--)" in s or "spin--);" in s:
            print("error: sdmmc.c already patched with the broken counter idiom; "
                  "restore the file (git checkout source/hw/sdmmc.c) and re-run",
                  file=sys.stderr)
            return 1
        print("    sdmmc.c: busy-waits already bounded")
        return 0

    if OLD_ANCHOR not in s:
        print("error: sdmmc.c: sdmmc_send_command() not found", file=sys.stderr)
        return 1
    s = s.replace(OLD_ANCHOR, NEW_ANCHOR, 1)

    for old, new, what in ((OLD_BUSY, NEW_BUSY, "CMD_BUSY wait"),
                           (OLD_LOOP_HEAD, NEW_LOOP_HEAD, "transfer loop head")):
        if old not in s:
            print(f"error: sdmmc.c: {what} not found", file=sys.stderr)
            return 1
        s = s.replace(old, new, 1)

    with p.open("w", newline="") as f:
        f.write(s)

    body = s.split("sdmmc_send_command")[1].split("sdmmc_sdcard_writesectors")[0]
    assert "while(1)" in body, "sdmmc.c: transfer loop not found"
    assert "if(!timeout--)" in body, "sdmmc.c: timeout check missing"
    assert "if(!spin--)" in body, "sdmmc.c: CMD_BUSY timeout check missing"

    print("    sdmmc.c: CMD_BUSY wait and transfer loop are now bounded "
          "(SDMMC_CMD_TIMEOUT = 0x200000)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
