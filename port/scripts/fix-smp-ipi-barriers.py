#!/usr/bin/env python3
"""Add DSBs to the GIC SGI-send and CPU-interface-init paths (irq-gic.c).

Octoblimp's Android3DS IPI hardening (docs/CM7.md "CPU cores and SMP"): a
dsb() after the GIC distributor's SGI write in gic_ipi_send_mask() (the real
ARM32 SMP IPI path through __ipi_send_mask()) and gic_send_sgi(), and after a
secondary core's CPU-interface init in gic_cpu_init(), so the SGI / interface
enable is ordered before anything waits on it.  Cheap insurance on an MPCore
whose IPI path carries every TLB flush.  Idempotent.

Kernel tree: pass as arg 1, or set $KERNEL_TREE / $KD, or run from the tree root (CWD).
"""
import pathlib
import os
import sys

def kernel_tree() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ('KERNEL_TREE', 'KD'):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()



kd = kernel_tree()
p = kd / "drivers/irqchip/irq-gic.c"
s = p.read_text()

MARK_SEND = "cyano3ds: SMP IPI barrier - order the SGI before we wait on it"
MARK_IPI = "cyano3ds: SMP IPI barrier (ipi_send_mask)"
MARK_CPU = "cyano3ds: SMP IPI barrier - interface must be live before IPIs"
changed = False

if "#include <asm/barrier.h>" not in s:
    s = s.replace("#include <linux/irqchip.h>",
                  "#include <linux/irqchip.h>\n#include <asm/barrier.h>", 1)
    changed = True

# gic_send_sgi() is the CONFIG_BL_SWITCHER helper; keep the barrier there too.
old = ("\twritel_relaxed((cpu_id << 16) | irq, gic_data_dist_base(&gic_data[0]) + GIC_DIST_SOFTINT);\n"
       "}\n")
new = ("\twritel_relaxed((cpu_id << 16) | irq, gic_data_dist_base(&gic_data[0]) + GIC_DIST_SOFTINT);\n"
       "\t/* " + MARK_SEND + " */\n"
       "\tdsb(sy);\n"
       "}\n")
if MARK_SEND not in s:
    if old not in s:
        raise SystemExit("irq-gic.c: gic_send_sgi body not found")
    s = s.replace(old, new, 1)
    changed = True

# gic_ipi_send_mask() is what smp_cross_call() -> __ipi_send_mask() uses on
# ARM32; this is the path carrying TLB-flush and CSD call-function IPIs.
old = ("\t/* this always happens on GIC0 */\n"
       "\twritel_relaxed(map << 16 | d->hwirq, gic_data_dist_base(&gic_data[0]) + GIC_DIST_SOFTINT);\n"
       "\n"
       "\tgic_unlock_irqrestore(flags);\n"
       "}\n")
new = ("\t/* this always happens on GIC0 */\n"
       "\twritel_relaxed(map << 16 | d->hwirq, gic_data_dist_base(&gic_data[0]) + GIC_DIST_SOFTINT);\n"
       "\t/* " + MARK_IPI + " - commit the SGI before any synchronous wait; */\n"
       "\t/* the integrated ARM11 GIC distributor write can still be buffered. */\n"
       "\tdsb(sy);\n"
       "\n"
       "\tgic_unlock_irqrestore(flags);\n"
       "}\n")
if MARK_IPI not in s:
    if old not in s:
        raise SystemExit("irq-gic.c: gic_ipi_send_mask body not found")
    s = s.replace(old, new, 1)
    changed = True

# Secondary CPU-interface enable must be committed before it accepts IPIs.
old = "\tgic_cpu_if_up(gic);\n\n\treturn 0;\n}\n"
new = ("\tgic_cpu_if_up(gic);\n\n"
       "\t/* " + MARK_CPU + " */\n"
       "\tdsb(sy);\n"
       "\treturn 0;\n}\n")
if MARK_CPU not in s:
    if old not in s:
        raise SystemExit("irq-gic.c: gic_cpu_if_up block not found")
    s = s.replace(old, new, 1)
    changed = True

p.write_text(s)
print("    irq-gic.c: SMP IPI barriers " + ("added" if changed else "already present"))
