#!/usr/bin/env python3
"""
fix-smp-armv6k.py - userspace source fixes for SMP on the ARM11 MPCore
(ARMv6K, Thumb-1 only) in the CM7.2 (Gingerbread) and CM6 (Froyo) trees.

The BoardConfig.mk files build with ARCH_ARM_HAVE_TLS_REGISTER := true and
TARGET_CPU_SMP := true, and with the GCC CPU target set to `mpcore`
(ARMv6K).  Upstream Android only used the hardware TLS register and SMP
barriers on ARMv7-A (Thumb-2), so a few headers need the ARMv6K path:

  * bionic_tls.h: `mrc p15, 0, r0, c13, c0, 3` cannot be assembled in
    Thumb-1 (the ARMv6K PXA/ARM11 Thumb ISA has no coprocessor instructions).
    Most libc and OpenGL files are compiled as Thumb, so the Thumb path
    calls the kernel kuser TLS helper at 0xffff0fe0 instead - kuser_init()
    patches that helper to the same `mrc ... c13, c0, 3` when HWCAP_TLS is
    advertised (arch/arm/kernel/traps.c).  ARM-mode files keep the inline
    mrc.

  * bionic_atomic_inline.h (CM7): the ARMv6 SMP full barrier is CP15
    c7,c10,5 instead of ARMv7 `dmb`; in Thumb-1 it calls the kernel
    kuser memory-barrier helper at 0xffff0fa0.

  * system/core/include/cutils/atomic-arm.h (CM7): same Thumb split; the
    existing `#else` branch already calls the 0xffff0fa0 kuser helper.

  * dalvik mterp (CM7): upstream left SMP_DMB empty for the pre-ARMv7
    interpreter ("not meaningful pre-ARMv6K").  Fill it with the ARMv6
    barrier for the volatile field handlers.  r2 is scratch at all of those
    barrier points except IPUT_OBJECT_VOLATILE and SPUT_OBJECT_VOLATILE, where
    r1 / r3 are the free registers (their card-table pointer in r2 is live).

Gingerbread's ARMv6 JIT (`WITH_JIT := true`) additionally errors out in
armv6-vfp/ArchVariant.c when ANDROID_SMP != 0: its Thumb-1 trace code cannot
encode the barrier.  The device BoardConfig disables the JIT for the SMP
build; the interpreter carries the barriers above.

Idempotent; works on both the CM7 and CM6 source trees (CM7-only files are
skipped when absent).
"""

import pathlib
import sys

MARK = "[3ds-smp-armv6k]"


def patch_text(path, old, new, what, already=None):
    s = path.read_text()
    if already is not None and already in s:
        print(f"    {path.name}: {what} already patched")
        return
    if old not in s:
        raise SystemExit(f"error: {path}: anchor for {what} not found")
    if s.count(old) != 1:
        raise SystemExit(f"error: {path}: anchor for {what} is not unique")
    path.write_text(s.replace(old, new, 1))
    print(f"    {path.name}: {what} patched")


def fix_bionic_tls(path):
    insert_anchor = "/* get the TLS */\n#ifdef __arm__\n"
    insert = (
        "/* get the TLS */\n"
        "#ifdef __arm__\n"
        f"/* {MARK} ARMv6K Thumb-1 cannot encode the coprocessor TLS\n"
        " * instructions; call the kernel kuser TLS helper (patched to\n"
        " * mrc p15, 0, r0, c13, c0, 3 by kuser_init when HWCAP_TLS is set).\n"
        " * ARM-mode compilation keeps the inline mrc below. */\n"
        "typedef volatile void* (__cyano_kernel_get_tls_t)(void);\n"
        "#define __cyano_kernel_get_tls() \\\n"
        "    ((volatile void*)(*(__cyano_kernel_get_tls_t *)0xffff0fe0)())\n"
    )
    s = path.read_text()
    if MARK in s:
        print(f"    {path.name}: already patched")
        return
    if insert_anchor not in s:
        raise SystemExit(f"error: {path}: get-the-TLS anchor not found")
    s = s.replace(insert_anchor, insert, 1)

    if "LIBC_STATIC" in s:
        # CM7 / Gingerbread layout.
        old = (
            "#    ifdef HAVE_ARM_TLS_REGISTER\n"
            " /* We can read the address directly from a coprocessor\n"
            "  * register, which avoids touching the data cache\n"
            "  * completely.\n"
            "  */\n"
            "#      define __get_tls() \\\n"
            "    ({ register unsigned int __val asm(\"r0\"); \\\n"
            "       asm (\"mrc p15, 0, r0, c13, c0, 3\" : \"=r\"(__val) ); \\\n"
            "       __val = __munge_tls(__val); \\\n"
            "       (volatile void*)__val; })\n"
            "#    else /* !HAVE_ARM_TLS_REGISTER */\n"
        )
        new = (
            "#    ifdef HAVE_ARM_TLS_REGISTER\n"
            "#      if defined(__thumb__)\n"
            "#        define __get_tls() __cyano_kernel_get_tls()\n"
            "#      else\n"
            " /* We can read the address directly from a coprocessor\n"
            "  * register, which avoids touching the data cache\n"
            "  * completely.\n"
            "  */\n"
            "#        define __get_tls() \\\n"
            "    ({ register unsigned int __val asm(\"r0\"); \\\n"
            "       asm (\"mrc p15, 0, r0, c13, c0, 3\" : \"=r\"(__val) ); \\\n"
            "       __val = __munge_tls(__val); \\\n"
            "       (volatile void*)__val; })\n"
            "#      endif\n"
            "#    else /* !HAVE_ARM_TLS_REGISTER */\n"
        )
    else:
        # CM6 / Froyo layout.
        old = (
            "#  ifdef HAVE_ARM_TLS_REGISTER\n"
            "#    define __get_tls() \\\n"
            "    ({ register unsigned int __val asm(\"r0\"); \\\n"
            "       asm (\"mrc p15, 0, r0, c13, c0, 3\" : \"=r\"(__val) ); \\\n"
            "       __val = __munge_tls(__val); \\\n"
            "       (volatile void*)__val; })\n"
            "#  else /* !HAVE_ARM_TLS_REGISTER */\n"
        )
        new = (
            "#  ifdef HAVE_ARM_TLS_REGISTER\n"
            "#    if defined(__thumb__)\n"
            "#      define __get_tls() __cyano_kernel_get_tls()\n"
            "#    else\n"
            "#      define __get_tls() \\\n"
            "    ({ register unsigned int __val asm(\"r0\"); \\\n"
            "       asm (\"mrc p15, 0, r0, c13, c0, 3\" : \"=r\"(__val) ); \\\n"
            "       __val = __munge_tls(__val); \\\n"
            "       (volatile void*)__val; })\n"
            "#    endif\n"
            "#  else /* !HAVE_ARM_TLS_REGISTER */\n"
        )
    if old not in s:
        raise SystemExit(f"error: {path}: HAVE_ARM_TLS_REGISTER block not found")
    path.write_text(s.replace(old, new, 1))
    print(f"    {path.name}: armv6k Thumb TLS helper patched")


