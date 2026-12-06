"""References to DS1 ZoneRender records turned into the converted zone's own ZoneRender.

  python -I tools/ds2_zonerender_refs.py check LEVEL_DIR --dumps DIR [--map ds1_ch01]
  python -I tools/ds2_zonerender_refs.py fix LEVEL_DIR --dumps DIR [--map ds1_ch01]

The level builder gives every zone a ZoneRender of its own GUID; the DS1 one is never written. Records
that name the DS1 ZoneRender (Attachers that parent a prop to the zone, stream scripters, ...) then point
at nothing (30.11.: 26 such references). --dumps is the folder of DS1 zone dumps (<zone>.json with an
entity_list) that names each zone's DS1 ZoneRender; the zone's first ZoneRender record takes its place.

With --offset the zone's own ZoneRenders also get the DS1 ZoneRender's transform. Zone geometry is
converted in zone space and the builder only wrote the chapter offset, so a zone DS1 places elsewhere
stood at its origin (01.12.: kellion_z01 is turned 18 degrees in the hangar and 12 m off; the se_1_1
intro shows the Kellion again at -100 turned around, and both were drawn in the wrong place).
"""
import argparse
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

ZONE_RENDER = sw.sdbm("ZoneRender")


def gbytes(text):
    return b"".join(int(w, 16).to_bytes(4, "little") for w in text.split("-"))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--dumps", required=True)
    ap.add_argument("--map", default="ds1_ch01")
    ap.add_argument("--offset", help="x,y,z chapter offset: also place zones by their DS1 ZoneRender transform")
    a = ap.parse_args()
    offset = [float(v) for v in a.offset.split(",")] if a.offset else None
    placed = {}   # stream file -> number of ZoneRenders placed
    level = Path(a.level)
    files = [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str"))
    groups, have = {}, set()
    mapping = {}
    for f in files:
        _, items = zs.read_assets(f)
        sgs = [it for it in items if it["meta"]["type"] == "SimGroup"]
        if len(sgs) != 1:
            continue
        g = sw.read_group(sgs[0]["payload"])
        groups[f] = g
        have |= {r["guid"] for r in g["records"]}
        if f.parent.name != a.map:
            continue
        by = {im["image_id"]: im for im in g["images"]}
        own = [r["guid"] for r in g["records"] if r["image_id"] in by and g["types"][by[r["image_id"]]["type"]][0] == ZONE_RENDER]
        dump = Path(a.dumps) / (f.stem + ".json")
        if own and offset:
            n = place_zone(g, by, Path(a.dumps), f.stem, offset)
            if n:
                placed[f] = n
        if not own or not dump.is_file():
            continue
        try:
            d = json.loads(dump.read_text(encoding="utf-8"))
        except ValueError:
            continue
        for e in d.get("entity_list", []):
            if e.get("class") == "ZoneRender" and e.get("guid") and e["guid"] not in have:
                mapping[gbytes(e["guid"])] = (gbytes(own[0]), f.stem, e["guid"], own[0])
    toc_path = level / (a.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes()) if a.cmd == "fix" else None
    total = 0
    for f, n in placed.items():
        print("%s: %d zone ZoneRender(s) %s the DS1 transform" % (f.name, n, "placed by" if a.cmd == "fix" else "would get"))
    for f, g in groups.items():
        rows = [x for x in g["rows"] if x["flags"] == 12 and isinstance(x["value"], bytes) and x["value"] in mapping]
        if not rows and f not in placed:
            continue
        total += len(rows)
        if rows:
            print("%s: %d reference(s) to DS1 ZoneRenders: %s" % (f.name, len(rows), ", ".join(sorted({"%s %s -> %s" % (mapping[x["value"]][1], mapping[x["value"]][2], mapping[x["value"]][3]) for x in rows}))))
        if a.cmd != "fix":
            continue
        for x in rows:
            x["value"] = mapping[x["value"]][0]
        payload = sw.write_group(g)
        if sw.write_group(sw.read_group(payload)) != payload:
            raise SystemExit("%s: group does not read back" % f.name)
        data, content = gaps.rewrite_stream(f, payload)
        zs.validate_layout(data)
        f.write_bytes(data)
        stem = f.stem.lower()
        hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == stem]
        if len(hits) == 1:
            hits[0]["size"] = content
    if a.cmd == "fix" and total:
        toc_path.write_bytes(toc.write())
    print("references to DS1 ZoneRenders: %d%s (zones mapped %d); zones placed by their DS1 transform: %d" %
          (total, " (now the zones' own)" if a.cmd == "fix" else "", len(mapping), len(placed)))
    return 1 if a.cmd == "check" and (total or placed) else 0


def ds1_transform(dumps, stem):
    for path in sorted(dumps.glob(stem + ".json")) + sorted(dumps.glob(stem + "__*.json")):
        try:
            d = json.loads(path.read_text(encoding="utf-8"))
        except ValueError:
            continue
        for e in d.get("entity_list", []):
            t = e.get("transform") or {}
            if e.get("class") == "ZoneRender" and t.get("position") and t.get("rotation_matrix"):
                return t
    return None


def place_zone(g, by, dumps, stem, offset):
    """The zone's own ZoneRenders (identity rotation at the chapter offset) take the DS1 transform."""
    t = ds1_transform(dumps, stem)
    if not t:
        return 0
    want = sw.compose_matrix(dict(t, scale=t.get("scale") or [1.0, 1.0, 1.0]), offset)
    plain = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0] + list(offset) + [1]
    n = 0
    for r in g["records"]:
        im = by.get(r["image_id"])
        m = r.get("matrix")
        if im is None or g["types"][im["type"]][0] != ZONE_RENDER or m is None:
            continue
        if max(abs(m[k] - plain[k]) for k in range(16)) > 1e-3:
            continue   # a placed prop or a zone already placed
        r["matrix"] = tuple(float(v) for v in want)
        r["matrix_raw"] = None
        n += 1
    return n


if __name__ == "__main__":
    sys.exit(main())
