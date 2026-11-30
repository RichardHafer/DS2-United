#!/usr/bin/env python3
"""
ds2str.py - Visceral .str stream set reader, and Xbox 360 -> PC converter.

FORMAT
------
  file header:  magic[4] + u32 headerLen (=12)
                PC   magic '3slo', integers little-endian, 4-char tags reversed
                X360 magic 'ols3', integers big-endian,    4-char tags forward

  chunk:        tag[4] + u32 size          (size INCLUDES these 8 bytes)
                outer tag is always SHOC (stored 'COHS' on PC)

  chunk body:   SHDR  tag[4] + asset descriptor          (see below)
                SDAT  tag[4] + data                      NO size field
                Rpak  tag[4] + u32 size + RefPack stream (PC)
                LZXD  tag[4] + u32 size + LZX stream     (X360)

                The asymmetry is real and easy to get wrong: only the compressed
                kinds carry a size. Verified by aligning a 6-chunk split texture
                against its known-good file - exact, zero shortfall.

  A single asset's payload may be SPLIT over several consecutive chunks, mixing
  Rpak and SDAT freely. Concatenate them, then truncate to SHDR field[7]: the
  last chunk is padded past the asset end.

  SHDR body:    innerTag[4] + u32 field[8] + NUL-separated strings
                field[1] is a pair of u16; every other field is a u32.
                field[2] is the asset type id; field[7] is the payload size.
                Derived from four matched PC/X360 asset pairs with identical
                names - see DS2_PORT_NOTES.md.

CONVERSION
----------
  Container:    rewrite header/tags/chunk sizes in PC form.
  SHDR:         field[1] swap16, all other fields swap32, strings verbatim.
  LZXD:         decompress, byte-swap, re-emit as uncompressed SDAT.
                (PC stream sets already contain SDAT chunks, so no RefPack
                compressor is required.)
  Payloads:     16-bit byte swap. CONFIRMED for texture payloads via 28
                matched pairs; UNVERIFIED for other asset types.

PC streams need nothing else. Xbox 360 (LZXD) chunks need ds2lzx.dll beside this file, built
from ds2lzx/ds2lzx.c against libmspack; it is only loaded when such a chunk is read.
"""

import argparse
import ctypes
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

# No chunk in any stock stream set exceeds this. Exceeding it makes the
# game hang on an infinite loading screen.
MAX_CHUNK = 131072

# Every stock stream set is padded to a multiple of this, without exception
# (1496 of 1496 checked). The padding is a trailing 'FILL' chunk of zeros whose
# size lands the file exactly on the boundary. Getting this wrong is the second
# way to produce an infinite loading screen.
STR_ALIGN = 2048

# ------------------------------------------------------------------ LZX (X360)
_lib = None


def _lzx():
    global _lib
    if _lib is None:
        dll = os.path.join(HERE, 'ds2lzx.dll')
        if not os.path.exists(dll):
            raise RuntimeError('ds2lzx.dll not found next to ds2str.py')
        _lib = ctypes.CDLL(dll)
        _lib.ds2_lzx_decompress.argtypes = [ctypes.c_char_p, ctypes.c_int,
                                            ctypes.c_char_p, ctypes.c_int,
                                            ctypes.c_int]
        _lib.ds2_lzx_decompress.restype = ctypes.c_int
    return _lib


def lzx_frames(payload):
    """Walk Xbox LZX block framing -> [(uncompressedSize, compressedSize)]."""
    pos, out = 0, []
    while pos + 2 <= len(payload):
        if payload[pos] == 0xFF:
            if pos + 5 > len(payload):
                break
            unc = (payload[pos + 1] << 8) | payload[pos + 2]
            comp = (payload[pos + 3] << 8) | payload[pos + 4]
            pos += 5
        else:
            comp = (payload[pos] << 8) | payload[pos + 1]
            unc = 32768
            pos += 2
        if comp == 0:
            break
        out.append((unc, comp))
        pos += comp
    return out