def fix_bionic_atomic_inline(path):
    old = (
        "#if defined(__ARM_HAVE_DMB)\n"
        "# define _ANDROID_MEMBAR_FULL_SMP() \\\n"
        "    do { __asm__ __volatile__ (\"dmb\" ::: \"memory\"); } while (0)\n"
        "#else\n"
        "# define _ANDROID_MEMBAR_FULL_SMP()  ARM_SMP_defined_but_no_DMB()\n"
        "#endif\n"
    )
    new = (
        "#if defined(__ARM_HAVE_DMB)\n"
        "# define _ANDROID_MEMBAR_FULL_SMP() \\\n"
        "    do { __asm__ __volatile__ (\"dmb\" ::: \"memory\"); } while (0)\n"
        "#elif defined(__ARM_HAVE_LDREX_STREX) && !defined(__thumb__)\n"
        f"/* {MARK} ARMv6 DMB is CP15 c7,c10,5 */\n"
        "# define _ANDROID_MEMBAR_FULL_SMP() \\\n"
        "    do { __asm__ __volatile__ (\"mcr p15, 0, %0, c7, c10, 5\" :: \"r\" (0) : \"memory\"); } while (0)\n"
        "#elif defined(__ARM_HAVE_LDREX_STREX)\n"
        "/* Thumb-1 has no MCR; call the kernel memory-barrier helper. */\n"
        "# define _ANDROID_MEMBAR_FULL_SMP() \\\n"
        "    do { void (*__mb)(void) = (void (*)(void))0xffff0fa0; __mb(); } while (0)\n"
        "#else\n"
        "# define _ANDROID_MEMBAR_FULL_SMP()  ARM_SMP_defined_but_no_DMB()\n"
        "#endif\n"
    )
    patch_text(path, old, new, "ARMv6K SMP memory barriers", already=MARK)


def fix_cutils_atomic_arm(path):
    old = (
        "#elif defined(__ARM_HAVE_LDREX_STREX)\n"
        "extern inline void android_memory_barrier(void)\n"
        "{\n"
        "    __asm__ __volatile__ (\"mcr p15, 0, %0, c7, c10, 5\"\n"
        "                          : : \"r\" (0) : \"memory\");\n"
        "}\n"
    )
    new = (
        f"/* {MARK} Thumb-1 cannot encode the ARM-mode mcr; fall through to\n"
        " * the kernel kuser memory-barrier helper below. */\n"
        "#elif defined(__ARM_HAVE_LDREX_STREX) && !defined(__thumb__)\n"
        "extern inline void android_memory_barrier(void)\n"
        "{\n"
        "    __asm__ __volatile__ (\"mcr p15, 0, %0, c7, c10, 5\"\n"
        "                          : : \"r\" (0) : \"memory\");\n"
        "}\n"
    )
    patch_text(path, old, new, "ARMv6K SMP memory barrier", already=MARK)


SMP_DMB_OLD = (
    "/*\n"
    " * Macro for data memory barrier; not meaningful pre-ARMv6K.\n"
    " */\n"
    ".macro  SMP_DMB\n"
    ".endm\n"
)

