#!/usr/bin/env python3
"""

fix-thread-size.py - 16 KiB kernel stacks

ARM's default 8 KiB stack can overflow in interrupt/softirq paths,
corrupting thread_info below the stack (CONFIG_THREAD_INFO_IN_TASK
is off) without reaching the stack-protector epilogue: a silent hang.

Use 16 KiB stacks (the KASAN configuration), at ~8 KiB per task.

Idempotent.
"""

import sys
import pathlib

OLD = """#ifdef CONFIG_KASAN
/*
 * KASan uses a lot of extra stack space so the thread size order needs to
 * be increased.
 */
#define THREAD_SIZE_ORDER\t2
#else
#define THREAD_SIZE_ORDER\t1
#endif
"""

NEW = """/*
 * 16 KiB kernel stacks (see fix-thread-size.py in the port).
 *
 * The port had a silent hard freeze under heavy Android framework load with no
 * oops/hung-task/softlockup/stack-protector report; a kernel stack overflow in
 * the interrupt path produces exactly that signature.  ARM already uses 16 KiB
 * stacks for KASAN, so this is the proven configuration.
 */
#define THREAD_SIZE_ORDER\t2
"""

MARK = "16 KiB kernel stacks"


def main():
    if len(sys.argv) < 2:
        print("usage: fix-thread-size.py <kernel-tree>", file=sys.stderr)
        return 2
    kd = pathlib.Path(sys.argv[1])
    p = kd / "arch/arm/include/asm/thread_info.h"
    if not p.exists():
        print(f"error: {p} not found", file=sys.stderr)
        return 1
    s = p.read_text()
    if MARK in s:
        print("    thread_info.h: already using 16 KiB stacks")
        return 0
    if OLD not in s:
        print("error: thread_info.h: THREAD_SIZE_ORDER block not found",
              file=sys.stderr)
        return 1
    p.write_text(s.replace(OLD, NEW, 1))
    print("    thread_info.h: THREAD_SIZE_ORDER 1 -> 2 (16 KiB stacks)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
