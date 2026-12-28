#!/usr/bin/env python3
"""Remove the dead ctr_time (MPCore watchdog clocksource probe) leftovers.

ctr_time.c probed the MPCore watchdog for 10 ms at every boot and then
deliberately never registered it (precise 1 ms hrtimers saturate the single
ARM11 core under Android) and unmapped it again.  Dead code costing boot
time and a misleading log line, so it is gone (recoverable from git history);
timekeeping stays on jiffies at HZ=1000 by design (see docs/BUILD.md).

This actively removes the Kconfig/Makefile entries and the installed file
from trees an older apply of apply-kernel-port.sh left behind, so a re-run
cleans them up instead of silently keeping the dead driver.  Idempotent.
"""
import os
import pathlib
import sys


def kernel_tree():
    arg = sys.argv[1] if len(sys.argv) > 1 else (
        os.environ.get("KERNEL_TREE") or os.environ.get("KD"))
    if not arg:
        raise SystemExit(
            "usage: fix-ctr-time-cleanup.py [kernel-tree]\n"
            "       (or set KERNEL_TREE / KD)")
    return pathlib.Path(arg)


kd = kernel_tree()

kc = kd / "drivers/platform/nintendo3ds/Kconfig"
lines = kc.read_text().splitlines(keepends=True)
out, skip = [], False
for ln in lines:
    if ln.startswith("config CTR_TIME"):
        skip = True
        continue
    if skip and ln.strip() and not ln[0].isspace():
        skip = False  # next config/endif/...: the CTR_TIME block is over
    if not skip:
        out.append(ln)
s = "".join(out)
if s != "".join(lines):
    kc.write_text(s)
    print("    drivers/platform/nintendo3ds/Kconfig: removed CTR_TIME")

mk = kd / "drivers/platform/nintendo3ds/Makefile"
lines = mk.read_text().splitlines(keepends=True)
kept = [ln for ln in lines if "ctr_time.o" not in ln and "CTR_TIME" not in ln]
if len(kept) != len(lines):
    mk.write_text("".join(kept))
    print("    drivers/platform/nintendo3ds/Makefile: removed ctr_time.o")

try:
    (kd / "drivers/platform/nintendo3ds/ctr_time.c").unlink()
    print("    drivers/platform/nintendo3ds/ctr_time.c: removed")
except FileNotFoundError:
    pass