def lzx_decompress(payload, total=None):
    if total is None:
        total = sum(u for u, _ in lzx_frames(payload))
    buf = ctypes.create_string_buffer(total)
    n = _lzx().ds2_lzx_decompress(payload, len(payload), buf, total, 17)
    if n < 0:
        raise RuntimeError('LZX error %d' % n)
    return buf.raw[:n]


# --------------------------------------------------------------- RefPack (PC)
def refpack_decompress(data, verify=True):
    p = 0
    hdr = struct.unpack_from('>H', data, p)[0]; p += 2
    if hdr & 0x0100:
        p += 4 if (hdr & 0x8000) else 3
    if hdr & 0x8000:
        size = struct.unpack_from('>I', data, p)[0]; p += 4
    else:
        size = (data[p] << 16) | (data[p + 1] << 8) | data[p + 2]; p += 3
    out = bytearray()
    while p < len(data):
        b0 = data[p]; p += 1
        if b0 < 0x80:
            b1 = data[p]; p += 1
            run = b0 & 3
            ln = ((b0 & 0x1C) >> 2) + 3
            dist = ((b0 >> 5) << 8) + b1 + 1
        elif b0 < 0xC0:
            b1, b2 = data[p], data[p + 1]; p += 2
            run = (b1 >> 6) & 3
            ln = (b0 & 0x3F) + 4
            dist = ((b1 & 0x3F) << 8) + b2 + 1
        elif b0 < 0xE0:
            b1, b2, b3 = data[p], data[p + 1], data[p + 2]; p += 3
            run = b0 & 3
            ln = ((b0 & 0x0C) << 6) + b3 + 5
            dist = ((b0 & 0x10) << 12) + (b1 << 8) + b2 + 1
        elif b0 < 0xFC:
            run = ((b0 & 0x1F) << 2) + 4
            ln = dist = 0
        else:
            run = b0 & 3
            ln = dist = 0
        if run:
            out += data[p:p + run]; p += run
        if ln:
            s = len(out) - dist
            if s < 0:
                raise ValueError('bad back-reference')
            for i in range(ln):
                out.append(out[s + i])
        if b0 >= 0xFC:
            break
    if verify and len(out) != size:
        raise ValueError('refpack size mismatch: %d vs %d' % (len(out), size))
    return bytes(out)


def _emit_literals(out, data, start, count):
    """Flush `count` pending literal bytes as 0xE0..0xFB run commands."""
    p = start
    left = count
    while left >= 4:
        run = min(112, left - (left & 3))
        out.append(0xE0 | ((run - 4) >> 2))
        out += data[p:p + run]
        p += run
        left -= run
    return left                              # 0..3 remain for the next command


