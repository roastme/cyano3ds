#!/usr/bin/env python3
"""Repeat the oops PC/LR pair at the end of the dump, and record the FAR.

The top screen is the only console and it scrolls: an ARM dump is ~60 lines
while the screen holds ~40, so "Internal error", "PC is at" and the register
block are gone long before the panic line is printed.  Repeat the two
registers that name the fault (and the faulting address) right before the
dump ends, where they are still on screen.

OOPS-SUM's addr is current->thread.address, but __do_kernel_fault never sets
it (only __do_user_fault does), so it would read 0 and the FAR would be lost
with the scrolled-off dump head.  Record it in __do_kernel_fault, where die()
is about to run.  Idempotent.
"""
import os
import pathlib
import sys


def kernel_tree():
    arg = sys.argv[1] if len(sys.argv) > 1 else (
        os.environ.get("KERNEL_TREE") or os.environ.get("KD"))
    if not arg:
        raise SystemExit(
            "usage: add-oops-summary.py [kernel-tree]\n"
            "       (or set KERNEL_TREE / KD)")
    return pathlib.Path(arg)


kd = kernel_tree()

tr = kd / "arch/arm/kernel/traps.c"
s = tr.read_text()
if "OOPS-SUM" not in s:
    old = '\tif (in_interrupt())\n\t\tpanic("Fatal exception in interrupt");'
    new = (
        '\t/* Port: no serial and no adb here - the console has already\n'
        '\t * scrolled the head of this dump off the top screen, so print the\n'
        '\t * faulting pair once more at the bottom. */\n'
        '\tif (regs)\n'
        '\t\tpr_emerg("OOPS-SUM: pc=%08lx lr=%08lx sp=%08lx addr=%08lx comm=%s pid=%d\\n",\n'
        '\t\t\t regs->ARM_pc, regs->ARM_lr, regs->ARM_sp,\n'
        '\t\t\t current->thread.address, current->comm,\n'
        '\t\t\t task_pid_nr(current));\n'
        + old)
    assert old in s, "traps.c: oops_end panic block not found"
    tr.write_text(s.replace(old, new, 1))
    print("    arch/arm/kernel/traps.c: oops_end prints OOPS-SUM")

fa = kd / "arch/arm/mm/fault.c"
s = fa.read_text()
if "3ds-far" not in s:
    old = "\tif (fixup_exception(regs))\n\t\treturn;\n"
    new = (old +
           "\n\t/* 3ds-far: record the fault address for OOPS-SUM; kernel\n"
           "\t * faults otherwise leave thread.address stale (zero). */\n"
           "\tcurrent->thread.address = addr;\n"
           "\tcurrent->thread.error_code = fsr;\n")
    assert s.count(old) == 1, "fault.c: fixup_exception anchor not unique"
    fa.write_text(s.replace(old, new, 1))
    print("    arch/arm/mm/fault.c: __do_kernel_fault records FAR (3ds-far)")
