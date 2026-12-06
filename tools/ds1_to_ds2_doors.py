"""DS1 StandardDoors as DS2 retail doors.

DS2 still ships the DS1 Ishimura doors (ch08_ish.str and others): door_perhl01_ind with its RCB, door_motions.bnk and
the door prompt VFX keep their DS1 resource ids as GUID word 0. This tool maps the DS1 door asset ids to those DS2
GUIDs, collects every resource the doors need (MetaModel parts, Materials, textures not resident in DS2
global_assets, RCB, BNK, VFX) from retail DS2 streams and writes them as packer rows with their retail SHDR.

  python tools/ds1_to_ds2_doors.py collect hallB_z01

Writes E:/DS1_Work/ds1_to_ds2/doors/<zone>_doors.json (translated doors only, for ds2_simgroup_write.py logic),
<zone>_door_asset_map.json (DS1 id -> DS2 GUID) and <zone>_door_manifest.json (resource rows with payloads).
"""
from __future__ import annotations

import argparse
import collections
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_geo as geo  # noqa: E402
import ds1_to_ds2_vfx as vfx  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
from mesh_materials import mesh_material_hashes, material_hash, material_texture_paths  # noqa: E402

ENT_OUT = Path("E:/DS1_Work/ds1_to_ds2/entities/out")
OUT = Path("E:/DS1_Work/ds1_to_ds2/doors")
DS2_WORK = vfx.DS2_WORK
# DS2 streams that hold the Ishimura door set, searched in this order
SOURCES = ["ds2dat9/ch08_ish/ch08_ish.str", "ds2dat0/ch02_ase/ch02_ase.str", "ds2dat8/ch04_asc/ch04_asc.str"]
SUBST = {"CMD_SetModel": "131AAF42", "CMD_SetRCB": "4541FA8D", "CMD_SetBNK": "AD1793B6"}
ASSET_CMDS = {"CMD_SetModel": "MetaModel", "CMD_SetRCB": "RCB", "CMD_SetBNK": "BNK"}


def guid_of(r):
    return "%08X-%08X-%08X-%08X" % tuple(r["words"][3:7])


def shdr_hex(r):
    w = r["words"]
    head = struct.pack("<4sIHHI4II", b"RDHS", w[0], w[1] & 0xFFFF, w[1] >> 16, w[2], *w[3:7], w[7])
    names = (r["name"] + "\0" + r["path"] + "\0" + r["type"] + "\0").encode("latin1")
    return zs.pad4(head + names).hex()


def door_entities(zone):
    f = next(ENT_OUT.glob("%s__*.json" % zone))
    d = json.loads(f.read_text(encoding="utf-8"))
    doors = [e for e in d["entities"] if e["ds1_class"] == "StandardDoor"]
    return d, doors


def wanted_ids(doors):
    """(DS1 id word, DS2 type) of every asset field of the doors."""
    out = set()
    for e in doors:
        for c in e["components"]:
            for fld in c["fields"]:
                v = fld["value"]
                if fld["ds2_type"] != "guid" or not isinstance(v, str):
                    continue
                w = v.split("-")
                if len(set(w)) != 1:
                    continue
                kind = ASSET_CMDS.get(fld["cmd"], "VFX" if fld["cmd"].endswith("VFX") else None)
                if kind:
                    out.add((w[0].upper(), kind))
    return sorted(out)


