#!/usr/bin/env python3
"""Check a 3Beans 400x480 combined screenshot for rendered bottom-screen content.

3Beans' emu:screenshot() writes an 8-bit RGBA PNG with a 400x240 top screen
(kernel console) over a 400x240 bottom screen (Android).  A black bottom screen
means the framework has not flipped a frame yet; non-black content is the visual
boot marker (boot animation / launcher).

Stdlib only, so it can be called from Lua during emulation and from the host
verifiers afterwards.  Exit 0 when the bottom screen has meaningful content
(`--launcher` requires a fuller launcher/boot-animation frame), 1 otherwise;
prints one JSON summary line to stdout.
"""
import json
import struct
import sys
import zlib

WIDTH = 400
HEIGHT = 480
BPP = 4


def decode_png(path):
    """Decode a 3Beans 400x480 RGBA PNG into a list of unfiltered scanlines."""
    data = open(path, 'rb').read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError(f'not a PNG: {path}')
    offset, idat = 8, bytearray()
    width = height = depth = color_type = None
    while offset < len(data):
        if offset + 12 > len(data):
            raise ValueError(f'truncated PNG chunk header at offset {offset}: {path}')
        size = struct.unpack('>I', data[offset:offset + 4])[0]
        kind = data[offset + 4:offset + 8]
        if offset + 8 + size + 4 > len(data):
            raise ValueError(f'truncated PNG chunk {kind!r} at offset {offset}: {path}')
        payload = data[offset + 8:offset + 8 + size]
        offset += size + 12
        if kind == b'IHDR':
            if len(payload) < 10:
                raise ValueError(f'truncated PNG IHDR: {path}')
            width, height, depth, color_type = struct.unpack('>IIBB', payload[:10])
        elif kind == b'IDAT':
            idat += payload
        elif kind == b'IEND':
            break
    if (width, height, depth, color_type) != (WIDTH, HEIGHT, 8, 6):
        raise ValueError(f'unexpected PNG format {width}x{height} depth={depth} color={color_type}')

    stride = width * BPP
    raw = zlib.decompress(bytes(idat))
    expected = height * (stride + 1)
    if len(raw) < expected:
        raise ValueError(f'truncated PNG pixel data: {len(raw)} < {expected}')

    rows = []
    prev = bytearray(stride)
    pos = 0
    for y in range(height):
        filt = raw[pos]
        pos += 1
        cur = bytearray(raw[pos:pos + stride])
        pos += stride
        if filt == 1:
            for x in range(BPP, stride):
                cur[x] = (cur[x] + cur[x - BPP]) & 255
        elif filt == 2:
            for x in range(stride):
                cur[x] = (cur[x] + prev[x]) & 255
        elif filt == 3:
            for x in range(stride):
                a = cur[x - BPP] if x >= BPP else 0
                cur[x] = (cur[x] + ((a + prev[x]) >> 1)) & 255
        elif filt == 4:
            for x in range(stride):
                a = cur[x - BPP] if x >= BPP else 0
                b = prev[x]
                c = prev[x - BPP] if x >= BPP else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                cur[x] = (cur[x] + pr) & 255
        elif filt != 0:
            raise ValueError(f'unsupported PNG filter {filt}')
        rows.append(cur)
        prev = cur
    return rows


def bottom_stats(path):
    rows = decode_png(path)
    nonblack = 0
    colors = set()
    samples = 0
    top_y = HEIGHT // 2
    for y in range(top_y, HEIGHT):
        cur = rows[y]
        for x in range(0, WIDTH, 4):
            px = tuple(cur[x * BPP:x * BPP + 3])
            colors.add(px)
            if any(px):
                nonblack += 1
            samples += 1

    pct = 100.0 * nonblack / samples if samples else 0.0
    # Touch-calibration targets early in boot paint a few small shapes (3 colors,
    # ~1.4% non-black).  A launcher/boot animation fills much more of the panel.
    rendered = pct >= 0.5 or len(colors) >= 8
    launcher = pct >= 5.0 and len(colors) >= 16
    return {'path': path, 'bottom_nonblack_pct': round(pct, 3),
            'bottom_colors': len(colors), 'rendered': rendered,
            'launcher': launcher}


def main(argv):
    strict = False
    args = list(argv[1:])
    if args and args[0] == '--launcher':
        strict = True
        args = args[1:]
    if len(args) != 1:
        print('usage: check_shot.py [--launcher] PNG', file=sys.stderr)
        return 2
    try:
        stats = bottom_stats(args[0])
    except (OSError, ValueError, struct.error, zlib.error) as e:
        print(f'check-shot: {e}', file=sys.stderr)
        return 2
    print(json.dumps(stats, sort_keys=True))
    key = 'launcher' if strict else 'rendered'
    return 0 if stats[key] else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
