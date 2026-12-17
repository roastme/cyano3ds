#!/usr/bin/env python3
"""Add DSBs to the GIC SGI-send and CPU-interface-init paths (irq-gic.c).

Octoblimp's Android3DS IPI hardening (docs/CM7.md "CPU cores and SMP"): a
dsb() after the GIC distributor's SGI write in gic_send_sgi() and after a
secondary core's CPU-interface init in gic_cpu_init(), so the SGI / interface
enable is ordered before the core waits for it.  Cheap insurance on an
MPCore whose IPI path carries every TLB flush.  Idempotent.
"""
import pathlib
import os
import sys

kd = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/p3ds/src/linux-3ds"))
p = kd / "drivers/irqchip/irq-gic.c"
s = p.read_text()

MARK = "cyano3ds: SMP IPI barrier"
changed = False

if "#include <asm/barrier.h>" not in s:
    s = s.replace("#include <linux/irqchip.h>",
                  "#include <linux/irqchip.h>\n#include <asm/barrier.h>", 1)
    changed = True

old = ("\twritel_relaxed((cpu_id << 16) | irq, gic_data_dist_base(&gic_data[0]) + GIC_DIST_SOFTINT);\n"
       "}\n")
new = ("\twritel_relaxed((cpu_id << 16) | irq, gic_data_dist_base(&gic_data[0]) + GIC_DIST_SOFTINT);\n"
       "\t/* cyano3ds: SMP IPI barrier - order the SGI before we wait on it */\n"
       "\tdsb(sy);\n"
       "}\n")
if MARK not in s:
    assert old in s, "irq-gic.c: gic_send_sgi body not found"
    s = s.replace(old, new, 1)
    changed = True

# Only add the second barrier once (the MARK check above covers both).
old2 = "\tgic_cpu_if_up(gic);\n\n\treturn 0;\n}\n"
new2 = ("\tgic_cpu_if_up(gic);\n\n"
        "\t/* cyano3ds: SMP IPI barrier - interface must be live before IPIs */\n"
        "\tdsb(sy);\n"
        "\treturn 0;\n}\n")
if "\t/* cyano3ds: SMP IPI barrier - interface must be live" not in s:
    assert old2 in s, "irq-gic.c: gic_cpu_if_up block not found"
    s = s.replace(old2, new2, 1)
    changed = True

p.write_text(s)
print("    irq-gic.c: SMP IPI barriers " + ("added" if changed else "already present"))