def refpack_compress(data):
    """Compress to a RefPack stream, with match finding.

    Size matters. A patched asset that does not fit its original footprint
    pushes the stream set into another 2048-byte block, and every build that
    grew the file failed in testing while the one that kept the exact size
    worked. 4kodda's importer carries the same restriction - replacement meshes
    must not be much larger than the original - which is the same constraint
    seen from the other side.

    A literal-only encoder cannot achieve that: it is strictly larger than the
    original. So this does greedy matching over a 3-byte hash chain.

    Commands (proc = 0..3 literal bytes carried by the command itself):
      0x00-0x7F  2 byte  len 3..10    dist 1..1024     proc = b0 & 3
      0x80-0xBF  3 byte  len 4..67    dist 1..16384    proc = (b1 >> 6) & 3
      0xC0-0xDF  4 byte  len 5..1028  dist 1..131072   proc = b0 & 3
      0xE0-0xFB  literal run 4..112 (multiple of 4)
      0xFC-0xFF  stop, carrying 0..3 trailing literals
    """
    n = len(data)
    out = bytearray()
    out += b'\x10\xfb'
    out += bytes(((n >> 16) & 0xFF, (n >> 8) & 0xFF, n & 0xFF))

    heads = {}                               # 3-byte key -> most recent position
    prev = [-1] * n                          # chain of earlier positions
    pos = 0
    lit = 0                                  # pending literal bytes before pos
    MAXCHAIN = 64

    while pos < n:
        best_len, best_dist = 0, 0
        if pos + 3 <= n:
            key = data[pos:pos + 3]
            cand = heads.get(key, -1)
            chain = 0
            while cand >= 0 and chain < MAXCHAIN:
                dist = pos - cand
                if dist > 131072:
                    break
                if dist >= 1:
                    ln = 0
                    limit = min(1028, n - pos)
                    while ln < limit and data[cand + ln] == data[pos + ln]:
                        ln += 1
                    if ln > best_len:
                        best_len, best_dist = ln, dist
                        if ln >= limit:
                            break
                cand = prev[cand]
                chain += 1

        usable = (best_len >= 3 and best_dist <= 1024) or \
                 (best_len >= 4 and best_dist <= 16384) or \
                 (best_len >= 5)
        if not usable or best_len < 3:
            if pos + 3 <= n:
                key = data[pos:pos + 3]
                prev[pos] = heads.get(key, -1)
                heads[key] = pos
            pos += 1
            lit += 1
            if lit >= 112:
                lit = _emit_literals(out, data, pos - lit, lit)
            continue

        proc = lit & 3
        lit = _emit_literals(out, data, pos - lit, lit - proc)
        lstart = pos - proc

        d = best_dist - 1
        L = best_len
        if L <= 10 and d < 1024:
            out.append(((d >> 8) << 5) | ((L - 3) << 2) | proc)
            out.append(d & 0xFF)
        elif L <= 67 and d < 16384:
            out.append(0x80 | (L - 4))
            out.append((proc << 6) | (d >> 8))
            out.append(d & 0xFF)
        else:
            out.append(0xC0 | ((d >> 16) << 4) | (((L - 5) >> 8) << 2) | proc)
            out.append((d >> 8) & 0xFF)
            out.append(d & 0xFF)
            out.append((L - 5) & 0xFF)
        out += data[lstart:lstart + proc]

        for k in range(pos, min(pos + best_len, n - 2)):
            key = data[k:k + 3]
            prev[k] = heads.get(key, -1)
            heads[key] = k
        pos += best_len
        lit = 0

    lit = _emit_literals(out, data, n - lit, lit)
    out.append(0xFC | lit)
    if lit:
        out += data[n - lit:]
    return bytes(out)


# ------------------------------------------------------------------- swapping
def swap16(b):
    n = len(b) - (len(b) & 1)
    out = bytearray(b)
    out[:n] = b''.join(b[i:i + 2][::-1] for i in range(0, n, 2))
    return bytes(out)


def swap32(b):
    n = len(b) - (len(b) & 3)
    out = bytearray(b)
    out[:n] = b''.join(b[i:i + 4][::-1] for i in range(0, n, 4))
    return bytes(out)


# ---------------------------------------------------------------- stream sets
class StreamSet:
    def __init__(self, path):
        self.path = path
        self.data = open(path, 'rb').read()
        m = self.data[:4]
        self.headerless = False
        if m == b'3slo':
            self.pc, self.end = True, '<'
        elif m == b'ols3':
            self.pc, self.end = False, '>'
        elif m in (b'SHOC', b'COHS'):
            # some stream sets omit the 12-byte file header and start at the
            # first chunk; endianness follows the chunk tag orientation
            self.pc, self.end = (m == b'COHS'), ('<' if m == b'COHS' else '>')
            self.headerless = True
        else:
            raise ValueError('%s: not a stream set (%r)' % (path, m))
        self.hdrlen = 0 if self.headerless else \
            struct.unpack_from(self.end + 'I', self.data, 4)[0]

    def tag(self, raw):
        return raw[::-1] if self.pc else raw

    def chunks(self):
        pos = self.hdrlen
        d = self.data
        while pos + 8 <= len(d):
            size = struct.unpack_from(self.end + 'I', d, pos + 4)[0]
            if size < 8 or pos + size > len(d):
                break
            yield pos, self.tag(d[pos:pos + 4]), d[pos + 8:pos + size]
            pos += size

    def payload(self, body):
        """Decompressed payload bytes for a SDAT/Rpak/LZXD chunk body.

        NOTE the asymmetry, verified by aligning a 6-chunk split texture against
        its known-good file (exact, zero shortfall):
            Rpak / LZXD   body = tag[4] + u32 compressedSize + stream
            SDAT          body = tag[4] + data          <- NO size field
        Reading SDAT as body[8:] silently loses 4 bytes per chunk.
        """
        inner = self.tag(body[:4])
        if inner == b'Rpak':
            n = struct.unpack_from(self.end + 'I', body, 4)[0]
            return inner, refpack_decompress(body[8:8 + n])
        if inner == b'LZXD':
            n = struct.unpack_from(self.end + 'I', body, 4)[0]
            return inner, lzx_decompress(body[8:8 + n])
        return inner, body[4:]

    def asset_payload(self, chunks, declared=None):
        """Concatenate an asset's payload chunks.

        The last chunk of a split asset is padded past the asset end, so the
        result must be truncated to the SHDR's declared size (field[7]).
        """
        out = bytearray()
        for body in chunks:
            out.extend(self.payload(body)[1])
        if declared is not None and declared <= len(out):
            del out[declared:]
        return bytes(out)


