"""Links to DS1 records the port leaves out, cleared from the converted level.

  python -I tools/ds2_dead_refs.py check LEVEL_DIR --translated DIR_OR_JSON ... [--map ds1_ch01] [--json OUT]
  python -I tools/ds2_dead_refs.py fix   (same arguments)

Some DS1 records stay out of the level on purpose (DS1-only models without a DS2 stand-in, see
entities/tables/ds1_model_substitutes.json; classes with no DS2 counterpart), and some DS1 resource types
are never converted (waypoint graphs, see UNPORTED_FIELDS). Records that name them
(FuncSpawn spawn targets, attacher children, remove targets, sequence actors) would carry a GUID that
resolves to nothing. A row whose GUID is such a DS1 record, and that resolves neither to a record or
resource of the load set nor of DS2's global streams, is removed, so the field falls back to its unset
default. Assets, audio and anything not known as a DS1 entity are left for ds2_level_refs.py to report.
"""
import argparse
import collections
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_level_refs as lr  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

# GUID fields naming a DS1 resource type the port never converts. DS1 waypoint graphs (Graph) are replaced
# by NavPower, so a GraphLinkOperator's CMD_SetGraph names nothing; retail leaves it unset on 13 of its 22
# GraphLinkOperators.
UNPORTED_FIELDS = {"CMD_SetGraph": "DS1 waypoint graph"}


def ds1_entities(paths):
    out = {}
    for p in paths:
        p = Path(p)
        for f in (sorted(p.glob("*.json")) if p.is_dir() else [p]):
            try:
                d = json.loads(f.read_text(encoding="utf-8"))
            except ValueError:
                continue
            for e in d.get("entities", []) if isinstance(d, dict) else []:
                out[e["guid"]] = e["ds1_class"]
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--translated", nargs="+", required=True)
    ap.add_argument("--map", default="ds1_ch01")
    ap.add_argument("--json")
    a = ap.parse_args()
    level = Path(a.level)
    ds1 = ds1_entities(a.translated)
    files = [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str")) + sorted((level / "chars").glob("*.str")) + \
        sorted((level / "suits").glob("*.str"))
    known = set()
    copies = {}   # (w0, w1, w3) -> record GUID bytes: the enemies build salts word 2 of its copies
    for f in files + [g for g in lr.GLOBALS if g.exists()]:
        recs, res, _ = lr.stream_index(f)
        known |= recs | res
        if f in files:
            for b in recs:
                copies.setdefault((b[0:4], b[4:8], b[12:16]), b)
    # what ds2_level_refs also accepts: stream set members keyed through the TOCs, light GUIDs in LightTOCs
    toc_keys = set()
    for toc in [level / (a.map + ".toc")] + sorted(lr.WORK.glob("*/**/*.toc")):
        try:
            toc_keys |= {e["key"] for e in zs.Toc.read(toc.read_bytes()).entries}
        except Exception:
            pass

    def resolves(v):
        if v in known:
            return True
        if zs.stream_hash([int.from_bytes(v[i:i + 4], "little") for i in range(0, 16, 4)]) in toc_keys:
            return True
        return any(v in blob for blob in lr.LIGHT_BLOBS)
    names = lr.field_names()
    toc_path = level / (a.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes()) if a.cmd == "fix" else None
    found = []
    n_moved = 0
    per = collections.Counter()
    for f in files[:1 + len(list((level / a.map).glob("*.str")))]:
        _, items = zs.read_assets(f)
        sgs = [it for it in items if it["meta"]["type"] == "SimGroup"]
        if len(sgs) != 1:
            continue
        g = sw.read_group(sgs[0]["payload"])
        by = {im["image_id"]: im for im in g["images"]}
        users = collections.Counter(iid for r in g["records"] for iid in [r["image_id"]] + r["components"])
        taken = {im["image_id"] for im in g["images"]}
        changed = 0
        for r in g["records"]:
            for slot, iid in [(-1, r["image_id"])] + list(enumerate(r["components"])):
                im = by.get(iid)
                if im is None:
                    continue
                dead, moved = [], []
                for j in im["rows"]:
                    x = g["rows"][j]
                    v = x["value"]
                    if x["flags"] != 12 or not isinstance(v, bytes) or len(v) != 16 or v in lr.EMPTY or resolves(v):
                        continue
                    target = lr.gtext(v)
                    fname = names.get(x["field_id"], "")
                    if target not in ds1 and fname not in UNPORTED_FIELDS:
                        continue
                    if target not in ds1:
                        ds1[target] = UNPORTED_FIELDS[fname]
                    twin = copies.get((v[0:4], v[4:8], v[12:16]))
                    if twin:
                        moved.append((j, twin))
                        n_moved += 1
                        per["%s -> copy of %s" % (names.get(x["field_id"], "%08X" % x["field_id"]), ds1[target])] += 1
                        continue
                    dead.append(j)
                    nm = names.get(x["field_id"], "%08X" % x["field_id"])
                    per["%s -> %s" % (nm, ds1[target])] += 1
                    found.append({"stream": f.name, "record": r["guid"], "field": nm, "target": target,
                                  "target_class": ds1[target]})
                if a.cmd == "fix":
                    for j, twin in moved:
                        g["rows"][j]["value"] = twin
                    changed += bool(moved and not dead)
                if not dead or a.cmd != "fix":
                    continue
                if users[iid] > 1:
                    nid = zs.stream_hash(zs.guid_words(r["guid"]) + [0x44454144 + slot + 1])  # "DAED"
                    while nid in taken:
                        nid = (nid * 33 + 1) & 0xFFFFFFFF
                    taken.add(nid)
                    im = {"image_id": nid, "type": im["type"], "rows": list(im["rows"])}
                    g["images"].append(im)
                    by[nid] = im
                    if slot < 0:
                        r["image_id"] = nid
                    else:
                        r["components"][slot] = nid
                im["rows"] = [j for j in im["rows"] if j not in dead]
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
    if a.cmd == "fix" and (found or n_moved):
        toc_path.write_bytes(toc.write())
    for k, n in per.most_common():
        print("  %3d  %s" % (n, k))
    if a.json:
        Path(a.json).write_bytes(json.dumps(found, indent=1).encode("utf-8"))
    print("links to left-out DS1 records: %d%s, links moved to the record's copy: %d"
          % (len(found), " (cleared)" if a.cmd == "fix" else "", n_moved))
    return 1 if a.cmd == "check" and (found or n_moved) else 0


if __name__ == "__main__":
    sys.exit(main())
