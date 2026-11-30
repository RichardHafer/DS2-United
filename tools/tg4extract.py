#!/usr/bin/env python3
"""
tg4extract.py - convert Visceral .tg4h/.tg4d texture pairs to .dds

Do NOT use Gibbed.Visceral.ConvertTG4.exe for this. It is a debug stub: it
ignores its command line, always opens a hardcoded "eurostileltstdbold32.tg4d",
and assumes that texture's 1024x512 dimensions for every input. It therefore
produces wrong-sized images for everything and access-violates on any texture
smaller than 1024x512.

The .tg4d payload is already DXT block data, so no decompression is needed -
this writes a DDS header in front of it. DDS keeps the full mip chain and opens
in Photoshop / GIMP / Paint.NET / Noesis / DirectXTex.

TG4H HEADER (little-endian, verified against the MP player suit textures)
  0x1C  u32     payload size (matches the .tg4d file size exactly)
  0x20  u16     width
  0x22  u16     height
  ~0x44 string  format: "DXT1c", "DXT5", "RGBA"
  then          NUL-separated source group and texture name

A texture is two files sharing a base name with consecutive numeric prefixes,
as StrUnpack writes them:
  tg4h/0024_playersecuritymp_c.tg4h
  tg4d/0025_playersecuritymp_c.tg4d

Usage:
  python tg4extract.py <unpacked_stream_dir> [-o OUTDIR] [-n NAME]
"""

import argparse
import os
import re
import struct
import sys

PREFIX = re.compile(r'^\d+_')
FMT_RE = re.compile(rb'(DXT1c|DXT1|DXT3|DXT5|RGBA|ARGB)')

# format -> (dds fourcc or None for uncompressed, bytes per 4x4 block)
FORMATS = {
    'DXT1c': (b'DXT1', 8),
    'DXT1':  (b'DXT1', 8),
    'DXT3':  (b'DXT3', 16),
    'DXT5':  (b'DXT5', 16),
    'RGBA':  (None, 4),          # 4 bytes per pixel, uncompressed
    'ARGB':  (None, 4),
}


def base_name(fn):
    return PREFIX.sub('', os.path.splitext(os.path.basename(fn))[0])


def parse_header(path):
    d = open(path, 'rb').read()
    size = struct.unpack_from('<I', d, 0x1C)[0]
    width, height = struct.unpack_from('<HH', d, 0x20)
    m = FMT_RE.search(d)
    fmt = m.group(1).decode() if m else None
    return {'size': size, 'width': width, 'height': height, 'fmt': fmt}


def mip_count(w, h, bpb, fmt, payload):
    """Number of mip levels whose total matches the payload, else 1."""
    total, n, mw, mh = 0, 0, w, h
    while True:
        if fmt in ('RGBA', 'ARGB'):
            lvl = mw * mh * 4
        else:
            lvl = max(1, (mw + 3) // 4) * max(1, (mh + 3) // 4) * bpb
        if total + lvl > payload:
            break
        total += lvl
        n += 1
        if mw == 1 and mh == 1:
            break
        mw = max(1, mw // 2)
        mh = max(1, mh // 2)
    return max(1, n), total


def dds_header(w, h, fmt, mips, linear):
    fourcc, _ = FORMATS[fmt]
    flags = 0x1 | 0x2 | 0x4 | 0x1000          # CAPS HEIGHT WIDTH PIXELFORMAT
    flags |= 0x20000                          # MIPMAPCOUNT
    flags |= 0x80000 if fourcc else 0x8        # LINEARSIZE : PITCH
    caps = 0x1000                             # TEXTURE
    if mips > 1:
        caps |= 0x400000 | 0x8                # MIPMAP COMPLEX

    hdr = bytearray()
    hdr += b'DDS '
    hdr += struct.pack('<7I', 124, flags, h, w, linear, 0, mips)
    hdr += b'\x00' * 44                        # dwReserved1[11]
    if fourcc:
        hdr += struct.pack('<3I', 32, 0x4, int.from_bytes(fourcc, 'little'))
        hdr += struct.pack('<5I', 0, 0, 0, 0, 0)
    else:
        hdr += struct.pack('<2I', 32, 0x41)    # RGB | ALPHAPIXELS
        hdr += struct.pack('<6I', 0, 32,
                           0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
    hdr += struct.pack('<5I', caps, 0, 0, 0, 0)
    assert len(hdr) == 128, len(hdr)
    return bytes(hdr)


def find_pairs(root):
    heads, datas = {}, {}
    for dirpath, _dirs, files in os.walk(root):
        for fn in files:
            low = fn.lower()
            if low.endswith('.tg4h'):
                heads[base_name(fn)] = os.path.join(dirpath, fn)
            elif low.endswith('.tg4d'):
                datas[base_name(fn)] = os.path.join(dirpath, fn)
    pairs = {k: (heads[k], datas[k]) for k in sorted(set(heads) & set(datas))}
    return pairs, set(heads) ^ set(datas)


def convert(name, head, data, outdir):
    h = parse_header(head)
    payload = os.path.getsize(data)
    if h['fmt'] not in FORMATS:
        return None, 'unknown format %r' % h['fmt']
    if not h['width'] or not h['height']:
        return None, 'bad dimensions %sx%s' % (h['width'], h['height'])
    if h['size'] != payload:
        return None, ('header says %d bytes, .tg4d is %d'
                      % (h['size'], payload))

    _, bpb = FORMATS[h['fmt']]
    mips, used = mip_count(h['width'], h['height'], bpb, h['fmt'], payload)
    if h['fmt'] in ('RGBA', 'ARGB'):
        linear = h['width'] * 4
    else:
        linear = max(1, (h['width'] + 3) // 4) * max(1, (h['height'] + 3) // 4) * bpb

    os.makedirs(outdir, exist_ok=True)
    out = os.path.join(outdir, name + '.dds')
    with open(out, 'wb') as f:
        f.write(dds_header(h['width'], h['height'], h['fmt'], mips, linear))
        with open(data, 'rb') as src:
            while True:
                chunk = src.read(1 << 20)
                if not chunk:
                    break
                f.write(chunk)
    return (out, h, mips, used, payload), None


def main():
    ap = argparse.ArgumentParser(description='Visceral .tg4h/.tg4d -> .dds')
    ap.add_argument('input', help='unpacked stream dir (or any dir with pairs)')
    ap.add_argument('-o', '--out', default='dds', help='output dir (default: dds)')
    ap.add_argument('-n', '--name', action='append', help='only this base name')
    args = ap.parse_args()

    pairs, orphans = find_pairs(args.input)
    if args.name:
        pairs = {k: v for k, v in pairs.items() if k in set(args.name)}
    if not pairs:
        sys.exit('no complete .tg4h/.tg4d pairs under %s' % args.input)

    print('%d texture pair(s)' % len(pairs))
    if orphans:
        print('%d unpaired file(s) skipped' % len(orphans))
    print('%-40s %-7s %-11s %-5s %s' % ('NAME', 'FORMAT', 'SIZE', 'MIPS', 'NOTE'))

    ok = bad = 0
    for name, (head, data) in pairs.items():
        res, err = convert(name, head, data, args.out)
        if err:
            bad += 1
            print('%-40s FAILED: %s' % (name, err))
            continue
        ok += 1
        _out, h, mips, used, payload = res
        note = '' if used == payload else '%d trailing byte(s)' % (payload - used)
        print('%-40s %-7s %-11s %-5d %s'
              % (name, h['fmt'], '%dx%d' % (h['width'], h['height']), mips, note))

    print('\n%d written to %s, %d failed' % (ok, os.path.abspath(args.out), bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