def string_mask(b, minrun=5):
    """Mark bytes inside runs of >= minrun printable ASCII characters."""
    n = len(b)
    mask = bytearray(n)
    i = 0
    while i < n:
        if 0x20 <= b[i] < 0x7F:
            j = i
            while j < n and 0x20 <= b[j] < 0x7F:
                j += 1
            if j - i >= minrun:
                mask[i:j] = b'\x01' * (j - i)
            i = j
        else:
            i += 1
    return mask


def swap32_keep_strings(b):
    """swap32 except byte ranges that look like embedded text."""
    n = len(b)
    mask = string_mask(b)
    out = bytearray(b)
    for base in range(0, n - n % 4, 4):
        if not any(mask[base:base + 4]):
            out[base:base + 4] = b[base:base + 4][::-1]
    return bytes(out)


# Per asset type. 'tg4h'/'tg4d' confirmed by 28 exact pairs; LUA by 1 exact
# pair; everything else is best-effort (~97% correct on VFX) and UNVALIDATED.
TYPE_RULES = {
    'tg4h': swap16, 'tg4d': swap16,
    'LUA': lambda b: b,
}
DEFAULT_RULE = swap32_keep_strings


def convert(src, dst, verbose=False):
    """Convert a big-endian (Xbox 360 / PS3) stream set to PC form."""
    ss = StreamSet(src)
    if ss.pc:
        raise ValueError('%s is already a PC stream set' % src)

    # 12-byte file header: magic, header length, then 4 platform/version bytes.
    # Platform id lives in byte 2: PC=03, Xbox 360=04, PS3=06.  Some stream
    # sets have no header at all and start at the first chunk - keep that shape.
    out = bytearray()
    if not ss.headerless:
        out += b'3slo' + struct.pack('<I', 12) + b'\x02\x00\x03\x01'
    stats = {'SHDR': 0, 'LZXD': 0, 'SDAT': 0, 'other': 0, 'bytes_out': 0}

    cur_ext = None
    for pos, tag, body in ss.chunks():
        inner = body[:4]
        if inner == b'SHDR':
            fields = body[4:36]
            new = bytearray(b'RDHS')
            for i in range(8):
                f = fields[i * 4:i * 4 + 4]
                new += swap16(f) if i == 1 else swap32(f)
            new += body[36:]                      # strings are platform-neutral
            nb = bytes(new)
            parts = body[36:].split(b'\x00')
            cur_ext = parts[2].decode('latin-1') if len(parts) > 2 else None
            stats['SHDR'] += 1
        elif inner in (b'LZXD', b'SDAT', b'Rpak'):
            n = struct.unpack_from('>I', body, 4)[0]
            if inner == b'LZXD':
                data = lzx_decompress(body[8:8 + n])
            elif inner == b'Rpak':                # PS3 builds use RefPack
                data = refpack_decompress(body[8:8 + n])
            else:
                data = body[8:]
            data = TYPE_RULES.get(cur_ext, DEFAULT_RULE)(data)
            nb = b'TADS' + struct.pack('<I', len(data)) + data
            stats[inner.decode('latin-1') if inner != b'Rpak' else 'SDAT'] = \
                stats.get(inner.decode('latin-1'), 0) + 1
            stats['payloads'] = stats.get('payloads', 0) + 1
        else:
            nb = ss.tag(body[:4])[::-1] + body[4:]
            stats['other'] += 1
        out += b'COHS' + struct.pack('<I', 8 + len(nb)) + nb

    with open(dst, 'wb') as f:
        f.write(bytes(out))
    stats['bytes_out'] = len(out)
    if verbose:
        print('  %s -> %s  (%d -> %d bytes)  %s'
              % (os.path.basename(src), os.path.basename(dst),
                 len(ss.data), len(out), stats))
    return stats