SMP_DMB_NEW = (
    "/*\n"
    f" * Macro for data memory barrier (ARMv6K).  {MARK}\n"
    " * ARMv6K has no DMB instruction; CP15 c7,c10,5 is the ARMv6 DMB.\n"
    " * r2 is free at every barrier below except the two object-put handlers,\n"
    " * which pass r1 / r3 instead (their r2 card-table ptr is live).\n"
    " */\n"
    ".macro  SMP_DMB\n"
    "#if ANDROID_SMP != 0\n"
    "    mcr     p15, 0, r2, c7, c10, 5\n"
    "#endif\n"
    ".endm\n"
    "\n"
    ".macro  SMP_DMB_R1\n"
    "#if ANDROID_SMP != 0\n"
    "    mcr     p15, 0, r1, c7, c10, 5\n"
    "#endif\n"
    ".endm\n"
    "\n"
    ".macro  SMP_DMB_R3\n"
    "#if ANDROID_SMP != 0\n"
    "    mcr     p15, 0, r3, c7, c10, 5\n"
    "#endif\n"
    ".endm\n"
)


def patch_continuation_macro(text, name, macro):
    """Replace SMP_DMB in the '/* continuation for OP_... */' section."""
    start_marker = f"/* continuation for {name} */"
    start = text.index(start_marker)
    end = text.find("\n/* continuation for ", start + len(start_marker))
    if end < 0:
        end = text.find("\n/* File:", start + len(start_marker))
    if end < 0:
        end = len(text)
    block = text[start:end]
    if macro in block:
        return text
    if "SMP_DMB" not in block:
        raise SystemExit(f"error: {start_marker}: no SMP_DMB in section")
    return text[:start] + block.replace("SMP_DMB", macro) + text[end:]


def fix_mterp(root):
    plat = root / "dalvik/vm/mterp/armv5te/platform.S"
    gen = root / "dalvik/vm/mterp/out/InterpAsm-armv6-vfp.S"
    # Froyo (CM6) mterp predates the upstream ANDROID_SMP barrier macros: its
    # platform.S has no SMP_DMB and its opcode files have no barrier includes.
    # Nothing to patch there (only TLS/atomics matter on Froyo).
    plat_bytes = plat.read_bytes() if plat.exists() else b""
    if MARK.encode() not in plat_bytes and SMP_DMB_OLD.encode() not in plat_bytes:
        print("    mterp: no upstream SMP_DMB macro (Froyo layout), skipped")
        return

    for p in (plat, gen):
        if not p.exists():
            print(f"    {p.name}: absent, skipped")
            continue
        patch_text(p, SMP_DMB_OLD, SMP_DMB_NEW, "mterp SMP_DMB", already=MARK)

    # The two object-put volatile handlers must not clobber r2.
    for name, macro in (("OP_IPUT_OBJECT_VOLATILE.S", "SMP_DMB_R1"),
                        ("OP_SPUT_OBJECT_VOLATILE.S", "SMP_DMB_R3")):
        p = root / "dalvik/vm/mterp/armv5te" / name
        if not p.exists():
            continue
        s = p.read_text()
        if macro in s:
            print(f"    {name}: already patched")
            continue
        if '{"barrier":"SMP_DMB"}' not in s:
            raise SystemExit(f"error: {p}: barrier include not found")
        p.write_text(s.replace('{"barrier":"SMP_DMB"}',
                               '{"barrier":"%s"}' % macro, 1))
        print(f"    {name}: barrier -> {macro} patched")

    if gen.exists():
        s = gen.read_text()
        if "/* continuation for OP_IPUT_OBJECT_VOLATILE */" not in s:
            print(f"    {gen.name}: no volatile handlers, skipped")
        else:
            s2 = patch_continuation_macro(s, "OP_IPUT_OBJECT_VOLATILE", "SMP_DMB_R1")
            s2 = patch_continuation_macro(s2, "OP_SPUT_OBJECT_VOLATILE", "SMP_DMB_R3")
            if s2 == s:
                print(f"    {gen.name}: handler barriers already patched")
            else:
                gen.write_text(s2)
                print(f"    {gen.name}: handler barriers patched")


def main():
    if len(sys.argv) != 2:
        print("usage: fix-smp-armv6k.py <CM7/CM6 source tree>", file=sys.stderr)
        return 2
    root = pathlib.Path(sys.argv[1])
    if not (root / "build").is_dir():
        raise SystemExit(f"error: no Android tree at {root}")
    print(f"  ARMv6K SMP fixes in {root}")
    fix_bionic_tls(root / "bionic/libc/private/bionic_tls.h")
    p = root / "bionic/libc/private/bionic_atomic_inline.h"
    if p.exists():
        fix_bionic_atomic_inline(p)
    p = root / "system/core/include/cutils/atomic-arm.h"
    if p.exists():
        fix_cutils_atomic_arm(p)
    if (root / "dalvik/vm/mterp").is_dir():
        fix_mterp(root)
    return 0


if __name__ == "__main__":
    sys.exit(main())
