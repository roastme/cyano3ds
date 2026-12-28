#!/usr/bin/env python3
"""Force the high-vectors page kernel-writable only in legacy TLS mode.

The old port needed this because its TLS mirror stored to the kuser slot in
the high-vectors page, which the ARMv7-misdetected ARM11 mapped
privileged-read-only.  The SMP build has no mirror (fix-tls-slot.py), the
kernel never writes that page, and fix-cpu-arch.py already reports ARMv6 -
so the stock `cpu_arch == CPU_ARCH_ARMv6` mapping is correct and this script
removes its earlier insertion.  With CYANO3DS_LEGACY_KUSER_TLS=1 the forcing
is re-applied for the single-core rollback build.  Idempotent both ways.

Kernel tree: pass as arg 1, or set $KERNEL_TREE / $KD, or run from the tree root (CWD).
"""
import os
import pathlib
import sys

def kernel_tree() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ('KERNEL_TREE', 'KD'):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()



kd = kernel_tree()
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
