#!/usr/bin/env python3
"""
fix-smp-hardware.py - real-hardware SMP stability fixes for the ARM11 MPCore.

Ports the remaining Octoblimp/Android3DS hardware hardening that is needed
once all 2/4 cores run (3Beans cannot reproduce any of these):

  * arch/arm/vfp/vfphw.S (N3DS_VFP11_EX_SAVE): VFP11 raises exceptions
    imprecisely, so a thread can be scheduled out with FPEXC.EX set.  The
    register save instruction then bounces as an undef in __schedule with
    IRQs off; since 5.11 a kernel undef is fatal and every other core wedges
    on its TLB-flush IPI.  Clear EX and enable VFP around vfp_save_state's
    FSTMIA, keeping EX in the saved FPEXC so the exception is still delivered.
  * arch/arm/mach-ctr/{main_ctr.c,bottom_lcd.c,include/mach/platform.h}:
    drop nintendo3ds_bottom_lcd_map_fb(), which mapped VRAM as Device memory
    while simplefb/ctr-lcd-fb map the same pages write-combining.  Mismatched
    attributes on ARMv6 cause loss of coherency and imprecise external aborts
    at the next dsb (inside TLB flushes).  Also fix the bottom framebuffer's
    width/size/format (it used the 400-px top-screen constants).
  * arch/arm/kernel/smp.c: re-kick IPI_CPU_STOP every millisecond in
    smp_send_stop(); one SGI edge is not reliable enough on this GIC.
  * kernel/smp.c: re-kick a synchronous CSD/IPI waiter after 1 ms, broadcast
    every 16 retries, drain the local call-function queue, and dump the stuck
    CPU/fn/stack after 10 s (N3DS_CSD_IPI_PROGRESS_RECOVERY).  A single lost
    SGI used to wedge every core in TLB-flush/on_each_cpu_mask forever.

Idempotent; each hunk carries a marker or skips when already in effect.
"""
import pathlib
import sys

MARK = "Cyano3DS SMP"


def patch_text(path, old, new, what, marker=MARK):
    if not path.exists():
        raise SystemExit(f"error: {path} is missing")
    s = path.read_text()
    if marker in s:
        print(f"    {path.name}: {what} already present")
        return False
    if old not in s:
        raise SystemExit(f"error: {path}: anchor for {what} not found")
    if s.count(old) != 1:
        raise SystemExit(f"error: {path}: anchor for {what} is not unique")
    path.write_text(s.replace(old, new, 1))
    print(f"    {path.name}: {what} applied")
    return True


def fix_vfp_save_state(kd):
    p = kd / "arch/arm/vfp/vfphw.S"
    old = (
        "\tDBGSTR1\t\"save VFP state %p\", r0\n"
        "\tVFPFSTMIA r0, r2\t\t@ save the working registers\n"
    )
    new = (
        "\tDBGSTR1\t\"save VFP state %p\", r0\n"
        "\t@ Cyano3DS SMP (N3DS_VFP11_EX_SAVE): VFP11 raises exceptions\n"
        "\t@ imprecisely, so FPEXC.EX can be set on a context switch.\n"
        "\t@ FSTMIA then bounces as an undef in __schedule with IRQs off\n"
        "\t@ (fatal since 5.11, other cores wedge on the TLB-flush IPI).\n"
        "\t@ Enable VFP and clear EX before saving; r1 keeps EX for the\n"
        "\t@ saved FPEXC so the exception is re-raised on next VFP use.\n"
        "\tbic\tr2, r1, #FPEXC_EX\n"
        "\torr\tr2, r2, #FPEXC_EN\n"
        "\tVFPFMXR\tFPEXC, r2\n"
        "\tVFPFSTMIA r0, r2\t\t@ save the working registers\n"
    )
    patch_text(p, old, new, "VFP11 EX save fix")


