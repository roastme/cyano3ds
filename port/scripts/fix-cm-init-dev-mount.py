#!/usr/bin/env python3
# fix-cm-init-dev-mount.py - stop Android init mounting tmpfs over /dev.
#
# Stock init (CM6/CM7/CM9, system/core/init/init.c main()) runs
#
#     mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755");
#
# before parsing /init.rc.  On this port the initramfs /init has already
# built a tmpfs /dev by hand (the kernel's devtmpfs refuses userspace
# mknod, and the port needs the /dev/log/* names, the fb symlink and
# world-accessible ashmem/binder); a fresh tmpfs mount would hide all of
# it.  Comment the mount out in the source.  The old post-build trick
# patched the compiled init binary's "tmpfs" strings to "tmpfx" so this
# one mount failed with ENODEV; the source patch makes the intent
# explicit and needs no binary patching.
#
# Usage:
#   python3 port/scripts/fix-cm-init-dev-mount.py <CM_DIR>
#
# Idempotent: safe to run repeatedly.  Refuses unknown/changed source.

import pathlib
import sys

if len(sys.argv) != 2:
    print("usage: fix-cm-init-dev-mount.py <CM6|CM7|CM9 source tree>",
          file=sys.stderr)
    raise SystemExit(2)

CM_DIR = pathlib.Path(sys.argv[1])
INIT_C = CM_DIR / "system" / "core" / "init" / "init.c"

MARK = "[3ds] initramfs already owns /dev"
ANCHOR = 'mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755");'
PATCHED = (
    "/* [3ds] initramfs already owns /dev (built by hand before exec'ing\n"
    "     * Android init: /dev/binder, /dev/ashmem, /dev/log/*, fb symlink).\n"
    "     * Mounting tmpfs here would hide all of it.  Disabled stock mount:\n"
    "     * " + ANCHOR + " */"
)


def main() -> int:
    if not INIT_C.is_file():
        raise SystemExit("no init.c at %s (wrong CM_DIR?)" % INIT_C)
    s = INIT_C.read_text()
    if MARK in s:
        print("    init.c: /dev tmpfs mount already disabled")
        return 0
    if s.count(ANCHOR) != 1:
        raise SystemExit(
            "expected exactly one '%s' in %s, found %d - refusing to guess"
            % (ANCHOR, INIT_C, s.count(ANCHOR)))
    INIT_C.write_text(s.replace(ANCHOR, PATCHED, 1))
    print("    init.c: /dev tmpfs mount commented out (initramfs owns /dev)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
