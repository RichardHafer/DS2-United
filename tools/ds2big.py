#!/usr/bin/env python3
"""
ds2big.py - Dead Space 2 .DAT (BIGH) reader / patcher / repacker.

FORMAT (all fields big-endian)
------------------------------
  0x00  char[4]  'BIGH'
  0x04  u32      unknown archive id. Not a size, not a checksum of the table.
                 The game does not validate it - DS2DAT10.DAT has been resized
                 by +66 MB by a mod installer without it being updated and the
                 game still loads. Preserved verbatim on rebuild.
  0x08  u32      file count
  0x0c  u32      data offset (== 16 + count*12 + 8)
  0x10  entry[count] { u32 offset; u32 size; u32 nameHash; }
                 SORTED BY nameHash ASCENDING - the game binary-searches it.
  ...   char[4]  'L283'
        u32      0x00000515
  data: first payload at align(dataOffset, 2048); each following payload at
        align(prevOffset + prevSize, 2048); `size` is the true byte size and
        the gap up to the next 2048 boundary is zero padding. The LAST payload
        is not padded - the archive ends exactly at lastOffset + lastSize, so
        the file size itself need not be sector-aligned.

  The same hash may appear more than once (the same asset packed twice for
  streaming locality) - DS2DAT7/8/9 do this. Such pairs are kept in their
  original table order.

  nameHash = sdbm(path.lower() with '\\' separators), 32-bit.

Verified against DS2DAT0/1/2/7/8/9/10 of the Steam release.
"""

import argparse
import glob
import json
import os
import shutil
import struct
import sys
import hashlib

ALIGN = 2048
TAIL = b'L283\x15\x05\x00\x00'


def sdbm(s):
    """DS2 archive name hash."""
    if isinstance(s, str):
        s = s.lower().replace('/', '\\').encode('utf-8')
    h = 0
    for c in s:
        h = (c + (h << 6) + (h << 16) - h) & 0xffffffff
    return h


def align_up(n, a=ALIGN):
    return (n + a - 1) // a * a


class Entry:
    __slots__ = ('offset', 'size', 'hash', 'name', 'source', 'index')

    def __init__(self, offset, size, hash_, name=None, source=None, index=0):
        self.offset = offset
        self.size = size
        self.hash = hash_
        self.name = name
        self.source = source   # path on disk to pull new data from, or None
        self.index = index     # original slot in the entry table (tie-break)

    def label(self):
        return self.name or '0x%08X' % self.hash


