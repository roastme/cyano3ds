#!/usr/bin/env python3
"""Force the high-vectors page kernel-writable only in legacy TLS mode.

The old port needed this because its TLS mirror stored to the kuser slot in
the high-vectors page, which the ARMv7-misdetected ARM11 mapped
privileged-read-only.  The SMP build has no mirror (fix-tls-slot.py), the
kernel never writes that page, and fix-cpu-arch.py already reports ARMv6 -
so the stock `cpu_arch == CPU_ARCH_ARMv6` mapping is correct and this script
removes its earlier insertion.  With CYANO3DS_LEGACY_KUSER_TLS=1 the forcing
is re-applied for the single-core rollback build.  Idempotent both ways.
"""
import os
import pathlib
import sys

kd = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/p3ds/src/linux-5.11.22"))
legacy = os.environ.get("CYANO3DS_LEGACY_KUSER_TLS") == "1"
p = kd / "arch/arm/mm/mmu.c"
s = p.read_text()

new_block = (
    "\t/*\n"
    "\t * The 3DS reports a revised CPUID and is autodetected as ARMv7,\n"
    "\t * so also include ARCH_CTR: the ARM11 is really ARMv6K, does not\n"
    "\t * use domains, and needs this user r/o + kernel r/w memory type\n"
    "\t * (the kernel writes the kuser software TLS slot there).\n"
    "\t */\n"
    "\tif (cpu_arch == CPU_ARCH_ARMv6 || IS_ENABLED(CONFIG_ARCH_CTR))\n"
    "\t\tvecs_pgprot |= L_PTE_MT_VECTORS;\n"
)
old_block = "\tif (cpu_arch == CPU_ARCH_ARMv6)\n\t\tvecs_pgprot |= L_PTE_MT_VECTORS;\n"

had = new_block in s
s = s.replace(new_block, old_block)

if legacy:
    assert old_block in s, "mmu.c: vectors pgprot condition not found"
    s = s.replace(old_block, new_block, 1)
    p.write_text(s)
    print("    mmu.c: high-vectors page forced kernel-r/w (legacy TLS mirror)")
else:
    if old_block not in s:
        raise SystemExit("error: mmu.c: vectors pgprot condition not found")
    p.write_text(s)
    print("    mmu.c: vectors pgprot stock "
          + ("(legacy forcing removed)" if had else "(no mirror to support)"))
