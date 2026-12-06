"""DS1 vent markers that other records name (RetreatPoint CMD_SetVentMarker) put into the level.

  python -I tools/ds2_vent_markers.py check LEVEL_DIR --entities DIR [--map ds1_ch01] [--offset x,y,z]
  python -I tools/ds2_vent_markers.py fix LEVEL_DIR --entities DIR [--map ds1_ch01] [--offset x,y,z]

The enemies build writes a vent only for the spawns that use one, under the DS1 GUID with word 2
salted (ds1_to_ds2_enemy_inject.new_guid, salt 3), and leaves the chapter's other vent markers out.
RetreatPoints (necromorphs flee into a vent) kept the DS1 GUIDs, so 55 of them pointed at nothing
(30.11.). For each such reference this
  - points it at the salted copy when the level has one,
  - else clones a retail vent marker of the DS1 type (Wall or Ceiling) into the referring zone at the
    DS1 marker's transform (the cover prop's position for wall vents, as the enemies build does), under
    the salted GUID, without cover model and nav references, and points the reference at it.
--entities is the folder of translated DS1 entity dumps (entities/work), read for transforms, vent types
and covers. Zone sizes change, so the TOC content sizes are updated.
"""
import argparse
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_enemy_inject as ei  # noqa: E402
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
from ds2_simgroup_write import compose_matrix, merge_groups, read_group, sdbm, write_group  # noqa: E402

ei.DONORS.setdefault("vent_ceiling", ("ds2dat7/ch02_ase/ch02_ase.str", "37CA535B-ABD77BA4-43524F57-39353148"))
VENT_FIELD = sdbm("CMD_SetVentMarker")
# the ceiling donor carries its cover model and a nav reference; DS1 covers are props of their own
VENT_DROP = ("CMD_SetModel", "444231F0")


def gtext(b):
    return "-".join("%08X" % int.from_bytes(b[i:i + 4], "little") for i in range(0, 16, 4))


def gbytes(text):
    return b"".join(int(w, 16).to_bytes(4, "little") for w in text.split("-"))


def ds1_entities(folder):
    out = {}
    for p in Path(folder).rglob("*.json"):
        try:
            d = json.loads(p.read_text(encoding="utf-8"))
        except (ValueError, UnicodeDecodeError):
            continue
        if isinstance(d, dict) and isinstance(d.get("entities"), list):
            for e in d["entities"]:
                if isinstance(e, dict) and e.get("guid"):
                    out.setdefault(e["guid"], e)
    return out


def vent_info(e):
    vtype, cover = "Wall", None
    for comp in e.get("components", []):
        for f in comp.get("fields", []):
            if f.get("cmd") == "CMD_SetVentType":
                vtype = str(f["value"])
        if comp.get("ds1_record") == "VentMarker":
            for u in comp.get("unmapped", []):
                if u.get("index") == 1 and isinstance(u.get("value"), str):
                    cover = u["value"]
    return vtype, cover


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--entities", required=True)
    ap.add_argument("--map", default="ds1_ch01")
    ap.add_argument("--offset", default="0,0,0")
    a = ap.parse_args()
    level = Path(a.level)
    offset = [float(x) for x in a.offset.split(",")]
    files = [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str"))
    groups, have = {}, set()
    for f in files:
        _, items = zs.read_assets(f)
        sgs = [it for it in items if it["meta"]["type"] == "SimGroup"]
        if len(sgs) == 1:
            g = read_group(sgs[0]["payload"])
            groups[f] = g
            have |= {r["guid"] for r in g["records"]}
    ents = ds1_entities(a.entities)
    taken = zs.retail_image_ids() | {im["image_id"] for g in groups.values() for im in g["images"]}
    toc_path = level / (a.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes()) if a.cmd == "fix" else None
    missing = remapped = created = unknown = 0
    for f, g in groups.items():
        refs = sorted({gtext(x["value"]) for x in g["rows"]
                       if x["field_id"] == VENT_FIELD and x["flags"] == 12 and isinstance(x["value"], bytes) and any(x["value"])})
        dead = [t for t in refs if t not in have]
        if not dead:
            continue
        missing += len(dead)
        repoint = {}
        cl = ei.Cloner(g["identity"], taken)
        for t in dead:
            salted = ei.new_guid(t, 3)
            if salted not in have:
                e = ents.get(t)
                if not e or not e.get("transform"):
                    unknown += 1
                    print("%s: vent %s is in no DS1 dump; left alone" % (f.name, t))
                    continue
                vtype, cover = vent_info(e)
                xf = dict(e["transform"])
                if vtype == "Wall" and cover in ents and ents[cover].get("transform"):
                    xf["position"] = ents[cover]["transform"]["position"]
                cl.clone("vent_ceiling" if vtype == "Ceiling" else "vent_wall", salted, compose_matrix(xf, offset),
                         drop_fields=VENT_DROP)
                have.add(salted)
                created += 1
                print("%s: vent %s (%s) created as %s at %s" % (f.name, t, vtype, salted,
                                                             [round(xf["position"][k] + offset[k], 2) for k in range(3)]))
            else:
                remapped += 1
                print("%s: vent reference %s -> existing %s" % (f.name, t, salted))
            repoint[gbytes(t)] = gbytes(salted)
        if a.cmd != "fix":
            continue
        for x in g["rows"]:
            if x["flags"] == 12 and isinstance(x["value"], bytes) and x["value"] in repoint:
                x["value"] = repoint[x["value"]]
        payload = write_group(g)
        merged = read_group(payload)
        for gr in cl.groups:
            payload = merge_groups(merged, gr)
            merged = read_group(payload)
        if write_group(read_group(payload)) != payload:
            raise SystemExit("%s: group does not read back" % f.name)
        data, content = gaps.rewrite_stream(f, payload)
        zs.validate_layout(data)
        f.write_bytes(data)
        hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == f.stem.lower()]
        if len(hits) != 1:
            raise SystemExit("%s: %d TOC entries" % (f.name, len(hits)))
        hits[0]["size"] = content
    if a.cmd == "fix" and (remapped or created):
        toc_path.write_bytes(toc.write())
    print("dead vent references %d: pointed at existing copies %d, vents created %d, without DS1 data %d" % (missing, remapped, created, unknown))
    return 1 if a.cmd == "check" and missing else 0


if __name__ == "__main__":
    sys.exit(main())