class BigFile:
    def __init__(self, path):
        self.path = path
        self.filesize = os.path.getsize(path)
        with open(path, 'rb') as f:
            hdr = f.read(16)
            if hdr[:4] != b'BIGH':
                raise ValueError('%s: not a BIGH archive (magic %r)' % (path, hdr[:4]))
            self.unknown, count, self.dataoff = struct.unpack('>III', hdr[4:16])
            raw = f.read(count * 12)
            self.tail = f.read(self.dataoff - 16 - count * 12)
        self.entries = [Entry(*struct.unpack_from('>III', raw, i * 12), index=i)
                        for i in range(count)]

    # ---------------------------------------------------------------- naming
    def resolve_names(self, names):
        for e in self.entries:
            e.name = names.get(e.hash)

    def find(self, ident):
        """ident may be a path, a bare filename, or 0xHASH."""
        if ident.lower().startswith('0x'):
            h = int(ident, 16)
            for e in self.entries:
                if e.hash == h:
                    return e
            raise KeyError('no entry with hash %s' % ident)
        h = sdbm(ident)
        for e in self.entries:
            if e.hash == h:
                return e
        low = ident.lower().replace('/', '\\')
        hits = [e for e in self.entries
                if e.name and (e.name.lower() == low
                               or e.name.lower().endswith('\\' + low))]
        if len(hits) == 1:
            return hits[0]
        if len(hits) > 1:
            raise KeyError('%r is ambiguous:\n  ' % ident
                           + '\n  '.join(e.name for e in hits))
        raise KeyError('%r not found (hash would be 0x%08X)' % (ident, h))

    # ---------------------------------------------------------------- checks
    def verify(self):
        """Returns (problems, holes). Empty problems == stock-shaped archive."""
        problems = []
        if self.tail != TAIL:
            problems.append('unexpected tail %r' % self.tail)
        exp_dataoff = 16 + len(self.entries) * 12 + 8
        if self.dataoff != exp_dataoff:
            problems.append('dataOffset %d != expected %d' % (self.dataoff, exp_dataoff))
        for i in range(len(self.entries) - 1):
            if self.entries[i].hash > self.entries[i + 1].hash:
                problems.append('entry table not sorted by hash at index %d' % i)
                break
        byoff = sorted(self.entries, key=lambda e: e.offset)
        holes = []
        cursor = align_up(self.dataoff)
        if byoff and byoff[0].offset != cursor:
            holes.append((cursor, byoff[0].offset - cursor))
        for i, e in enumerate(byoff):
            if e.offset % ALIGN:
                problems.append('%s: offset %d not %d-aligned' % (e.label(), e.offset, ALIGN))
            if e.offset + e.size > self.filesize:
                problems.append('%s: runs past EOF' % e.label())
            if i + 1 < len(byoff):
                nxt = align_up(e.offset + e.size)
                if byoff[i + 1].offset > nxt:
                    holes.append((nxt, byoff[i + 1].offset - nxt))
                elif byoff[i + 1].offset < nxt:
                    problems.append('%s overlaps %s' % (e.label(), byoff[i + 1].label()))
        if byoff:
            end = byoff[-1].offset + byoff[-1].size   # last payload is not padded
            if end != self.filesize:
                holes.append((end, self.filesize - end))
        return problems, holes

    # --------------------------------------------------------------- extract
    def extract(self, entry, outpath):
        os.makedirs(os.path.dirname(os.path.abspath(outpath)) or '.', exist_ok=True)
        with open(self.path, 'rb') as f, open(outpath, 'wb') as o:
            f.seek(entry.offset)
            left = entry.size
            while left:
                chunk = f.read(min(1 << 22, left))
                if not chunk:
                    raise IOError('short read')
                o.write(chunk)
                left -= len(chunk)

    # ----------------------------------------------------------- write table
    def _header_bytes(self, entries):
        out = bytearray()
        out += b'BIGH'
        out += struct.pack('>III', self.unknown, len(entries),
                           16 + len(entries) * 12 + 8)
        for e in sorted(entries, key=lambda e: (e.hash, e.index)):
            out += struct.pack('>III', e.offset, e.size, e.hash)
        out += TAIL
        pad = align_up(len(out)) - len(out)
        return bytes(out) + b'\x00' * pad


# ====================================================================== names
def load_filelists(root):
    """Load every *.filelist shipped with BigViewer -> {hash: path}."""
    names = {}
    for p in glob.glob(os.path.join(root, '**', '*.filelist'), recursive=True):
        if os.sep + '.svn' + os.sep in p:
            continue
        with open(p, 'r', encoding='utf-8', errors='replace') as f:
            for line in f:
                line = line.strip()
                if line:
                    names[sdbm(line)] = line
    return names


def default_names(game_dir):
    root = os.path.join(game_dir, 'Dead Space 2 Modding Tools', 'DS2 BigViewer', 'projects')
    if not os.path.isdir(root):
        root = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'DS2 BigViewer', 'projects')
    return load_filelists(root) if os.path.isdir(root) else {}


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 22), b''):
            h.update(chunk)
    return h.hexdigest()


# ==================================================================== actions
def cmd_list(args):
    big = BigFile(args.dat)
    big.resolve_names(default_names(args.game))
    rows = sorted(big.entries, key=lambda e: (e.name or '\xff', e.hash))
    if args.filter:
        f = args.filter.lower()
        rows = [e for e in rows if f in (e.name or '').lower() or f in ('0x%08x' % e.hash)]
    print('%-12s %-10s %-12s %s' % ('SIZE', 'HASH', 'OFFSET', 'NAME'))
    for e in rows:
        print('%-12d 0x%08X %-12d %s' % (e.size, e.hash, e.offset, e.name or '<unknown>'))
    named = sum(1 for e in big.entries if e.name)
    print('\n%d entries (%d named), archive id 0x%08X, %d bytes'
          % (len(big.entries), named, big.unknown, big.filesize))