# ------------------------------------------------------------------- commands
def patch_assets(src, dst, subs, verbose=True, inplace=True):
    """Replace named asset payloads inside a .str, keeping everything else.

    Rebuilding a stream set from a StrUnpack'd folder is LOSSY: StrUnpack strips
    a 4-byte asset-type magic off the front of every payload and StrPack never
    restores it (verified - orig[4:] == repacked).  So we patch in place instead:
    walk the original, swap only the payload bytes we were asked to, and carry
    the magic, the SHDR records and all hashes across untouched.

    subs: {(ext, asset_name): bytes} - the EXACT replacement payload.

    Keyed on (ext, name) because a name is NOT unique: a texture appears twice,
    once as 'tg4h' (the header) and once as 'tg4d' (the pixel data).

    Nothing is prepended to the supplied bytes. Some asset types carry a leading
    4-byte type magic that StrUnpack strips when writing to disk (Material does;
    tg4d does not - verified: a tg4d payload equals its .tg4d file at offset 0).
    So if you source replacement data from a StrUnpack'd file, re-add whatever
    that type strips; if you source it from our .dds (which is the raw payload
    plus a 128-byte DDS header), the pixel data is already exact.

    A payload may be split over several chunks in the original; all of them are
    replaced by a single uncompressed SDAT chunk.
    """
    ss = StreamSet(src)
    out = bytearray()
    if not ss.headerless:
        out += ss.data[:ss.hdrlen]

    def emit(body, tag4=b'SHOC'):
        # Outer tag is SHOC for real chunks, but the trailing padding chunk has
        # a zero tag - pass the original through rather than forcing SHOC.
        out.extend(ss.tag(tag4))
        out.extend(struct.pack(ss.end + 'I', 8 + len(body)))
        out.extend(body)

    def sdat(data):
        # SDAT body is tag + data; unlike Rpak it carries NO size field
        return ss.tag(b'SDAT') + data

    def rpak(stream):
        # Rpak body is tag + u32 compressed size + RefPack stream
        return (ss.tag(b'Rpak')
                + struct.pack(ss.end + 'I', len(stream)) + stream)

    def emit_payload_inplace(data, orig_lens, orig_splits):
        """Re-emit a payload keeping the ORIGINAL chunk byte lengths exactly.

        Displacement is what breaks the game. Every failed build moved the bytes
        after the patch point - even ones that kept the total file size, because
        a shorter compressed stream pulls everything forward. The only build that
        ever loaded was the one where nothing moved.

        So: keep the same number of chunks and pad each chunk to its original
        byte length. Rpak declares its stream length, so trailing filler is
        ignored by the decoder and every later chunk keeps its exact offset.

        This is the same restriction 4kodda documents for meshes - a replacement
        has to fit the original's footprint.
        """
        pieces, p = [], 0
        for want in orig_splits:                # mirror the original split
            pieces.append(data[p:p + want])
            p += want
        if p < len(data):
            pieces[-1] += data[p:]

        for piece, want_len in zip(pieces, orig_lens):
            stream = refpack_compress(piece)
            body = ss.tag(b'Rpak') + struct.pack(ss.end + 'I', len(stream)) + stream
            need = 8 + len(body)
            if need > want_len:
                raise ValueError(
                    'patched chunk needs %d bytes but the original is %d - the '
                    'replacement does not fit its footprint (compress the source '
                    'further, or use a smaller texture/mip chain)' % (need, want_len))
            body += bytes(want_len - need)      # pad so nothing downstream moves
            emit(body)
        return len(pieces)

    def emit_payload(data):
        """Emit a payload as one or more Rpak chunks.

        Two hard requirements, both learned by the game hanging rather than
        erroring:

        1. The chunk type must match what the asset originally used. Writing an
           uncompressed SDAT chunk where the original had Rpak hangs the game on
           an infinite loading screen even when the payload bytes are identical -
           proven by bisecting to a single 184-byte asset.
        2. A chunk may not exceed MAX_CHUNK bytes total. No stock chunk does.

        Literal-only RefPack expands slightly (one byte per 112), so the raw
        piece size is chosen to leave room: 129024 raw -> ~130182 compressed,
        comfortably under the limit.
        """
        piece = 129024                     # multiple of 4 and of 112
        if not data:
            emit(rpak(refpack_compress(b'')))
            return 1
        n = 0
        for i in range(0, len(data), piece):
            stream = refpack_compress(data[i:i + piece])
            total = 8 + 4 + 4 + len(stream)
            if total > MAX_CHUNK:
                raise ValueError('compressed chunk %d exceeds %d' % (total, MAX_CHUNK))
            emit(rpak(stream))
            n += 1
        return n

    cur_name = None
    pending = None          # asset being replaced: (name, newdata, magic or None)
    done = {}
    for pos, tag, body in ss.chunks():
        inner = ss.tag(body[:4])

        if inner == b'SHDR':
            # flush a replacement that ended at this boundary
            if pending:
                name, data, lens, splits = pending
                (emit_payload_inplace(data, lens, splits) if inplace
                 else emit_payload(data))
                done[name] = len(data)
                pending = None
            parts = body[36:].split(b'\x00')
            nm = parts[0].decode('latin-1') if parts else None
            ex = parts[2].decode('latin-1') if len(parts) > 2 else ''
            cur_name = (ex, nm)
            nb = bytearray(body)
            if cur_name in subs:
                # field[7] is the payload size; keep it consistent
                newlen = len(subs[cur_name])
                struct.pack_into(ss.end + 'I', nb, 4 + 7 * 4, newlen)
            emit(bytes(nb))
            continue

        if inner in (b'SDAT', b'Rpak', b'LZXD') and cur_name in subs:
            if cur_name not in done and pending is None:
                pending = [cur_name, subs[cur_name], [], []]
            if pending is not None and pending[0] == cur_name:
                pending[2].append(len(body) + 8)          # original chunk length
                try:
                    pending[3].append(len(ss.payload(body)[1]))
                except Exception:
                    pending[3].append(0)
            continue        # drop the original chunk(s) for this asset

        if pending:
            name, data, lens, splits = pending
            (emit_payload_inplace(data, lens, splits) if inplace
             else emit_payload(data))
            done[name] = len(data)
            pending = None
        if tag == b'FILL':
            continue          # regenerated at the end for the new file length
        emit(body, tag)

    if pending:
        name, data, lens, splits = pending
        (emit_payload_inplace(data, lens, splits) if inplace
         else emit_payload(data))
        done[name] = len(data)
        pending = None

    # trailing FILL pads the file to STR_ALIGN, exactly as every stock file does
    total = len(out) + 8
    pad = (-total) % STR_ALIGN
    emit(bytes(pad), b'FILL')

    open(dst, 'wb').write(bytes(out))
    missing = set(subs) - set(done)
    if verbose:
        for n, sz in sorted(done.items()):
            print('  patched %-40s -> %d byte payload' % ('%s:%s' % n, sz))
        for n in sorted(missing):
            print('  NOT FOUND in stream: %s' % n)
        print('  %s: %d -> %d bytes' % (os.path.basename(dst),
                                        len(ss.data), len(out)))
    return done, missing