def fix_bottom_lcd(kd):
    # Drop the duplicate Device-memory VRAM mapping (mismatched attributes
    # with simplefb/ctr-lcd-fb's write-combining mapping).
    p = kd / "arch/arm/mach-ctr/main_ctr.c"
    old = "\tnintendo3ds_bottom_setup_fb();\n\tnintendo3ds_bottom_lcd_map_fb();\n\tctr_pdn_setup();\n"
    new = (
        "\tnintendo3ds_bottom_setup_fb();\n"
        "\t/* Cyano3DS SMP: nintendo3ds_bottom_lcd_map_fb() is deliberately\n"
        "\t * not called.  It ioremap()s VRAM as Device memory while\n"
        "\t * simplefb/ctr-lcd-fb map the same pages write-combining;\n"
        "\t * mismatched attributes on ARMv6 cause imprecise external aborts\n"
        "\t * at the next dsb (the TLB-flush path).  Nothing calls the\n"
        "\t * bottom_lcd draw helpers. */\n"
        "\tctr_pdn_setup();\n"
    )
    patch_text(p, old, new, "drop mismatched bottom VRAM mapping")

    p = kd / "arch/arm/mach-ctr/include/mach/platform.h"
    old = ("#define NINTENDO3DS_FB_BOT_SIZE\t\t"
           "(NINTENDO3DS_LCD_TOP_WIDTH * NINTENDO3DS_LCD_TOP_HEIGHT * 3)\n")
    new = ("/* Cyano3DS SMP: bottom panel is 320x240, not the 400-px top size */\n"
           "#define NINTENDO3DS_FB_BOT_SIZE\t\t"
           "(NINTENDO3DS_LCD_BOT_WIDTH * NINTENDO3DS_LCD_BOT_HEIGHT * 3)\n")
    patch_text(p, old, new, "bottom framebuffer size")

    p = kd / "arch/arm/mach-ctr/bottom_lcd.c"
    old = (
        "\tiowrite32((NINTENDO3DS_LCD_BOT_HEIGHT << 16)\n"
        "\t\t| NINTENDO3DS_LCD_TOP_WIDTH, lcd_fb_pdc1_base + 0x5C);\n"
        "\tiowrite32(NINTENDO3DS_FB_BOT_1, lcd_fb_pdc1_base + 0x68);\n"
        "\tiowrite32(NINTENDO3DS_FB_BOT_2, lcd_fb_pdc1_base + 0x6C);\n"
        "\tiowrite32(0b000001, lcd_fb_pdc1_base + 0x70);\n"
    )
    new = (
        "\t/* Cyano3DS SMP: PDC1 drives the 320-px bottom panel; use its\n"
        "\t * width and the RGB888 format (0x80301), not the top's. */\n"
        "\tiowrite32((NINTENDO3DS_LCD_BOT_HEIGHT << 16)\n"
        "\t\t| NINTENDO3DS_LCD_BOT_WIDTH, lcd_fb_pdc1_base + 0x5C);\n"
        "\tiowrite32(NINTENDO3DS_FB_BOT_1, lcd_fb_pdc1_base + 0x68);\n"
        "\tiowrite32(NINTENDO3DS_FB_BOT_2, lcd_fb_pdc1_base + 0x6C);\n"
        "\tiowrite32(0x80301, lcd_fb_pdc1_base + 0x70);\n"
    )
    patch_text(p, old, new, "bottom PDC1 width/format")


def fix_smp_send_stop(kd):
    p = kd / "arch/arm/kernel/smp.c"
    old = (
        "void smp_send_stop(void)\n"
        "{\n"
        "\tunsigned long timeout;\n"
        "\tstruct cpumask mask;\n"
        "\n"
        "\tcpumask_copy(&mask, cpu_online_mask);\n"
        "\tcpumask_clear_cpu(smp_processor_id(), &mask);\n"
        "\tif (!cpumask_empty(&mask))\n"
        "\t\tsmp_cross_call(&mask, IPI_CPU_STOP);\n"
        "\n"
        "\t/* Wait up to one second for other CPUs to stop */\n"
        "\ttimeout = USEC_PER_SEC;\n"
        "\twhile (num_online_cpus() > 1 && timeout--)\n"
        "\t\tudelay(1);\n"
        "\n"
        "\tif (num_online_cpus() > 1)\n"
        "\t\tpr_warn(\"SMP: failed to stop secondary CPUs\\n\");\n"
        "}\n"
    )
    new = (
        "void smp_send_stop(void)\n"
        "{\n"
        "\tunsigned long timeout;\n"
        "\tunsigned int retries = 0;\n"
        "\tstruct cpumask mask;\n"
        "\n"
        "\t/* Cyano3DS SMP: a single SGI edge is not reliable enough on\n"
        "\t * the ARM11 MPCore GIC; re-kick the still-online mask every\n"
        "\t * millisecond.  Duplicate STOP SGIs are harmless. */\n"
        "\ttimeout = USEC_PER_SEC;\n"
        "\twhile (num_online_cpus() > 1 && timeout) {\n"
        "\t\tif (!(timeout % USEC_PER_MSEC)) {\n"
        "\t\t\tcpumask_andnot(&mask, cpu_online_mask,\n"
        "\t\t\t\t       cpumask_of(smp_processor_id()));\n"
        "\t\t\tif (!cpumask_empty(&mask)) {\n"
        "\t\t\t\tsmp_cross_call(&mask, IPI_CPU_STOP);\n"
        "\t\t\t\tretries++;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tudelay(1);\n"
        "\t\ttimeout--;\n"
        "\t}\n"
        "\n"
        "\tif (num_online_cpus() > 1)\n"
        "\t\tpr_warn(\"SMP: failed to stop secondary CPUs after %u retries\\n\",\n"
        "\t\t\tretries);\n"
        "}\n"
    )
    patch_text(p, old, new, "smp_send_stop re-kick")