def cmd_collect(args):
    zone = args.zone
    full, doors = door_entities(zone)
    if not doors:
        raise SystemExit("%s has no StandardDoor" % zone)
    cat = vfx.ds2_index(("tg4h",))["tg4h"]
    rules = json.loads((vfx.OUT / "upgrade_rules.json").read_text(encoding="utf-8"))
    archives = {}

    def arch(p):
        if p not in archives:
            archives[p] = [r for r in geo.read_archive(DS2_WORK / p) if r.get("data") is not None]
        return archives[p]

    srcs = list(SOURCES)

    def find(pred):
        for p in srcs:
            for r in arch(p):
                if pred(r):
                    return p, r
        return None, None

    resident = []

    def resident_materials():
        if not resident:
            resident.append({material_hash(x["data"]) for x in
                             geo.read_archive(DS2_WORK / "ds2dat10/global_assets/global_assets.str", types={"Material"})
                             if x["type"] == "Material" and x.get("data")})
        return resident[0]

    def find_material(h):
        """Materials are keyed by hash, not resource id: search the DS2 Ishimura zone streams."""
        for f in sorted((DS2_WORK / "ds2dat9/ch08_ish").rglob("*.str")):
            rel = f.relative_to(DS2_WORK).as_posix()
            if rel in srcs:
                continue
            for x in geo.read_archive(f, types={"Material"}):
                if x["type"] == "Material" and x.get("data") and material_hash(x["data"]) == h:
                    srcs.append(rel)
                    return find(lambda y: y["type"] == "Material" and material_hash(y["data"]) == h)
        return None, None

    # DS2 archives that hold the wanted ids (for door types outside the default sources)
    ids = {rid for e in doors for rid, _ in wanted_ids([e])}
    where = collections.defaultdict(list)
    with open(vfx.CATALOG, encoding="utf-8") as fh:
        for line in fh:
            if '"resource_id"' not in line:
                continue
            r = json.loads(line)
            if "%08X" % r["resource_id"] in ids:
                where["%08X" % r["resource_id"]].append(r["archive"].replace("\\", "/"))
    subst = []
    for e in doors:
        model = next((f for c in e["components"] for f in c["fields"] if f["cmd"] == "CMD_SetModel"), None)
        if model is not None and not where.get(model["value"].split("-")[0].upper()):
            # no DS2 counterpart: closest retail Ishimura door (door_perhl01_ind, same rig and bank)
            for c in e["components"]:
                for f in c["fields"]:
                    if f["cmd"] in SUBST:
                        f["value"] = "-".join([SUBST[f["cmd"]]] * 4)
            subst.append({"door": e["guid"], "ds1_model": model["value"], "ds2_model": "door_perhl01_ind"})
    for rid in sorted(ids):
        for a in sorted(where.get(rid, []), key=len)[:1]:
            if a not in srcs:
                srcs.append(a)

    rows, amap, report = [], {}, {"zone": zone, "doors": [e["guid"] for e in doors], "assets": {}, "closure": [],
                                  "missing": [], "resident_textures": []}
    taken = set()

    def add(p, r, why):
        g = guid_of(r) if r["type"] not in ("tg4h", "tg4d") or r["words"][3] else \
            "%08X-%08X-%08X-%08X" % tuple(r["words"][3:7])
        key = (r["type"], g, r["name"].lower())
        if key in taken:
            return
        taken.add(key)
        payload = OUT / "out" / zone / ("%s_%s.%s" % (vfx.geo.safe_name(r["name"]), g.split("-")[3], r["type"]))
        vfx.write_out(payload, r["data"])
        rows.append({"type": r["type"], "name": r["name"], "path": r["path"], "payload": str(payload), "guid": g,
                     "shdr": shdr_hex(r), "source": "ds2 retail " + p})
        report["closure"].append({"type": r["type"], "name": r["name"], "guid": g, "source": p, "why": why})

    def add_textures(names, why):
        for n in sorted(set(names)):
            arcs = [a for a, _, _ in cat.get(n, [])]
            if vfx.resident(arcs):
                report["resident_textures"].append(n)
                continue
            for t in ("tg4h", "tg4d"):
                p, r = find(lambda r, t=t: r["type"] == t and r["name"].lower() == n)
                if r is None and arcs:
                    extra = sorted(arcs, key=len)[0].replace("\\", "/")
                    if extra not in srcs:
                        srcs.append(extra)
                    p, r = find(lambda r, t=t: r["type"] == t and r["name"].lower() == n)
                if r is None:
                    report["missing"].append("%s %s (%s)" % (t, n, why))
                else:
                    add(p, r, why)

    report["substituted"] = subst
    ds1_vfx = None
    for rid, kind in wanted_ids(doors):
        p, r = find(lambda r: r["type"] == kind and "%08X" % r["words"][3] == rid)
        if r is None and kind == "VFX":
            # not shipped by DS2: convert the DS1 effect
            if ds1_vfx is None:
                ds1_vfx = {}
                for a in ("ch01_flt/ch01_flt/%s.str" % zone, "ch01_flt/ch01_flt.str", "global_assets/global_assets.str"):
                    if (vfx.DS1_DIR / a).exists():
                        for x in geo.read_archive(vfx.DS1_DIR / a, types={"VFX"}):
                            if x["type"] == "VFX":
                                ds1_vfx.setdefault("%08X" % x["words"][3], x)
            x = ds1_vfx.get(rid)
            if x is not None:
                data, notes = vfx.convert(x["data"], rules)
                if data is not None:
                    g = "-".join([rid] * 4)
                    payload = OUT / "out" / zone / ("%s_%s.VFX" % (x["name"].lower()[:-4], rid))
                    vfx.write_out(payload, data)
                    rows.append({"type": "VFX", "name": x["name"], "path": x["path"], "payload": str(payload),
                                 "guid": g, "source": "converted from DS1"})
                    amap[rid] = {"guid": g, "name": x["name"]}
                    report["assets"][rid] = {"type": "VFX", "name": x["name"], "guid": g, "source": "DS1 converted",
                                             "notes": notes}
                    _, names = vfx.child_names(data)
                    add_textures([n for tag, ns in names.items() if tag != "cnf." for n in ns if n in cat], x["name"])
                    continue
        if r is None:
            report["missing"].append("%s %s" % (kind, rid))
            continue
        amap[rid] = {"guid": guid_of(r), "name": r["name"]}
        report["assets"][rid] = {"type": kind, "name": r["name"], "guid": guid_of(r), "source": p}
        add(p, r, "door field")
        if kind == "MetaModel":
            for _, tid, words in zs.metamodel_parts(r["data"]):
                g = "%08X-%08X-%08X-%08X" % tuple(words)
                pp, part = find(lambda x: guid_of(x) == g)
                if part is None:
                    report["missing"].append("MetaModel part %08X %s" % (tid, g))
                    continue
                add(pp, part, r["name"])
                if part["type"] == "Mesh":
                    vol = "%08X-%08X-%08X-%08X" % tuple(~w & 0xFFFFFFFF for w in words)
                    pv, v = find(lambda x: x["type"] == "MeshVolatile" and guid_of(x) == vol)
                    if v is not None:
                        add(pv, v, part["name"])
                    else:
                        report["missing"].append("MeshVolatile of %s" % part["name"])
                    for h in mesh_material_hashes(part["data"]):
                        pm, m = find(lambda x: x["type"] == "Material" and material_hash(x["data"]) == h)
                        if m is None and h in resident_materials():
                            report.setdefault("resident_materials", []).append("%08X" % h)
                            continue
                        if m is None:
                            pm, m = find_material(h)
                        if m is None:
                            report["missing"].append("Material %08X of %s" % (h, part["name"]))
                            continue
                        add(pm, m, part["name"])
                        add_textures([t.split("\\")[-1] for t in material_texture_paths(m["data"])], m["name"])
        if kind == "VFX":
            kids, names = vfx.child_names(r["data"])
            add_textures([n for tag, ns in names.items() if tag != "cnf." for n in ns
                          if n in cat or n.lower() in cat], r["name"])
            for k in kids:
                pk, kr = find(lambda x: x["type"] == "VFX" and x["name"].lower() == k + ".vfx")
                if kr is None:
                    report["missing"].append("child VFX %s of %s" % (k, r["name"]))
                else:
                    add(pk, kr, r["name"])
    drop = ("CMD_KeyLockGUID", "CMD_KeyLockSide") if args.keep_streamsets else None
    if drop:
        for e in doors:
            for c in e["components"]:
                c["fields"] = [f for f in c["fields"] if f["cmd"] not in drop]
    if not args.keep_streamsets:
        # the DS1 door stream sets do not exist in our chapter; a streaming-critical door would wait for them
        dropped = []
        for e in doors:
            for c in e["components"]:
                keep = []
                for fld in c["fields"]:
                    if fld["cmd"].endswith("StreamSet") or fld["cmd"] in ("CMD_KeyLockGUID", "CMD_KeyLockSide"):
                        # KeyLock entities are not written yet; a dangling lock GUID is worse than no lock
                        dropped.append({"door": e["guid"], "cmd": fld["cmd"], "ds1_set": fld["value"]})
                        continue
                    if fld["cmd"] == "CMD_StreamingCriticalDoor":
                        fld = dict(fld, value=0)
                    keep.append(fld)
                c["fields"] = keep
        report["streamsets_dropped"] = dropped
    # DS2-only door sound type, as 28 of 38 retail door_perhl01_ind doors set it
    for e in doors:
        for c in e["components"]:
            if c["ds1_record"] == "StandardDoor" and not any(f["cmd"] == "CMD_AudioType" for f in c["fields"]):
                c["fields"].append({"index": -1, "cmd": "CMD_AudioType", "field_id": "99AC8E4B", "ds2_type": "string",
                                    "flags": 16, "value": "perhl01_ind", "confidence": "high",
                                    "note": "DS2 retail default for door_perhl01_ind"})
    door_json = dict(full, entities=doors)
    vfx.write_out(OUT / ("%s_doors.json" % zone), json.dumps(door_json, indent=1).encode())
    vfx.write_out(OUT / ("%s_door_asset_map.json" % zone), json.dumps(amap, indent=1).encode())
    vfx.write_out(OUT / ("%s_door_manifest.json" % zone), json.dumps({"resources": rows}, indent=1).encode())
    report["rows"] = len(rows)
    report["types"] = dict(collections.Counter(r["type"] for r in rows))
    vfx.write_out(OUT / ("%s_door_report.json" % zone), json.dumps(report, indent=1).encode())
    print(json.dumps({k: report[k] for k in ("doors", "assets", "missing", "rows", "types")}, indent=1))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("collect")
    c.add_argument("zone")
    c.add_argument("--keep-streamsets", action="store_true", help="keep the DS1 door stream set GUIDs")
    a = p.parse_args()
    {"collect": cmd_collect}[a.cmd](a)


if __name__ == "__main__":
    main()
