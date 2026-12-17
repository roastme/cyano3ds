#!/usr/bin/env python3
"""
patch-firm-loader-smp-eoi.py - EOI CPU1's boot-ROM SGI in firm_linux_loader.

CPU1 is released through the boot ROM stub: start.S writes `smp_start` to
0x1FFFFFDC and the ROM sends SGI 1.  CPU1 enters Linux (`smp_boot`) with SGI 1
still active in its GIC CPU interface, so the running priority masks every
later IPI.  The ARM11 MPCore has no TLB broadcast, so every user TLB flush is
a synchronous cross-CPU IPI round trip and one deaf core wedges the others in
flush_tlb_page() (the repeated wp_page_reuse / rcu_gp_kthread backtraces).
Cores 2/3 do not have this problem: the loader's own core23_entry() acks and
EOIs its SGI first.

Fix (Octoblimp's Android3DS port, see docs/CM7.md "CPU cores and SMP"): in
smp_start, after `ands r0, r0, #3`, when r0 == 1 write 1 to GICC_EOIR
(0x17E00110) and issue a DSB before falling into smp_boot.  Without this no
SMP kernel (installer or Android) can work.  Idempotent.
"""
import pathlib
import sys

MARK = "Cyano3DS SMP EOI"


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: patch-firm-loader-smp-eoi.py <firm_linux_loader-dir>",
              file=sys.stderr)
        return 2
    p = pathlib.Path(sys.argv[1]) / "arm11/source/start.S"
    if not p.exists():
        print(f"error: {p} not found", file=sys.stderr)
        return 1

    s = p.read_text()
    if MARK in s:
        print("    start.S: CPU1 SGI EOI already present")
        return 0

    old = ("\tmrc p15, 0, r0, c0, c0, 5\n"
           "\tands r0, r0, #3\n"
           "\t@ Fall through into smp_boot\n")
    if old not in s:
        print("error: start.S: smp_start CPUID block not found", file=sys.stderr)
        return 1

    new = ("\tmrc p15, 0, r0, c0, c0, 5\n"
           "\tands r0, r0, #3\n"
           "\t@ Cyano3DS SMP EOI: CPU1 arrives via the boot ROM SGI stub\n"
           "\t@ with SGI 1 still active; EOI it or the GIC running priority\n"
           "\t@ masks every later IPI and TLB flushes wedge on this core.\n"
           "\tcmp r0, #1\n"
           "\tbne 1f\n"
           "\tldr r3, =0x17E00110\t@ GICC_EOIR\n"
           "\tmov r2, #1\n"
           "\tstr r2, [r3]\n"
           "\tmcr p15, 0, r3, c7, c10, 4\t@ DSB\n"
           "1:\n"
           "\t@ Fall through into smp_boot\n")
    p.write_text(s.replace(old, new, 1))
    print("    start.S: CPU1 boot SGI EOI added (GICC_EOIR + DSB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
