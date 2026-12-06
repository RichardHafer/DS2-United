"""Fields of converted DS1 records rewritten with a corrected DS1 -> DS2 index table.

  python -I tools/ds2_field_retranslate.py check LEVEL_DIR --old OLD.json ... --new NEW.json ... --retail-types JSON
          [--map ds1_ch01] [--exclude MANIFEST ...] [--json REPORT]
  python -I tools/ds2_field_retranslate.py fix   (same arguments)

OLD/NEW are translated DS1 entity lists (ds1_to_ds2_entities.py translate) made with the old and the
corrected tables. Both are run through the zone logic writer (ds2_simgroup_write.logic_entities, the
same conversion the level was built with); per record and image the difference is applied to the
level's record, found under its GUID or a copy that differs in word 2 only:
  - a row the old table produced (same field id and value) that the new table does not produce goes,
  - a row only the new table produces is added unless the record already has that field (an image
    several records share is copied first),
  - rows other steps wrote (different value, or field ids the old table never produced) stay.
Records listed by --exclude manifests (remove/replaces_level_records) are owned by another step and
left alone. Asset fields the writer cannot map are left as they are.
"""
import argparse
import collections
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_late_logic as late  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402


def load_entities(paths):
    out = {}
    for p in paths:
        p = Path(p)
        files = sorted(p.glob("*.json")) if p.is_dir() else [p]
        for f in files:
            try:
                d = json.loads(f.read_text(encoding="utf-8"))
            except ValueError:
                continue
            for e in d.get("entities", []) if isinstance(d, dict) else []:
                out.setdefault(e["guid"], e)
    return out


def row_value(f):
    """A logic_entities field as read_group shows the row value."""
    v, fl = f["value"], f["flags"]
    if fl == 12:
        return sw.guid_blob(v)
    if fl in (13, 14, 15):
        n = sw.BLOB_SIZES[fl] // 4
        vals = list(v) + [0.0] * (n - len(v))
        return struct.pack("<%df" % n, *vals[:n])
    if fl == 0 and isinstance(v, float):
        return struct.unpack("<I", struct.pack("<f", v))[0]
    return v


