"""Converted DS1 effects in a built level, compared with (and replaced by) a fresh conversion.

  python -I tools/ds2_vfx_refresh.py check LEVEL_DIR [--map ds1_ch01] [--ds1-chapter ch01_flt]
  python -I tools/ds2_vfx_refresh.py fix LEVEL_DIR [--map ds1_ch01] [--ds1-chapter ch01_flt]

Effects converted by ds1_to_ds2_vfx.py carry the DS1 resource id in all four GUID words. The level base was
built with older converter versions, so `fix` converts each such effect again from its DS1 source (the chapter
archives first, then the archive the DS1 VFX catalog names for the id) and swaps the payload in place: same
SHDR words except the size, TOC content sizes updated. DS2 retail effects (other GUIDs) are not touched.
Run ds2_vfx_repair.py afterwards as before. `check` exits 1 while any converted effect differs.
"""
import argparse
import csv
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_vfx as vfx  # noqa: E402
import ds1_to_ds2_geo as geo  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402


def level_streams(level, name):
    return [level / (name + ".str")] + sorted((level / name).rglob("*.str"))


def converted_ids(level, name):
    ids = set()
    for f in level_streams(level, name):
        _, items = zs.read_assets(f)
        for it in items:
            if it["meta"]["type"] == "VFX":
                w = struct.unpack_from("<4I", it["shdr"], 16)
                if w[0] == w[1] == w[2] == w[3]:
                    ids.add("%08X" % w[0])
    return ids


def ds1_sources(ids, chapter):
    """DS1 id -> (archive, payload): chapter streams and global assets first, then the catalog's archive."""
    found = {}
    arcs = [chapter + "/" + chapter + ".str"] + sorted(
        str(p.relative_to(vfx.DS1_DIR)).replace("\\", "/") for p in (vfx.DS1_DIR / chapter / chapter).glob("*.str"))
    arcs.append("global_assets/global_assets.str")

    def scan(a):
        if not (vfx.DS1_DIR / a).exists():
            return
        for r in geo.read_archive(vfx.DS1_DIR / a, types={"VFX"}):
            rid = "%08X" % r["words"][3]
            if r["type"] == "VFX" and rid in ids:
                found.setdefault(rid, (a, r["data"]))

    for a in arcs:
        scan(a)
    lost = ids - set(found)
    if lost and vfx.DS1_CATALOG.exists():
        with open(vfx.DS1_CATALOG, encoding="utf-8") as fh:
            extra = sorted({row["archive"] for row in csv.DictReader(fh, delimiter="\t") if row["id"].upper() in lost})
        for a in extra:
            scan(a)
    return found


def cmd(args):
    level = Path(args.level)
    vfx.refuse_game_dir(level)
    rules = json.loads((vfx.OUT / "upgrade_rules.json").read_text(encoding="utf-8"))
    ids = converted_ids(level, args.map)
    src = ds1_sources(ids, args.ds1_chapter)
    fresh, refused = {}, {}
    for rid, (arch, data) in src.items():
        out, notes = vfx.convert(data, rules)
        if out is None:
            refused[rid] = "; ".join(notes)
        else:
            fresh[rid] = out
    toc_path = level / (args.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes()) if args.cmd == "fix" else None
    differ = same = 0
    changed_files = []
    for f in level_streams(level, args.map):
        _, items = zs.read_assets(f)
        res, changed = [], 0
        for it in items:
            m = it["meta"]
            new = None
            if m["type"] == "VFX":
                w = struct.unpack_from("<4I", it["shdr"], 16)
                rid = "%08X" % w[0]
                if w[0] == w[1] == w[2] == w[3] and rid in fresh:
                    old = it["payload"][:m["size"]]
                    # ds2_vfx_repair may have grown xua. records since; compare after the same repair
                    want = vfx_repaired(fresh[rid])
                    if old == want:
                        same += 1
                    else:
                        differ += 1
                        new = want
                        print("%s: %s (%s) %d -> %d bytes" % (f.relative_to(level), m["name"], rid, len(old), len(new)))
            if new is not None:
                shdr = bytearray(it["shdr"])
                struct.pack_into("<I", shdr, 32, len(new))
                res.append({"type": m["type"], "shdr": bytes(shdr).hex(), "payload": new, "size": len(new)})
                changed += 1
            else:
                res.append({"type": m["type"], "shdr": it["shdr"].hex(), "raw": it["pieces"], "payload": b"",
                            "size": m["size"]})
        if args.cmd == "fix" and changed:
            data, _ = zs.write_stream(res)
            zs.validate_layout(data)
            f.write_bytes(data)
            stem = f.stem.lower()
            hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == stem]
            if len(hits) != 1:
                raise SystemExit("%s: %d TOC entries" % (f.name, len(hits)))
            hits[0]["size"] = sum(r["size"] for r in res)
            changed_files.append(str(f.relative_to(level)))
    if args.cmd == "fix" and changed_files:
        toc_path.write_bytes(toc.write())
    missing = sorted(ids - set(src))
    for rid in missing:
        print("no DS1 source for %s" % rid)
    for rid, why in sorted(refused.items()):
        print("%s does not convert: %s" % (rid, why))
    print("converted effects: %d, current %d, %s %d%s; no source %d, refused %d" % (
        len(ids), same, "replaced" if args.cmd == "fix" else "outdated", differ,
        " in %d stream(s)" % len(changed_files) if args.cmd == "fix" else "", len(missing), len(refused)))
    return 1 if args.cmd == "check" and differ else 0


def vfx_repaired(data):
    import ds2_vfx_repair
    return ds2_vfx_repair.regrow(data) or data


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--map", default="ds1_ch01")
    ap.add_argument("--ds1-chapter", default="ch01_flt", help="DS1 chapter folder searched first")
    return cmd(ap.parse_args())


if __name__ == "__main__":
    sys.exit(main())