def _index(path):
    """-> [(ext, name)] for every asset that has a payload chunk."""
    ss = StreamSet(path)
    keys, last = [], None
    for pos, tag, body in ss.chunks():
        inner = ss.tag(body[:4])
        if inner == b'SHDR':
            last = body
        elif inner in (b'SDAT', b'Rpak', b'LZXD') and last is not None:
            p = last[36:].split(b'\x00')
            k = (p[2].decode('latin-1') if len(p) > 2 else '',
                 p[0].decode('latin-1'))
            if k not in keys:
                keys.append(k)
    return keys


def cmd_patch(args):
    keys = _index(args.str_file)
    subs = {}
    for target, path in args.set:
        if ':' in target:
            ex, nm = target.split(':', 1)
            key = (ex, nm)
            if key not in keys:
                print('no asset %r in %s' % (target, os.path.basename(args.str_file)))
                return 1
        else:
            # a bare name is NOT unique - a texture is both tg4h and tg4d
            hits = [k for k in keys if k[1] == target]
            if not hits:
                print('no asset named %r' % target)
                return 1
            if len(hits) > 1:
                print('%r is ambiguous - exists as: %s'
                      % (target, ', '.join('%s:%s' % k for k in hits)))
                print('re-run with an explicit TYPE:NAME target')
                return 1
            key = hits[0]
        d = open(path, 'rb').read()
        if d[:4] == b'DDS ':
            d = d[128:]                 # strip the DDS header we added
            print('  %s:%s <- %s (DDS header stripped, %d bytes)'
                  % (key[0], key[1], os.path.basename(path), len(d)))
        subs[key] = d
    done, missing = patch_assets(args.str_file, args.out, subs,
                                 inplace=not args.grow)
    return 1 if missing else 0