def cmd_verify(args):
    big = BigFile(args.dat)
    big.resolve_names(default_names(args.game))
    problems, holes = big.verify()
    print('%s: %d entries, %d bytes, archive id 0x%08X'
          % (os.path.basename(args.dat), len(big.entries), big.filesize, big.unknown))
    if holes:
        waste = sum(n for _, n in holes)
        print('dead space: %d region(s), %d bytes (%.1f MB)' % (len(holes), waste, waste / 1048576))
        for off, n in holes:
            print('   at 0x%09X  %d bytes' % (off, n))
    else:
        print('dead space: none - archive is compact')
    if problems:
        print('PROBLEMS:')
        for p in problems:
            print('  ! ' + p)
        return 1
    print('structure OK')
    return 0


def cmd_extract(args):
    big = BigFile(args.dat)
    big.resolve_names(default_names(args.game))
    if args.name:
        targets = []
        for t in args.name:
            e = big.find(t)
            if not e.name and not t.lower().startswith('0x'):
                e.name = t.replace('/', '\\')   # entry not in the filelists
            targets.append(e)
    else:
        targets = big.entries
    for e in targets:
        rel = e.name or ('unknown_%08X.bin' % e.hash)
        out = os.path.join(args.out, rel.replace('\\', os.sep))
        big.extract(e, out)
        print('%10d  %s' % (e.size, rel))
    print('extracted %d file(s) to %s' % (len(targets), args.out))


def _resolve_replacements(big, pairs):
    plan = []
    for ident, src in pairs:
        e = big.find(ident)
        size = os.path.getsize(src)
        plan.append((e, src, size))
    return plan


def cmd_replace(args):
    """In-place patch: append new payload at EOF, repoint the entry.

    Only rewrites the header + appends data. Does not touch the other 1.8 GB.
    This is what 4kodda's installer does and it is the safe default.
    """
    big = BigFile(args.dat)
    big.resolve_names(default_names(args.game))
    plan = _resolve_replacements(big, args.replace)

    if args.backup:
        bak = args.dat + '.bak'
        if os.path.exists(bak) and not args.force:
            print('backup %s already exists (use --force to overwrite)' % bak)
            return 1
        print('backing up -> %s' % bak)
        shutil.copy2(args.dat, bak)

    restore = {
        'schema': 'ds2big_append_restore',
        'version': 1,
        'dat': os.path.abspath(args.dat),
        'original_file_size': big.filesize,
        'file_count': len(big.entries),
        'entries': [],
    }

    with open(args.dat, 'r+b') as f:
        f.seek(0, os.SEEK_END)
        cursor = align_up(f.tell())
        f.truncate(cursor)
        for e, src, size in plan:
            restore['entries'].append({
                'name': e.name, 'hash': '0x%08X' % e.hash,
                'old_offset': e.offset, 'old_size': e.size,
                'new_offset': cursor, 'new_size': size,
                'source': os.path.abspath(src),
                'source_sha256': sha256(src),
            })
            print('%s\n    0x%08X  %d -> %d bytes, moved to offset %d'
                  % (e.label(), e.hash, e.size, size, cursor))
            f.seek(cursor)
            with open(src, 'rb') as s:
                while True:
                    chunk = s.read(1 << 22)
                    if not chunk:
                        break
                    f.write(chunk)
            e.offset, e.size = cursor, size
            end = cursor + size
            pad = align_up(end) - end
            if pad:
                f.write(b'\x00' * pad)
            cursor = align_up(end)
        f.truncate(end)          # the last payload is never padded
        f.seek(0)
        f.write(big._header_bytes(big.entries))

    restore['new_file_size'] = os.path.getsize(args.dat)
    with open(args.dat + '.ds2big_restore.json', 'w') as f:
        json.dump(restore, f, indent=2)
    print('\ndone. %s is now %d bytes' % (os.path.basename(args.dat), restore['new_file_size']))
    print('restore info: %s' % (args.dat + '.ds2big_restore.json'))
    print('run `verify` to see how much dead space accumulated')
    return 0


