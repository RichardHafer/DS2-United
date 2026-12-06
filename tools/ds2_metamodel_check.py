"""Checks every version 14 MetaModel (ldMM) in stream files the way the game relocates it.

  python -I tools/ds2_metamodel_check.py FILE_OR_DIR [...]

DS2 turns the MetaModel's offsets into pointers once, in place (0x00840400): the header tables at
+0x34..+0x54, the parts (+0x38, 0x30 bytes, count +0x5A) with their lists at +0x1C/+0x24/+0x28,
the tables at +0x3C, +0x40, +0x44 and the 0x24 byte entries at +0x48 and +0x4C with their lists at
+0x1C. A dword patched twice (two lists overlap) or an offset outside the model ends up as a wild
pointer. Stream files are read through the stream reader (their assets are cut into blocks): 29.11. the DS1 suit unids1_lvl1 crashed at 0x008406D3 that way.
"""
import struct
import sys
from pathlib import Path


def check(d, at):
    """Problems of the MetaModel at d[at:], as strings (empty when it relocates cleanly)."""
    size = struct.unpack_from("<I", d, at + 8)[0]
    end = at + size
    seen = {}
    problems = []

    def u32(o):
        return struct.unpack_from("<I", d, at + o)[0]

    def u16(o):
        return struct.unpack_from("<H", d, at + o)[0]

    def patch(o, what):
        # o: model-relative offset of a dword the game adds the base to (when non zero)
        if o < 0 or o + 4 > size:
            problems.append("%s at +%#x lies outside the model (%#x bytes)" % (what, o, size))
            return None
        v = u32(o)
        if not v:
            return None
        if o in seen:
            problems.append("+%#x patched twice (%s, before by %s)" % (o, what, seen[o]))
        else:
            seen[o] = what
        if v >= size:
            problems.append("%s at +%#x holds %#x, past the model's end %#x" % (what, o, v, size))
            return None
        return v

    head = {}
    for o in range(0x34, 0x58, 4):
        head[o] = patch(o, "header +%#x" % o)

    if head[0x38] is not None:
        for p in range(u16(0x5A)):
            e = head[0x38] + 0x30 * p
            patch(e + 8, "part %d +8" % p)
            patch(e + 4, "part %d +4" % p)
            # +0x24, +0x28 and +0x1C first, then the three lists
            for o in (0x24, 0x28, 0x1C):
                patch(e + o, "part %d +%#x" % (p, o))
            for ptr_off, count_off in ((0x24, 0x2C), (0x1C, 0x20), (0x28, 0x2E)):
                base = u32(e + ptr_off) if e + ptr_off + 4 <= size else 0
                if base and base < size:
                    for i in range(u16(e + count_off)):
                        patch(base + 4 * i, "part %d list +%#x[%d]" % (p, ptr_off, i))
    if head[0x3C] is not None:
        for i in range(u16(0x5C)):
            patch(head[0x3C] + 0xC * i, "table +0x3c[%d]" % i)
    if head[0x40] is not None:
        for i in range(u16(0x5E)):
            e = head[0x40] + 0x18 * i
            patch(e + 4, "table +0x40[%d] +4" % i)
            patch(e + 8, "table +0x40[%d] +8" % i)
            if u32(e + 0x14) & 0x7B8:
                patch(e, "table +0x40[%d] +0" % i)
    if head[0x44] is not None:
        for i in range(u16(0x60)):
            patch(head[0x44] + 0xC * i + 4, "table +0x44[%d] +4" % i)
    for table, count in ((0x48, 0x62), (0x4C, 0x64)):
        if head[table] is None:
            continue
        for i in range(u16(count)):
            e = head[table] + 0x24 * i
            name = "entry +%#x[%d]" % (table, i)
            patch(e + 8, name + " +8")
            patch(e + 4, name + " +4")
            patch(e + 0x1C, name + " +0x1c")
            base = u32(e + 0x1C) if e + 0x20 <= size else 0
            if base and base < size:
                for j in range(u16(e + 0x20)):
                    patch(base + 4 * j, "%s list[%d]" % (name, j))
    if end > len(d):
        problems.append("model runs past the file end")
    return problems


def models(d):
    i = d.find(b"ldMM")
    while i >= 0:
        # the tag also turns up inside other chunks: a real model has a sane size and first table
        if i + 0x68 <= len(d) and struct.unpack_from("<I", d, i + 4)[0] == 14:
            size, first = struct.unpack_from("<I", d, i + 8)[0], struct.unpack_from("<I", d, i + 0x34)[0]
            if 0x68 <= size <= 0x400000 and i + size <= len(d) and first < size:
                yield i
        i = d.find(b"ldMM", i + 4)


def payloads(f):
    """(label, bytes, offset) per MetaModel: a stream's assets are cut into blocks, so they are read
    whole through the stream reader; a loose resource file is taken as it is."""
    d = f.read_bytes()
    if f.suffix.lower() != ".str":
        for at in models(d):
            yield "@%#x" % at, d, at
        return
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import ds2_build_zone_stream as zs
    _stream, assets = zs.read_assets(f)
    for a in assets:
        pay = a["payload"]
        if pay[:4] == b"ldMM" and len(pay) >= 0x68 and struct.unpack_from("<I", pay, 4)[0] == 14:
            yield "asset @%#x" % a["meta"]["chunk_offset"], pay, 0


def main(argv):
    files = []
    for a in argv:
        p = Path(a)
        files += sorted(p.rglob("*.str")) if p.is_dir() else [p]
    bad = total = 0
    for f in files:
        for name, d, at in payloads(f):
            total += 1
            try:
                probs = check(d, at)
            except struct.error:
                probs = ["the model's tables run past the file end"]
            if probs:
                bad += 1
                ident = d[at + 0x10:at + 0x14][::-1].hex().upper()
                print("%s %s (id %s): %d problem(s), first: %s" % (f, name, ident, len(probs), "; ".join(probs[:3])))
    print("metamodels checked %d, bad %d" % (total, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