def fix_csd_recovery(kd):
    p = kd / "kernel/smp.c"
    s = p.read_text()
    if "Cyano3DS SMP (N3DS_CSD_IPI_PROGRESS_RECOVERY)" in s:
        print(f"    {p.name}: CSD/IPI progress recovery already present")
        return
    anchor = None
    for cand in (
        "#endif\n"
        "\n"
        "static __always_inline void csd_lock(struct __call_single_data *csd)\n",
        "#endif\n"
        "\n"
        "static __always_inline void csd_lock(call_single_data_t *csd)\n",
    ):
        if cand in s:
            anchor = cand
            break
    if anchor is None:
        raise SystemExit(f"error: {p}: csd_lock anchor not found")
    insert = (
        "#endif\n"
        "\n"
        "/* Cyano3DS SMP (N3DS_CSD_IPI_PROGRESS_RECOVERY): the integrated\n"
        " * ARM11 MPCore GIC can leave a synchronous TLB callback queued\n"
        " * while another CPU waits forever in smp_call_function_many().\n"
        " * A duplicate call-function SGI is harmless (the per-CPU llist\n"
        " * owns the work), so re-kick after 1 ms, broadcast every 16\n"
        " * retries, drain this CPU's own queue to break reciprocal waits,\n"
        " * and report the stuck CPU/fn/stack after 10 s. */\n"
        "#define CSD_IPI_RETRY_NS\t\t(1ULL * NSEC_PER_MSEC)\n"
        "#define CSD_IPI_BROADCAST_RETRIES\t16\n"
        "#define CSD_STUCK_FIRST_NS\t\t(10ULL * NSEC_PER_SEC)\n"
        "#define CSD_STUCK_AGAIN_NS\t\t(30ULL * NSEC_PER_SEC)\n"
        "#define CSD_STUCK_MAX_REPORTS\t\t12\n"
        "\n"
        "static atomic_t csd_stuck_reports = ATOMIC_INIT(0);\n"
        "\n"
        "static noinline void csd_lock_wait_cpu_slow(call_single_data_t *csd, int cpu)\n"
        "{\n"
        "\tu64 ts0 = sched_clock();\n"
        "\tu64 next = ts0 + CSD_STUCK_FIRST_NS;\n"
        "\tu64 next_retry = ts0 + CSD_IPI_RETRY_NS;\n"
        "\tunsigned int retries = 0;\n"
        "\tunsigned int spins = 0;\n"
        "\tbool reported = false;\n"
        "\tu64 now;\n"
        "\n"
        "\twhile (READ_ONCE(csd->node.u_flags) & CSD_FLAG_LOCK) {\n"
        "\t\t/* Two CPUs waiting on one another must not depend on a\n"
        "\t\t * second interrupt edge to run already-queued work. */\n"
        "\t\tif (unlikely(!llist_empty(this_cpu_ptr(&call_single_queue)))) {\n"
        "\t\t\tunsigned long flags;\n"
        "\n"
        "\t\t\tlocal_irq_save(flags);\n"
        "\t\t\tflush_smp_call_function_queue(false);\n"
        "\t\t\tlocal_irq_restore(flags);\n"
        "\t\t\tif (!(READ_ONCE(csd->node.u_flags) & CSD_FLAG_LOCK))\n"
        "\t\t\t\tbreak;\n"
        "\t\t}\n"
        "\n"
        "\t\tcpu_relax();\n"
        "\n"
        "\t\tif (++spins & 0xff)\n"
        "\t\t\tcontinue;\n"
        "\n"
        "\t\tnow = sched_clock();\n"
        "\t\tif (now >= next_retry) {\n"
        "\t\t\tarch_send_call_function_single_ipi(cpu);\n"
        "\t\t\tretries++;\n"
        "\t\t\tif (!(retries % CSD_IPI_BROADCAST_RETRIES))\n"
        "\t\t\t\tarch_send_call_function_ipi_mask(cpu_online_mask);\n"
        "\t\t\tnext_retry = now + CSD_IPI_RETRY_NS;\n"
        "\t\t}\n"
        "\n"
        "\t\tif (now < next)\n"
        "\t\t\tcontinue;\n"
        "\t\tnext = now + CSD_STUCK_AGAIN_NS;\n"
        "\n"
        "\t\tif (atomic_inc_return(&csd_stuck_reports) > CSD_STUCK_MAX_REPORTS)\n"
        "\t\t\tcontinue;\n"
        "\n"
        "\t\treported = true;\n"
        "\t\tpr_alert(\"csd: CPU%d stuck %llums on CPU%d retries=%u\\n\",\n"
        "\t\t\t raw_smp_processor_id(),\n"
        "\t\t\t div_u64(now - ts0, NSEC_PER_MSEC), cpu, retries);\n"
        "\t\tpr_alert(\"csd: fn=%pS\\n\", READ_ONCE(csd->func));\n"
        "\t\tdump_cpu_task(cpu);\n"
        "\t\tdump_stack();\n"
        "\t\tpr_alert(\"csd: SUMMARY CPU%d waits %llums on CPU%d fn=%ps retries=%u\\n\",\n"
        "\t\t\t raw_smp_processor_id(),\n"
        "\t\t\t div_u64(now - ts0, NSEC_PER_MSEC), cpu,\n"
        "\t\t\t READ_ONCE(csd->func), retries);\n"
        "\t}\n"
        "\n"
        "\tif (unlikely(reported)) {\n"
        "\t\tpr_alert(\"csd: CPU%d unstuck after %llums (CPU%d ran it)\\n\",\n"
        "\t\t\t raw_smp_processor_id(),\n"
        "\t\t\t div_u64(sched_clock() - ts0, NSEC_PER_MSEC), cpu);\n"
        "\t\tatomic_set(&csd_stuck_reports, 0);\n"
        "\t}\n"
        "}\n"
        "\n"
        "static __always_inline void csd_lock_wait_cpu(call_single_data_t *csd, int cpu)\n"
        "{\n"
        "\tif (unlikely(READ_ONCE(csd->node.u_flags) & CSD_FLAG_LOCK))\n"
        "\t\tcsd_lock_wait_cpu_slow(csd, cpu);\n"
        "\tsmp_acquire__after_ctrl_dep();\n"
        "}\n"
        "\n"
        "static __always_inline void csd_lock(call_single_data_t *csd)\n"
    )
    s = s.replace(anchor, insert, 1)

    old1 = ("\terr = generic_exec_single(cpu, csd);\n"
            "\n"
            "\tif (wait)\n"
            "\t\tcsd_lock_wait(csd);\n")
    new1 = ("\terr = generic_exec_single(cpu, csd);\n"
            "\n"
            "\tif (wait)\n"
            "\t\tcsd_lock_wait_cpu(csd, cpu);\n")
    if old1 not in s:
        raise SystemExit(f"error: {p}: smp_call_function_single wait not found")
    s = s.replace(old1, new1, 1)

    old2 = ("\t\tfor_each_cpu(cpu, cfd->cpumask) {\n"
            "\t\t\tcall_single_data_t *csd;\n"
            "\n"
            "\t\t\tcsd = per_cpu_ptr(cfd->csd, cpu);\n"
            "\t\t\tcsd_lock_wait(csd);\n"
            "\t\t}\n")
    new2 = ("\t\tfor_each_cpu(cpu, cfd->cpumask) {\n"
            "\t\t\tcall_single_data_t *csd;\n"
            "\n"
            "\t\t\tcsd = per_cpu_ptr(cfd->csd, cpu);\n"
            "\t\t\tcsd_lock_wait_cpu(csd, cpu);\n"
            "\t\t}\n")
    if old2 not in s:
        raise SystemExit(f"error: {p}: smp_call_function_many_cond wait not found")
    s = s.replace(old2, new2, 1)
    p.write_text(s)
    print(f"    {p.name}: CSD/IPI progress recovery applied")


def main():
    if len(sys.argv) != 2:
        print("usage: fix-smp-hardware.py <kernel-tree>", file=sys.stderr)
        return 2
    kd = pathlib.Path(sys.argv[1])
    if not (kd / "kernel/smp.c").is_file():
        raise SystemExit(f"error: no kernel tree at {kd}")
    fix_vfp_save_state(kd)
    fix_bottom_lcd(kd)
    fix_smp_send_stop(kd)
    fix_csd_recovery(kd)
    return 0


if __name__ == "__main__":
    sys.exit(main())