def cmd_rebuild(args):
    """Full repack into a new file: compacts dead space, applies replacements.

    Preserves the original payload ordering (by offset) so the layout stays as
    close to stock as possible, and preserves the archive id + tail verbatim.
    """
    big = BigFile(args.dat)
    big.resolve_names(default_names(args.game))
    subs = {}
    for ident, src in (args.replace or []):
        e = big.find(ident)
        subs[e.hash] = src

    order = sorted(big.entries, key=lambda e: e.offset)
    new = []
    cursor = align_up(16 + len(order) * 12 + 8)
    for e in order:
        src = subs.get(e.hash)
        size = os.path.getsize(src) if src else e.size
        new.append(Entry(cursor, size, e.hash, e.name, src, e.index))
        cursor = align_up(cursor + size)
    total = new[-1].offset + new[-1].size if new else cursor   # last is unpadded

    out = args.out or (args.dat + '.new')
    free = shutil.disk_usage(os.path.dirname(os.path.abspath(out))).free
    if free < total + (16 << 20):
        print('not enough free space: need %.1f GB, have %.1f GB'
              % (total / 2**30, free / 2**30))
        return 1

    print('rebuilding %d entries -> %s (%.1f MB)'
          % (len(new), out, total / 1048576))
    with open(args.dat, 'rb') as srcf, open(out, 'wb') as o:
        o.write(big._header_bytes(new))
        for i, (orig, e) in enumerate(zip(order, new)):
            assert o.tell() == e.offset, (o.tell(), e.offset)
            if e.source:
                print('  * %s  <- %s (%d bytes)' % (e.label(), os.path.basename(e.source), e.size))
                fh, seek = open(e.source, 'rb'), 0
            else:
                fh, seek = srcf, orig.offset
            fh.seek(seek)
            left = e.size
            while left:
                chunk = fh.read(min(1 << 22, left))
                if not chunk:
                    raise IOError('short read on %s' % (e.source or args.dat))
                o.write(chunk)
                left -= len(chunk)
            if e.source:
                fh.close()
            if i + 1 < len(new):          # the last payload is never padded
                pad = align_up(o.tell()) - o.tell()
                if pad:
                    o.write(b'\x00' * pad)
    size = os.path.getsize(out)
    if size != total:
        print('WARNING: wrote %d bytes, expected %d' % (size, total))
        return 1
    print('wrote %s (%d bytes)' % (out, size))
    return 0


def _collect(indir):
    """Walk a directory; archive path = path relative to indir, backslashed."""
    items = []
    indir = os.path.abspath(indir)
    for root, _dirs, files in os.walk(indir):
        for fn in files:
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, indir).replace(os.sep, '\\')
            items.append((rel, full))
    items.sort()
    return items


_HASHNAME = __import__('re').compile(r'^unknown_([0-9A-Fa-f]{8})\.bin$')


def _name_hash(rel):
    """Files named unknown_XXXXXXXX.bin carry a raw hash (as `extract` writes
    them) - used for entries whose real filename is unknown."""
    m = _HASHNAME.match(os.path.basename(rel))
    return int(m.group(1), 16) if m else sdbm(rel)


def _write_archive(out, items, archive_id):
    """items: [(archive_path, source_file)] -> write a BIGH archive."""
    entries = []
    cursor = align_up(16 + len(items) * 12 + 8)
    for i, (rel, full) in enumerate(items):
        size = os.path.getsize(full)
        entries.append(Entry(cursor, size, _name_hash(rel), rel, full, i))
        cursor = align_up(cursor + size)
    total = entries[-1].offset + entries[-1].size if entries else align_up(24)

    dup = {}
    for e in entries:
        dup.setdefault(e.hash, []).append(e.name)
    clash = {h: n for h, n in dup.items() if len(set(n)) > 1}
    if clash:
        print('ERROR: hash collision between different names:')
        for h, n in clash.items():
            print('  0x%08X  %s' % (h, ', '.join(sorted(set(n)))))
        return None

    hdr = bytearray()
    hdr += b'BIGH'
    hdr += struct.pack('>III', archive_id, len(entries), 16 + len(entries) * 12 + 8)
    for e in sorted(entries, key=lambda e: (e.hash, e.index)):
        hdr += struct.pack('>III', e.offset, e.size, e.hash)
    hdr += TAIL
    hdr += b'\x00' * (align_up(len(hdr)) - len(hdr))

    with open(out, 'wb') as o:
        o.write(bytes(hdr))
        for i, e in enumerate(entries):
            assert o.tell() == e.offset, (o.tell(), e.offset)
            with open(e.source, 'rb') as s:
                left = e.size
                while left:
                    chunk = s.read(min(1 << 22, left))
                    if not chunk:
                        raise IOError('short read on %s' % e.source)
                    o.write(chunk)
                    left -= len(chunk)
            if i + 1 < len(entries):
                pad = align_up(o.tell()) - o.tell()
                if pad:
                    o.write(b'\x00' * pad)
    return total


