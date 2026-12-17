#!/usr/bin/env python3
"""blocked-gzip.py - multi-member gzip compressor for the installer images.

Usage: blocked-gzip.py RAW.img OUT.gz OUT.idx [chunk_bytes]

Splits RAW into independent gzip *members* (default 8 MiB of raw data each,
deterministic: mtime=0, level 9) and writes an index of
`member raw_off comp_off comp_len zero` lines.  A multi-member .gz is a
plain valid gzip stream - `gunzip -c` (the old installer path) reads it
exactly like a single-member archive - but each member can also be inflated
on its own, so the installer can gunzip several members in parallel straight
to their partition offsets (see installer/init.sh).  Members that are all
zero are flagged and need no decompression or write at all (the mkfs ext4
image is mostly UNINIT groups; install-progress's zero-skip relied on the
same property).  The index is the sidecar, not embedded, so the .gz itself
stays a standard gzip stream.
"""
import gzip
import sys

CHUNK = 8 * 1024 * 1024


def main() -> int:
    if len(sys.argv) not in (4, 5):
        print("usage: blocked-gzip.py RAW OUT.gz OUT.idx [chunk_bytes]",
              file=sys.stderr)
        return 2
    raw_path, gz_path, idx_path = sys.argv[1:4]
    chunk = int(sys.argv[4]) if len(sys.argv) == 5 else CHUNK

    rows = []
    comp_off = 0
    with open(raw_path, "rb") as raw, open(gz_path, "wb") as out:
        member = 0
        while True:
            data = raw.read(chunk)
            if not data:
                break
            zero = 1 if not any(data) else 0
            start = out.tell()
            with gzip.GzipFile(filename="", mode="wb", fileobj=out,
                               compresslevel=9, mtime=0) as gz:
                gz.write(data)
            comp_len = out.tell() - start
            rows.append((member, member * chunk, start, comp_len, zero,
                         len(data)))
            member += 1

    with open(idx_path, "w") as idx:
        idx.write("# blocked-gzip index v1: member raw_off comp_off comp_len zero raw_len\n")
        for m, roff, coff, clen, zero, rlen in rows:
            idx.write(f"{m} {roff} {coff} {clen} {zero} {rlen}\n")
    print(f"    blocked-gzip: {member} members -> {gz_path} + {idx_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
