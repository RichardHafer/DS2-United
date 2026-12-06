"""Retail DS2 resources the level names but does not load, packed into the stream of the record that names them.

  python -I tools/ds2_retail_refs.py check LEVEL_DIR [--map ds1_ch01] [--json OUT]
  python -I tools/ds2_retail_refs.py fix   (same arguments)

Records copied from retail DS2 data keep retail resource GUIDs. The enemy templates' FlameReactionVFX
names aud_necro_on_fire.vfx, which retail ships with each npc mini-global group, not with the character
streams (30.11.: 5 dangling references). A GUID row (flags 12) that resolves nowhere in the load set or
DS2's global streams (the rules of ds2_level_refs.py) and is a retail resource with exactly that GUID gets
the resource with its dependencies (ds1_to_ds2_retail_models.Retail.closure: effect textures and child
effects, model parts) in the record's stream, after the last chunk of its type. Several streams may carry
the same retail resource; retail does that too (the on-fire effect is in 30 mini-globals of ch01_hos alone).
"""
import argparse
import collections
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_retail_models as rm  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_level_refs as lr  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

KINDS = ("VFX", "MetaModel", "RCB", "BNK")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--map", default="ds1_ch01")
    ap.add_argument("--json")
    a = ap.parse_args()
    level = Path(a.level)
    files = [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str"))
    extra = sorted((level / "chars").glob("*.str")) + sorted((level / "suits").glob("*.str"))
    known = set()
    per = {}
    for f in files + extra:
        recs, res, groups = lr.stream_index(f)
        known |= recs | res
        per[f] = groups
    for g in lr.GLOBALS:
        if g.exists():
            recs, res, _ = lr.stream_index(g)
            known |= recs | res
    toc_keys = set()
    for toc in [level / (a.map + ".toc")] + sorted(lr.WORK.glob("*/**/*.toc")):
        try:
            toc_keys |= {e["key"] for e in zs.Toc.read(toc.read_bytes()).entries}
        except Exception:
            pass
    chars = lr.char_assets()
    names = lr.field_names()

    def resolves(v, streamed, kind):
        if v in known:
            return True
        if kind == "audio" and lr.audio_ok(v):
            return True
        if streamed and v in chars:
            return True
        if zs.stream_hash([int.from_bytes(v[i:i + 4], "little") for i in range(0, 16, 4)]) in toc_keys:
            return True
        return any(v in blob for blob in lr.LIGHT_BLOBS)

    wanted = collections.defaultdict(dict)   # stream -> GUID text -> [(record, field)]
    for f in files:
        for g in per[f]:
            if "error" in g:
                continue
            rows = g["rows"]
            imgs = {im["image_id"]: im for im in g["images"]}
            for r in g["records"]:
                ids = [r["image_id"]] + r["components"]
                streamed = any(rows[i]["field_id"] == lr.MODEL_STREAM for iid in ids[:1] for i in imgs.get(iid, {"rows": []})["rows"])
                for iid in ids:
                    for i in imgs.get(iid, {"rows": []})["rows"]:
                        x = rows[i]
                        v = x["value"]
                        if x["flags"] != 12 or not isinstance(v, bytes) or len(v) != 16 or v in lr.EMPTY:
                            continue
                        nm = names.get(x["field_id"], "%08X" % x["field_id"])
                        if resolves(v, streamed, lr.kind_of(nm)):
                            continue
                        wanted[f].setdefault(lr.gtext(v), []).append((r["guid"], nm))
    retail = None
    report = {"packed": [], "not_retail": [], "streams": {}}
    toc_path = level / (a.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes())
    changed = 0
    for f, targets in wanted.items():
        rows = {}
        for guid, users in sorted(targets.items()):
            if retail is None:
                retail = rm.Retail()
            w0 = guid.split("-")[0]
            hit = None
            for kind in KINDS:
                if (w0, kind) not in retail.where:
                    continue
                found, rep = {}, {"missing": []}
                got = retail.closure(w0, kind, found, rep)
                if got == guid:
                    hit = (kind, found, rep["missing"])
                    break
            if not hit:
                report["not_retail"].append({"stream": f.name, "guid": guid, "users": users})
                continue
            rows.update(hit[1])
            report["packed"].append({"stream": f.name, "guid": guid, "kind": hit[0], "users": users,
                                     "resources": len(hit[1]), "missing": hit[2]})
        if a.cmd != "fix" or not rows:
            continue
        _, items = zs.read_assets(f)
        present = rm.stream_keys(items)
        new = [r for k, r in rows.items() if k not in present]
        if not new:
            continue
        sg = next(it for it in items if it["meta"]["type"] == "SimGroup")
        res = rm.insert_resources(items, new, bytes(sg["payload"]))
        blob, _ = zs.write_stream(res)
        zs.validate_layout(blob)
        hits = [x for x in toc.entries if x["name"].lower().split("\\")[-1] == f.stem.lower()]
        if len(hits) != 1:
            raise SystemExit("%s: %d TOC entries" % (f.name, len(hits)))
        hits[0]["size"] = sum(r["size"] for r in res)
        f.write_bytes(blob)
        changed += 1
        report["streams"][f.name] = dict(collections.Counter(r["type"] for r in new))
    if changed:
        toc_path.write_bytes(toc.write())
        for name in report["streams"]:
            f = next(x for x in files if x.name == name)
            r = zs.verify(f, toc_path, quiet=True)
            if r["errors"]:
                raise SystemExit("%s: %s" % (name, r["errors"][:3]))
    for p in report["packed"]:
        print("  %-24s %s %s for %d field(s) %s%s" % (p["stream"], p["kind"], p["guid"], len(p["users"]), p["users"][0][1],
                                                   ", missing %s" % p["missing"] if p["missing"] else ""))
    if a.json:
        Path(a.json).write_bytes(json.dumps(report, indent=1).encode("utf-8"))
    print("retail resources named but not loaded: %d%s, other dangling GUIDs: %d"
          % (len(report["packed"]), " (packed into %d streams)" % changed if a.cmd == "fix" else "",
             len(report["not_retail"])))
    return 1 if a.cmd == "check" and report["packed"] else 0


if __name__ == "__main__":
    sys.exit(main())
