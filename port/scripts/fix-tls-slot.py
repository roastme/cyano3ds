#!/usr/bin/env python3
"""Drop (or, with CYANO3DS_LEGACY_KUSER_TLS=1, keep) the kuser software-TLS
slot mirror in the ARMv6K TLS path.

History: API-10 bionic was built reading its thread pointer from the kuser
"software TLS" slot at 0xffff0ff0, so this script used to mirror TPIDRURO
into that one shared word in switch_tls_v6k and set_tls().  On SMP that is
fatally wrong: every CPU writes the same physical address for a different
thread, so a context switch on another core replaces a running thread's
pointer and its next TLS access faults.  Hardware-TLS bionic (built with
ARCH_ARM_HAVE_TLS_REGISTER := true, see the BoardConfig.mk files) reads
TPIDRURO itself, so on the SMP build the mirror must go and the stock
switch_tls_v6k / set_tls() paths are used unchanged.  The kuser helper page
itself (atomics, __kuser_get_tls rewritten to `mrc ... c13` when HWCAP_TLS
is advertised) stays - only the shared-word *writes* are removed.

Set CYANO3DS_LEGACY_KUSER_TLS=1 (apply-kernel-port.sh passes the env
through) only for a maxcpus=1 rollback kernel booting a pre-TLS-rebuild
Android image.  This script is idempotent in both directions: it strips any
mirror a previous run inserted, then re-inserts it only in legacy mode.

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
p = kd / "arch/arm/include/asm/tls.h"
s = p.read_text()

# The exact blocks the old version of this script inserted.
switch_block = (
    "#ifdef CONFIG_KUSER_HELPERS\n"
    "\t/* Android's bionic reads its thread pointer from the kuser\n"
    "\t * \"software TLS\" slot, so mirror the register into it as well;\n"
    "\t * without this every static Android binary faults on its first TLS\n"
    "\t * access (init died storing through address 0x8). */\n"
    "\tmov\t\\tmp2, #0xffff0fff\n"
    "\tstr\t\\tp, [\\tmp2, #-15]\n"
    "#endif\n"
)
settls_block = (
    "#ifdef CONFIG_KUSER_HELPERS\n"
    "\t\t\t/* Android's bionic reads its thread pointer from the kuser\n"
    "\t\t\t * \"software TLS\" slot at 0xffff0ff0; keep it in sync with the\n"
    "\t\t\t * hardware register (which modern userspace uses). */\n"
    "\t\t\t*((unsigned int *)0xffff0ff0) = val;\n"
    "#endif\n"
)

had_switch = switch_block in s
had_settls = settls_block in s
s = s.replace(switch_block, "").replace(settls_block, "")

if legacy:
    # Re-insert exactly where the old script put them.
    i = s.index(".macro switch_tls_v6k")
    j = s.index(".endm", i)
    s = s[:j] + switch_block + s[j:]
    anchor = ': : "r" (val));\n'
    i = s.index(anchor) + len(anchor)
    s = s[:i] + settls_block + s[i:]
    p.write_text(s)
    print("    tls.h: legacy kuser software-TLS mirror kept "
          "(single-core pre-TLS-rebuild images only)")
else:
    p.write_text(s)
    action = "removed" if (had_switch or had_settls) else "stock (no mirror)"
    print(f"    tls.h: {action} - TPIDRURO-only TLS for SMP "
          "(shared 0xffff0ff0 writes dropped)")