def cmd_create(args):
    """Build a brand new .DAT from a directory tree."""
    items = _collect(args.input)
    if not items:
        print('no files under %s' % args.input)
        return 1
    print('packing %d file(s) from %s' % (len(items), args.input))
    for rel, full in items[:200]:
        print('  0x%08X  %10d  %s' % (_name_hash(rel), os.path.getsize(full), rel))
    if len(items) > 200:
        print('  ... and %d more' % (len(items) - 200))
    total = _write_archive(args.out, items, args.id)
    if total is None:
        return 1
    print('\nwrote %s (%d bytes, archive id 0x%08X)'
          % (args.out, os.path.getsize(args.out), args.id))
    return 0


def cmd_add(args):
    """Add NEW entries to an existing archive, in place where possible.

    Adding entries grows the entry table by 12 bytes each. That is free while
    the table still fits inside the 2048-aligned space already reserved for the
    header; past that the first payload would have to move, which needs a full
    rebuild.
    """
    big = BigFile(args.dat)
    big.resolve_names(default_names(args.game))
    have = set(e.hash for e in big.entries)

    new = []
    for name, src in args.add:
        h = sdbm(name)
        if h in have:
            print('ERROR: %s (0x%08X) already exists - use `replace` instead' % (name, h))
            return 1
        if not os.path.isfile(src):
            print('ERROR: no such file: %s' % src)
            return 1
        new.append((name, src, h))

    count = len(big.entries) + len(new)
    need = 16 + count * 12 + 8
    room = align_up(big.dataoff)
    if need > room:
        maxn = (room - 24) // 12
        print('ERROR: header would grow past its reserved space.')
        print('  %d entries needs %d bytes, only %d available (max %d entries).'
              % (count, need, room, maxn))
        print('  Use `rebuild` to relay the archive, or `create` a new DAT.')
        return 1

    if args.backup:
        bak = args.dat + '.bak'
        if os.path.exists(bak) and not args.force:
            print('backup %s already exists (use --force)' % bak)
            return 1
        shutil.copy2(args.dat, bak)
        print('backed up -> %s' % bak)

    with open(args.dat, 'r+b') as f:
        f.seek(0, os.SEEK_END)
        cursor = align_up(f.tell())
        f.truncate(cursor)
        end = cursor
        for name, src, h in new:
            size = os.path.getsize(src)
            print('+ 0x%08X  %10d  %s' % (h, size, name))
            f.seek(cursor)
            with open(src, 'rb') as s:
                while True:
                    chunk = s.read(1 << 22)
                    if not chunk:
                        break
                    f.write(chunk)
            big.entries.append(Entry(cursor, size, h, name, None, len(big.entries)))
            end = cursor + size
            pad = align_up(end) - end
            if pad:
                f.write(b'\x00' * pad)
            cursor = align_up(end)
        f.truncate(end)
        f.seek(0)
        f.write(big._header_bytes(big.entries))
    print('\n%s now has %d entries, %d bytes'
          % (os.path.basename(args.dat), len(big.entries), os.path.getsize(args.dat)))
    return 0


