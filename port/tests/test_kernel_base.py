#!/usr/bin/env python3
"""Kernel base tree and SDIO poll fallback checks.

The canonical kernel tree is vanilla Linux 5.11.22 + the linux-3ds delta;
the build and overlay scripts must refuse the quarantined 5.11.0-rc1 tree
before touching it, and verify the built image reports 5.11.22.
"""
import re

from t3ds import *

BUILD = read(SCRIPTS / "build-kernel.sh")
APPLY = read(SCRIPTS / "apply-kernel-port.sh")
DELTA = read(SCRIPTS / "apply-linux3ds-delta.sh")

for name, text in (("build-kernel.sh", BUILD), ("apply-kernel-port.sh", APPLY)):
    check("SUBLEVEL" in text and "5.11.22" in text,
          f"{name} has no 5.11.22 SUBLEVEL guard")
    check("apply-linux3ds-delta.sh" in text,
          f"{name} guard does not tell the user to run apply-linux3ds-delta.sh")
    check(re.search(r'KD=.*\$HOME/p3ds/src/linux-5\.11\.22', text) is not None,
          f"{name} default KD is not $HOME/p3ds/src/linux-5.11.22")
    for stale in ("$HOME/p3ds/src/linux-3ds\"", "$HOME/p3ds/src/linux-3ds-51122\"",
                  "~/p3ds/src/linux-3ds"):
        check(stale not in text, f"{name} still has stale default {stale}")

check("Linux version 5.11.22" in BUILD,
      "build-kernel.sh does not check 'Linux version 5.11.22' in vmlinux")
check("5.11.0-rc1" in BUILD,
      "build-kernel.sh does not reject a 5.11.0-rc1 vmlinux")
check("kernelrelease" in BUILD,
      "build-kernel.sh does not verify the resolved/built kernelrelease")

check(re.search(r'KD=.*\$HOME/p3ds/src/linux-5\.11\.22', DELTA) is not None,
      "apply-linux3ds-delta.sh default KD is not $HOME/p3ds/src/linux-5.11.22")
for stale in ("$HOME/p3ds/src/linux-3ds\"", "$HOME/p3ds/src/linux-3ds-51122\"",
              "~/p3ds/src/linux-3ds"):
    check(stale not in DELTA, f"apply-linux3ds-delta.sh still has stale default {stale}")

sdhc = read(PORT / "kernel/drivers/platform/nintendo3ds/ctr_sdhc.c")
poll = sdhc[sdhc.find("ctr_sdhc_sdio_poll"):]
poll = poll[:poll.find("ctr_sdhc_start_cmd")]
poll_code = re.sub(r"/\*.*?\*/", "", poll, flags=re.S)
check("if (!host->sdio_irq_on)" in poll_code and
      "mmc_signal_sdio_irq(host->mmc);" in poll_code and
      "mod_timer(&host->sdio_timer" in poll_code,
      "ctr_sdhc_sdio_poll does not signal unconditionally while enabled")
check("SDHC_CARD_IRQ_STAT" not in poll_code and
      "SDHC_SDIO_STAT_IOIRQ" not in poll_code,
      "ctr_sdhc_sdio_poll still gates signalling on CARD_IRQ_STAT")

done()