def cmd_info(args):
    for p in args.path:
        ss = StreamSet(p)
        n = tags = 0
        kinds = {}
        for pos, tag, body in ss.chunks():
            n += 1
            k = ss.tag(body[:4]).decode('latin-1')
            kinds[k] = kinds.get(k, 0) + 1
        print('%s\n  %s, %d bytes, %d chunks, %s'
              % (os.path.basename(p), 'PC' if ss.pc else 'Xbox 360',
                 len(ss.data), n, kinds))


def cmd_convert(args):
    srcs = []
    if os.path.isdir(args.input):
        for root, _d, files in os.walk(args.input):
            for fn in files:
                if fn.lower().endswith('.str'):
                    srcs.append(os.path.join(root, fn))
    else:
        srcs = [args.input]
    srcs.sort()
    os.makedirs(args.out, exist_ok=True)
    ok = bad = 0
    for s in srcs:
        rel = (os.path.relpath(s, args.input) if os.path.isdir(args.input)
               else os.path.basename(s))
        d = os.path.join(args.out, rel)
        os.makedirs(os.path.dirname(d) or '.', exist_ok=True)
        try:
            convert(s, d, verbose=True)
            ok += 1
        except Exception as e:
            print('  FAILED %s: %s' % (rel, e))
            bad += 1
    print('\nconverted %d file(s), %d failed' % (ok, bad))
    return 1 if bad else 0


def main():
    p = argparse.ArgumentParser(description='Visceral .str reader / X360->PC converter')
    sub = p.add_subparsers(dest='cmd', required=True)

    q = sub.add_parser('info', help='describe stream sets')
    q.add_argument('path', nargs='+'); q.set_defaults(func=cmd_info)

    q = sub.add_parser('convert', help='convert Xbox 360 stream sets to PC form')
    q.add_argument('input'); q.add_argument('-o', '--out', required=True)
    q.set_defaults(func=cmd_convert)

    q = sub.add_parser('patch', help='replace asset payloads inside a .str (lossless)')
    q.add_argument('str_file')
    q.add_argument('-o', '--out', required=True)
    q.add_argument('--grow', action='store_true',
                   help='allow the payload to exceed its original chunk footprint '
                        '(only safe when the .str is appended into its owning DAT)')
    q.add_argument('-s', '--set', nargs=2, action='append', required=True,
                   metavar=('ASSET_NAME', 'FILE'),
                   help='.dds files have their 128-byte header stripped automatically')
    q.set_defaults(func=cmd_patch)

    a = p.parse_args()
    sys.exit(a.func(a) or 0)


if __name__ == '__main__':
    main()
