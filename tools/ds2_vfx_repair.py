"""Converted effects (VFX) checked and repaired against the DS2 record sizes.

  python -I tools/ds2_vfx_repair.py check LEVEL_DIR [--map ds1_ch01]
  python -I tools/ds2_vfx_repair.py fix LEVEL_DIR [--map ds1_ch01]

A DS2 effect is a header (record count byte +0x1C), 0x24 byte entries from +0x40 whose first word is
the record's offset, and the records (4 byte tag, version, word). The loader (0x006DA2C0) gives each
record to the handler registered for its tag when the version matches, so a record that kept its DS2
version but is shorter than the DS2 form is read past its end. GROWN_BODY in ds1_to_ds2_vfx.py lists
those (xua.: 16 more bytes, a parameter field that must be zero). `fix` inserts the missing bytes
(zero) in every such record of the level's streams, moves the later records by the same amount (a
multiple of 16, so trp. alignment holds) and updates the TOC content sizes.
"""
import argparse
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_vfx as vfx  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402

HEAD = 0x0C


def records(p):
    """(entry index, offset, tag, version, length) in file order."""
    n = p[0x1C]
    offs = [struct.unpack_from("<I", p, 0x40 + 0x24 * i)[0] for i in range(n)]
    order = sorted(range(n), key=lambda i: offs[i])
    out = []
    for k, i in enumerate(order):
        o = offs[i]
        end = offs[order[k + 1]] if k + 1 < len(order) else len(p)
        out.append((i, o, p[o:o + 4].decode("latin1"), struct.unpack_from("<I", p, o + 4)[0], end - o))
    return out


def short_records(p):
    """Records whose body is shorter than the DS2 form (grown tags only)."""
    bad = []
    for i, o, tag, ver, length in records(p):
        grown = vfx.GROWN_BODY.get(tag)
        if not grown:
            continue
        body = length - HEAD
        # the body may carry trailing alignment ('####'): measure what is not padding
        raw = p[o + HEAD:o + length]
        while raw.endswith(vfx.PAD):
            raw = raw[:-len(vfx.PAD)]
        if len(raw) < grown[1] and not any(raw[grown[0]:grown[1]]):
            # a zero field right behind it (last record, or zeros) is what DS2 itself relies on
            if o + HEAD + grown[1] <= len(p) and not any(p[o + HEAD + grown[0]:o + HEAD + grown[1]]):
                continue
        if len(raw) < grown[1]:
            bad.append((i, o, tag, body))
    return bad


def regrow(p):
    """The effect with every short grown record padded to its DS2 size, or None if nothing changes."""
    bad = short_records(p)
    if not bad:
        return None
    out = bytearray(p)
    shift_at = []
    for i, o, tag, body in sorted(bad, key=lambda b: -b[1]):
        keep, size = vfx.GROWN_BODY[tag]
        # insert so the body is `size` long, rounded to 16 so later records keep their alignment
        add = (size - keep + 15) // 16 * 16
        ins = o + HEAD + keep
        out[ins:ins] = bytes(add)
        shift_at.append((ins, add))
    n = out[0x1C]
    for e in range(n):
        at = 0x40 + 0x24 * e
        off = struct.unpack_from("<I", out, at)[0]
        moved = sum(add for ins, add in shift_at if off >= ins)
        struct.pack_into("<I", out, at, off + moved)
    return bytes(out)


def level_streams(level, name):
    return [level / (name + ".str")] + sorted((level / name).glob("*.str"))


def cmd(args):
    level = Path(args.level)
    toc_path = level / (args.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes()) if args.cmd == "fix" else None
    total_bad = fixed_files = 0
    for f in level_streams(level, args.map):
        _, items = zs.read_assets(f)
        res, changed = [], 0
        for it in items:
            m = it["meta"]
            new = regrow(it["payload"]) if m["type"] == "VFX" else None
            if m["type"] == "VFX":
                for i, o, tag, body in short_records(it["payload"]):
                    total_bad += 1
                    print("%s: %s record %d (%s at +%#x) body %d bytes, DS2 needs %d" % (f.name, m["name"], i, tag, o, body,
                                                                                          vfx.GROWN_BODY[tag][1]))
            if new is not None:
                shdr = bytearray(it["shdr"])
                struct.pack_into("<I", shdr, 32, len(new))
                res.append({"type": m["type"], "shdr": bytes(shdr).hex(), "payload": new, "size": len(new)})
                changed += 1
            else:
                res.append({"type": m["type"], "shdr": it["shdr"].hex(), "raw": it["pieces"], "payload": b"", "size": m["size"]})
        if args.cmd == "fix" and changed:
            data, _ = zs.write_stream(res)
            zs.validate_layout(data)
            f.write_bytes(data)
            stem = f.stem.lower()
            hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == stem]
            if len(hits) != 1:
                raise SystemExit("%s: %d TOC entries" % (f.name, len(hits)))
            hits[0]["size"] = sum(r["size"] for r in res)
            fixed_files += 1
            print("%s: %d effect(s) repaired" % (f.name, changed))
    if args.cmd == "fix" and fixed_files:
        toc_path.write_bytes(toc.write())
    print("vfx records shorter than DS2: %d%s" % (total_bad, ", repaired in %d stream(s)" % fixed_files if args.cmd == "fix" else ""))
    return 1 if args.cmd == "check" and total_bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--map", default="ds1_ch01")
    return cmd(ap.parse_args())


if __name__ == "__main__":
    sys.exit(main())
