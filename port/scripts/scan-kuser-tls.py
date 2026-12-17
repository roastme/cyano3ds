#!/usr/bin/env python3
"""scan-kuser-tls.py - find legacy kuser-TLS-slot users in built libraries.

Usage: scan-kuser-tls.py DIR [DIR...]

After a hardware-TLS CM7/CM6 rebuild (ARCH_ARM_HAVE_TLS_REGISTER := true,
see docs/CM7.md "CPU cores and SMP") no library may load the thread pointer
from the shared kuser slot at 0xffff0ff0: on SMP that word is overwritten by
every other core's context switches.  This scans every .so (and APKs, which
are zips) under the given directories for the little-endian literal
f0 0f ff ff and reports hits.  A hit in a prebuilt third-party .so means
that .so must be rebuilt, replaced, or kept off an SMP card; libraries that
only call libc APIs are fine (their TLS goes through the rebuilt libc).
Exit status is 1 when any hit is found.
"""
import pathlib
import sys
import zipfile

NEEDLE = b"\xf0\x0f\xff\xff"  # 0xffff0ff0 little-endian


def scan_bytes(name: str, data: bytes) -> bool:
    if NEEDLE in data:
        print(f"    KUSER-TLS  {name}")
        return True
    return False


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: scan-kuser-tls.py DIR [DIR...]", file=sys.stderr)
        return 2
    hits = 0
    checked = 0
    for arg in sys.argv[1:]:
        root = pathlib.Path(arg)
        if not root.exists():
            print(f"    (missing, skipped: {root})")
            continue
        for path in sorted(root.rglob("*")):
            if not path.is_file():
                continue
            if path.suffix == ".so":
                checked += 1
                if scan_bytes(str(path), path.read_bytes()):
                    hits += 1
            elif path.suffix == ".apk":
                try:
                    zf = zipfile.ZipFile(path)
                except zipfile.BadZipFile:
                    continue
                for info in zf.infolist():
                    if info.filename.endswith(".so"):
                        checked += 1
                        if scan_bytes(f"{path}!{info.filename}",
                                      zf.read(info.filename)):
                            hits += 1
    print(f"    scan-kuser-tls: checked {checked} libraries, {hits} hit(s) "
          f"for 0xffff0ff0")
    return 1 if hits else 0


if __name__ == "__main__":
    raise SystemExit(main())