def spec_rows(e, classes, retail):
    """{type id: [(field id, flags, value, enum)]} of one entity as the zone writer converts it."""
    specs, _ = sw.logic_entities({"zone": "x", "entities": [e]}, classes, retail, (0, 0, 0), keep_assetless=True)
    if not specs:
        return None
    s = specs[0]
    out = {s["type"][0]: [(f["field_id"], f["flags"], row_value(f), f.get("enum")) for f in s["fields"]]}
    for c in s["components"]:
        out.setdefault(c["type"][0], []).extend((f["field_id"], f["flags"], row_value(f), f.get("enum")) for f in c["fields"])
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--old", nargs="+", required=True)
    ap.add_argument("--new", nargs="+", required=True)
    ap.add_argument("--retail-types", required=True)
    ap.add_argument("--map", default="ds1_ch01")
    ap.add_argument("--exclude", nargs="*", default=[])
    ap.add_argument("--json")
    a = ap.parse_args()
    level = Path(a.level)
    old, new = load_entities(a.old), load_entities(a.new)
    skip = late.excluded(a.exclude)
    names = gaps.Names()
    retail = json.loads(Path(a.retail_types).read_text(encoding="utf-8"))
    retail = dict(retail, image_ids=set())

    # only entities whose converted fields differ
    delta = {}
    for guid, en in new.items():
        eo = old.get(guid)
        if eo is None or guid in skip:
            continue
        if json.dumps(eo["components"], sort_keys=True) == json.dumps(en["components"], sort_keys=True):
            continue
        ro, rn = spec_rows(eo, names.classes, retail), spec_rows(en, names.classes, retail)
        if ro is None or rn is None or ro == rn:
            continue
        delta[guid] = (en["ds1_class"], ro, rn)
    byw = {}
    for g in delta:
        w = g.split("-")
        byw.setdefault((w[0], w[1], w[3]), g)

    toc_path = level / (a.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes()) if a.cmd == "fix" else None
    stats = collections.Counter()
    per_class = collections.defaultdict(collections.Counter)
    found = set()
    report = []
    for f in [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str")):
        _, items = zs.read_assets(f)
        sgs = [it for it in items if it["meta"]["type"] == "SimGroup"]
        if len(sgs) != 1:
            continue
        g = sw.read_group(sgs[0]["payload"])
        by = {im["image_id"]: im for im in g["images"]}
        users = collections.Counter()
        for r in g["records"]:
            for iid in [r["image_id"]] + r["components"]:
                users[iid] += 1
        taken = {im["image_id"] for im in g["images"]}
        tindex = {tuple(t): k for k, t in enumerate(g["types"])}
        changed = 0
        for r in g["records"]:
            w = r["guid"].split("-")
            src = r["guid"] if r["guid"] in delta else byw.get((w[0], w[1], w[3]))
            if not src:
                continue
            found.add(src)
            cls, ro, rn = delta[src]
            slots = [("image", r["image_id"])] + [("comp%d" % k, c) for k, c in enumerate(r["components"])]
            for slot, iid in slots:
                im = by.get(iid)
                if im is None:
                    continue
                tid = g["types"][im["type"]][0]
                want_old, want_new = ro.get(tid, []), rn.get(tid, [])
                if want_old == want_new:
                    continue
                newset = {(fid, val) for fid, _, val, _ in want_new}
                oldset = {(fid, val) for fid, _, val, _ in want_old}
                have = [(j, g["rows"][j]) for j in im["rows"]]
                if oldset and not any((x["field_id"], x["value"]) in oldset for _, x in have):
                    stats["images another step wrote"] += 1
                    continue
                drop = [j for j, x in have if (x["field_id"], x["value"]) in oldset and (x["field_id"], x["value"]) not in newset]
                present_fids = {x["field_id"] for j, x in have if j not in drop}
                # only what the table change brings; rows another step left out on purpose stay out
                add = [t for t in want_new if (t[0], t[2]) not in oldset and t[0] not in present_fids]
                if not drop and not add:
                    continue
                stats["records"] += 1
                stats["rows removed"] += len(drop)
                stats["rows added"] += len(add)
                per_class[cls]["removed"] += len(drop)
                per_class[cls]["added"] += len(add)
                nm = names.field
                report.append({"stream": f.name, "guid": r["guid"], "class": cls,
                               "removed": [nm.get(g["rows"][j]["field_id"], "%08X" % g["rows"][j]["field_id"]) for j in drop],
                               "added": [nm.get(t[0], "%08X" % t[0]) for t in add]})
                if a.cmd != "fix":
                    continue
                if users[iid] > 1:
                    nid = zs.stream_hash(zs.guid_words(r["guid"]) + [0x52544658 + len(slot)])  # "XFTR"
                    while nid in taken:
                        nid = (nid * 33 + 1) & 0xFFFFFFFF
                    taken.add(nid)
                    im = {"image_id": nid, "type": im["type"], "rows": list(im["rows"])}
                    g["images"].append(im)
                    by[nid] = im
                    if slot == "image":
                        r["image_id"] = nid
                    else:
                        r["components"][int(slot[4:])] = nid
                im["rows"] = [j for j in im["rows"] if j not in drop]
                for fid, fl, val, enum in add:
                    desc = 0xFFFF
                    if enum:
                        t = tuple(enum)
                        if t not in tindex:
                            tindex[t] = len(g["types"])
                            g["types"].append(t)
                        desc = tindex[t]
                    g["rows"].append({"field_id": fid, "desc": desc, "flags": fl, "vi": 0xFF, "value": val})
                    im["rows"].append(len(g["rows"]) - 1)
                changed += 1
        if a.cmd == "fix" and changed:
            payload = sw.write_group(g)
            if sw.write_group(sw.read_group(payload)) != payload:
                raise SystemExit("%s: group does not read back" % f.name)
            data, content = gaps.rewrite_stream(f, payload)
            zs.validate_layout(data)
            f.write_bytes(data)
            hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == f.stem.lower()]
            if len(hits) == 1:
                hits[0]["size"] = content
            print("%s: %d image(s) rewritten" % (f.name, changed))
    if a.cmd == "fix" and stats["records"]:
        toc_path.write_bytes(toc.write())
    for cls, c in sorted(per_class.items(), key=lambda kv: -sum(kv[1].values())):
        print("  %-28s rows removed %4d  added %4d" % (cls, c["removed"], c["added"]))
    if a.json:
        Path(a.json).write_bytes(json.dumps({"stats": stats, "per_class": per_class, "records": report}, indent=1).encode("utf-8"))
    pending = stats["records"] if a.cmd == "check" else 0
    print("retranslated fields: %d entities differ, %d in the level, %d image(s) %s (%d rows removed, %d added)"
          % (len(delta), len(found), stats["records"], "rewritten" if a.cmd == "fix" else "to rewrite",
             stats["rows removed"], stats["rows added"]))
    return 1 if pending else 0


if __name__ == "__main__":
    sys.exit(main())