def cmd_roundtrip(args):
    """Prove the packer is correct: regenerate the archive's own bytes and
    compare against the file on disk, without writing anything."""
    big = BigFile(args.dat)
    problems, holes = big.verify()
    if holes:
        print('%s already has dead space - a compacting rebuild cannot be '
              'byte-identical. Test against a stock archive instead.'
              % os.path.basename(args.dat))
        return 1
    order = sorted(big.entries, key=lambda e: e.offset)
    new = []
    cursor = align_up(16 + len(order) * 12 + 8)
    for e in order:
        new.append(Entry(cursor, e.size, e.hash, e.name, None, e.index))
        cursor = align_up(cursor + e.size)
    total = new[-1].offset + new[-1].size
    if total != big.filesize:
        print('FAIL: computed size %d != actual %d' % (total, big.filesize))
        return 1
    for a, b in zip(order, new):
        if a.offset != b.offset:
            print('FAIL: %s offset %d != recomputed %d' % (a.label(), a.offset, b.offset))
            return 1
    with open(args.dat, 'rb') as f:
        actual = f.read(big.dataoff)
    mine = big._header_bytes(new)[:big.dataoff]
    if mine != actual:
        for i, (x, y) in enumerate(zip(mine, actual)):
            if x != y:
                print('FAIL: header differs at byte %d (0x%02x vs 0x%02x)' % (i, x, y))
                return 1
        print('FAIL: header length differs')
        return 1
    print('%s: PASS - packer reproduces header and every offset exactly '
          '(%d entries, %d bytes)' % (os.path.basename(args.dat), len(new), big.filesize))
    return 0


def cmd_hash(args):
    for n in args.name:
        print('0x%08X  %s' % (sdbm(n), n))


def main():
    # DS2_GAME_DIR, else the folder above the one this file sits in (the old "Modding Tools" layout)
    game_default = os.environ.get('DS2_GAME_DIR') or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    p = argparse.ArgumentParser(description='Dead Space 2 .DAT (BIGH) tool')
    p.add_argument('--game', default=game_default, help='game directory (for filelists)')
    sub = p.add_subparsers(dest='cmd', required=True)

    q = sub.add_parser('list', help='list archive contents with resolved names')
    q.add_argument('dat'); q.add_argument('-f', '--filter')
    q.set_defaults(func=cmd_list)

    q = sub.add_parser('verify', help='check structure and report dead space')
    q.add_argument('dat'); q.set_defaults(func=cmd_verify)

    q = sub.add_parser('extract', help='extract entries')
    q.add_argument('dat'); q.add_argument('-o', '--out', default='extracted')
    q.add_argument('-n', '--name', action='append', help='path, filename or 0xHASH (repeatable)')
    q.set_defaults(func=cmd_extract)

    q = sub.add_parser('replace', help='in-place: append payload at EOF and repoint (fast, safe)')
    q.add_argument('dat')
    q.add_argument('-r', '--replace', nargs=2, action='append', required=True,
                   metavar=('TARGET', 'FILE'))
    q.add_argument('--backup', action='store_true')
    q.add_argument('--force', action='store_true')
    q.set_defaults(func=cmd_replace)

    q = sub.add_parser('rebuild', help='full repack to a new file (compacts dead space)')
    q.add_argument('dat'); q.add_argument('-o', '--out')
    q.add_argument('-r', '--replace', nargs=2, action='append', metavar=('TARGET', 'FILE'))
    q.set_defaults(func=cmd_rebuild)

    q = sub.add_parser('create', help='build a brand new .DAT from a directory tree')
    q.add_argument('out'); q.add_argument('-i', '--input', required=True)
    q.add_argument('--id', type=lambda s: int(s, 0), default=0,
                   help='archive id for header+0x04 (default 0; game appears not to check it)')
    q.set_defaults(func=cmd_create)

    q = sub.add_parser('add', help='add NEW entries to an existing archive in place')
    q.add_argument('dat')
    q.add_argument('-a', '--add', nargs=2, action='append', required=True,
                   metavar=('ARCHIVE_PATH', 'FILE'))
    q.add_argument('--backup', action='store_true')
    q.add_argument('--force', action='store_true')
    q.set_defaults(func=cmd_add)

    q = sub.add_parser('roundtrip', help='prove the packer reproduces a stock archive exactly')
    q.add_argument('dat'); q.set_defaults(func=cmd_roundtrip)

    q = sub.add_parser('hash', help='print the sdbm name hash for paths')
    q.add_argument('name', nargs='+'); q.set_defaults(func=cmd_hash)

    args = p.parse_args()
    sys.exit(args.func(args) or 0)


if __name__ == '__main__':
    main()
