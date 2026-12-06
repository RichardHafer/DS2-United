"""DS1 props, elevators and the tram with the DS2 retail models that share their DS1 resource ids.

  python -I tools/ds1_to_ds2_retail_models.py census --level LEVEL_DIR
  python -I tools/ds1_to_ds2_retail_models.py build --level LEVEL_DIR --out OUT_DIR [--zones a,b]

DS2 ships many DS1 models under the DS1 resource id as GUID word 0, as the door tool found for the Ishimura
doors: the caged freight elevator (elevator_caged01_mm, ch08_ish lifta_z01), the tram (tram_01_mm, ch08_ish
tram), the duffle bags, suitcases, mugs and canisters the player throws with kinesis, and most crates.
The entity translation left these records without CMD_SetModel (no asset map), so the movers and props
exist but have nothing to show or collide with, and 100+ props were left out entirely.

For every zone stream this pass
  - collects each needed retail MetaModel with its parts, mesh volatiles, materials, textures (unless
    resident in global_assets), and RCB/BNK when the DS1 record names them, with their retail SHDR,
  - adds the model rows to records already in the zone (same GUID),
  - writes the zone's missing prop records (DamageableProp, StandardContainer, ScriptableProp, Mover) with
    the same translation rules as the zone logic, now that their assets resolve,
  - inserts the resources after the last chunk of the same type (retail order) and updates the TOC.
Only zone streams that change and the TOC are written to OUT_DIR.
"""
import argparse
import collections
import hashlib
import json
import shutil
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds1_to_ds2_geo as geo  # noqa: E402
import ds1_to_ds2_vfx as vfx  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402
import ds2_spawn_parts as sp  # noqa: E402
from mesh_materials import mesh_material_hashes, material_hash, material_texture_paths  # noqa: E402

E = Path("E:/DS1_Work/ds1_to_ds2")
ENT_OUT = E / "entities/out"
DS2_WORK = vfx.DS2_WORK
CLASSES = ("Mover", "ScriptableProp", "DamageableProp", "StandardContainer")
ASSET_CMDS = {"CMD_SetModel": "MetaModel", "CMD_SetRCB": "RCB", "CMD_SetBNK": "BNK"}
ASSET_TYPES = ("MetaModel", "RCB", "BNK", "VFX")
# DS1 entity groups that no zone stream holds yet, written whole into the zone they belong to
# (lift_mainBay_z01: the maintenance bay elevator down to the storage room, 82 entities)
GROUP_ZONES = {"lift_mainBay_z01": "mainBay_z01"}
FIELD_FLAGS = 12
SUBSTITUTES_PATH = E / "entities/tables/ds1_model_substitutes.json"
SUBSTITUTES = {k: v for k, v in (json.loads(SUBSTITUTES_PATH.read_text(encoding="utf-8")) if SUBSTITUTES_PATH.is_file()
                                 else {}).items() if not k.startswith("_") and v.get("ds2_resource")}
OFFSET = (-67.0, -283.0, 51.0)


def load_json(p):
    return json.loads(Path(p).read_text(encoding="utf-8"))


def write_json(p, obj):
    Path(p).parent.mkdir(parents=True, exist_ok=True)
    Path(p).write_bytes(json.dumps(obj, indent=1).encode("utf-8"))


def guid_of(r):
    return "%08X-%08X-%08X-%08X" % tuple(r["words"][3:7])


def shdr_bytes(r):
    w = r["words"]
    head = struct.pack("<4sIHHI4II", b"RDHS", w[0], w[1] & 0xFFFF, w[1] >> 16, w[2], *w[3:7], w[7])
    return zs.pad4(head + (r["name"] + "\0" + r["path"] + "\0" + r["type"] + "\0").encode("latin1"))


def asset_word(v):
    if not isinstance(v, str):
        return None
    w = v.split("-")
    return w[0].upper() if len(w) == 4 and len(set(w)) == 1 else None


def zone_entities(level_zones, groups=True):
    """zone stem -> (translated entities, entities of whole groups placed there)."""
    stems = {z.lower(): z for z in level_zones}
    out = collections.defaultdict(list)
    whole = collections.defaultdict(list)
    for p in sorted(ENT_OUT.glob("*__*.json")):
        d = load_json(p)
        z = stems.get(str(d["zone"]).lower())
        if z:
            out[z] += d["entities"]
        elif groups and d["zone"] in GROUP_ZONES and GROUP_ZONES[d["zone"]].lower() in stems:
            whole[stems[GROUP_ZONES[d["zone"]].lower()]] += d["entities"]
    return out, whole


def asset_kind(cmd):
    return ASSET_CMDS.get(cmd) or ("VFX" if cmd.endswith("VFX") or cmd == "CMD_SetVFXFile" else None)


def wanted(e, effects=False):
    """{cmd: DS1 id word} of the asset fields of a translated entity (effects too when asked)."""
    out = {}
    for c in e["components"]:
        for f in c["fields"]:
            cmd = f.get("cmd") or ""
            if cmd in ASSET_CMDS or (effects and asset_kind(cmd) == "VFX"):
                w = asset_word(f["value"])
                if w:
                    out[cmd] = w
    return out


class Retail:
    """Retail DS2 resources by resource id, with the dependency closure the door tool uses."""

    def __init__(self):
        self.where = collections.defaultdict(list)
        with open(vfx.CATALOG, encoding="utf-8") as fh:
            for line in fh:
                if not any('"%s"' % t in line for t in ASSET_TYPES):
                    continue
                r = json.loads(line)
                if r["type"] in ASSET_TYPES:
                    self.where[("%08X" % r["resource_id"], r["type"])].append(r["archive"].replace("\\", "/"))
        self.cat = vfx.ds2_index(("tg4h",))["tg4h"]
        self.archives = {}
        self._resident = None

    def arch(self, p):
        if p not in self.archives:
            if len(self.archives) >= 6:
                # chapter roots are large; keep memory bounded
                self.archives.pop(next(iter(self.archives)))
            self.archives[p] = [r for r in geo.read_archive(DS2_WORK / p) if r.get("data") is not None]
        else:
            self.archives[p] = self.archives.pop(p)
        return self.archives[p]

    def find(self, srcs, pred):
        for p in srcs:
            for r in self.arch(p):
                if pred(r):
                    return p, r
        return None, None

    def resident_materials(self):
        if self._resident is None:
            self._resident = {material_hash(x["data"]) for x in
                              geo.read_archive(DS2_WORK / "ds2dat10/global_assets/global_assets.str", types={"Material"})
                              if x["type"] == "Material" and x.get("data")}
        return self._resident

    def sources(self, rid, kind):
        arcs = sorted(self.where.get((rid, kind), []), key=lambda a: (len(a), a))
        # zone streams first (smaller reads); the chapter root holds the rest of a chapter's shared assets
        out = []
        for a in arcs[:1]:
            out.append(a)
            parts = a.split("/")
            if len(parts) > 3:
                out.append("/".join(parts[:2] + [parts[1] + ".str"]))
        return [a for a in out if (DS2_WORK / a).exists()]

    def closure(self, rid, kind, rows, report):
        """Add the resource and what it needs to rows (dict keyed like the door tool). Returns its GUID."""
        srcs = self.sources(rid, kind)
        p, r = self.find(srcs, lambda x: x["type"] == kind and "%08X" % x["words"][3] == rid)
        if r is None:
            return None
        self.add(rows, p, r, kind + " field")
        if kind == "VFX":
            self.effect_needs(rows, srcs, r, report)
        if kind != "MetaModel":
            return guid_of(r)
        for _, tid, words in zs.metamodel_parts(r["data"]):
            g = "%08X-%08X-%08X-%08X" % tuple(words)
            pp, part = self.find(srcs, lambda x, g=g: guid_of(x) == g)
            if part is None:
                report["missing"].append("MetaModel %s part %08X %s" % (r["name"], tid, g))
                continue
            self.add(rows, pp, part, r["name"])
            if part["type"] == "VFX":
                self.effect_needs(rows, srcs, part, report)
            if part["type"] != "Mesh":
                continue
            vol = "%08X-%08X-%08X-%08X" % tuple(~w & 0xFFFFFFFF for w in words)
            pv, v = self.find(srcs, lambda x: x["type"] == "MeshVolatile" and guid_of(x) == vol)
            if v is None:
                report["missing"].append("MeshVolatile of %s" % part["name"])
            else:
                self.add(rows, pv, v, part["name"])
            for h in mesh_material_hashes(part["data"]):
                pm, m = self.find(srcs, lambda x: x["type"] == "Material" and material_hash(x["data"]) == h)
                if m is None and h in self.resident_materials():
                    continue
                if m is None:
                    report["missing"].append("Material %08X of %s" % (h, part["name"]))
                    continue
                self.add(rows, pm, m, part["name"])
                self.textures(rows, srcs, [t.split("\\")[-1] for t in material_texture_paths(m["data"])], m["name"],
                              report)
        return guid_of(r)

    def effect_needs(self, rows, srcs, r, report, depth=0):
        kids, names = vfx.child_names(r["data"])
        self.textures(rows, srcs, [n for tag, ns in names.items() if tag != "cnf." for n in ns
                                   if n in self.cat or n.lower() in self.cat], r["name"], report)
        for k in kids if depth < 4 else ():
            pk, kr = self.find(srcs, lambda x: x["type"] == "VFX" and x["name"].lower() == k + ".vfx")
            if kr is None:
                report["missing"].append("child VFX %s of %s" % (k, r["name"]))
            else:
                self.add(rows, pk, kr, r["name"])
                self.effect_needs(rows, srcs, kr, report, depth + 1)

    def textures(self, rows, srcs, names, why, report):
        for n in sorted(set(names)):
            arcs = [a for a, _, _ in self.cat.get(n, [])]
            if vfx.resident(arcs):
                continue
            for t in ("tg4h", "tg4d"):
                p, r = self.find(srcs, lambda x, t=t: x["type"] == t and x["name"].lower() == n)
                if r is None and arcs:
                    extra = sorted(arcs, key=len)[0].replace("\\", "/")
                    p, r = self.find([extra], lambda x, t=t: x["type"] == t and x["name"].lower() == n)
                if r is None:
                    report["missing"].append("%s %s (%s)" % (t, n, why))
                else:
                    self.add(rows, p, r, why)

    @staticmethod
    def add(rows, p, r, why):
        g = guid_of(r)
        key = (r["type"], g, r["name"].lower())
        if key not in rows:
            rows[key] = {"type": r["type"], "name": r["name"], "path": r["path"], "guid": g, "shdr": shdr_bytes(r),
                         "payload": r["data"], "source": p, "why": why}


# ---------------------------------------------------------------- stream edit

def item_res(it):
    return {"type": it["meta"]["type"], "shdr": it["shdr"].hex(), "raw": it["pieces"], "payload": b"",
            "size": it["meta"]["size"]}


def stream_keys(items):
    out = set()
    for it in items:
        w = struct.unpack_from("<4I", bytes(it["shdr"]), 16)
        out.add((it["meta"]["type"], "%08X-%08X-%08X-%08X" % w, it["meta"]["name"].lower()))
    return out


def insert_resources(items, new_rows, new_sg):
    """Existing chunks with new resources after the last chunk of their type (or of the nearest earlier
    type in retail order) and the SimGroup payload replaced."""
    order = zs.TYPE_ORDER
    res = []
    for it in items:
        if it["meta"]["type"] == "SimGroup":
            shdr = bytearray(it["shdr"])
            struct.pack_into("<I", shdr, 32, len(new_sg))
            res.append({"type": "SimGroup", "shdr": bytes(shdr).hex(), "payload": new_sg, "size": len(new_sg)})
        else:
            res.append(item_res(it))
    by_type = collections.defaultdict(list)
    for r in new_rows:
        by_type[r["type"]].append({"type": r["type"], "shdr": r["shdr"].hex(), "payload": r["payload"],
                                   "size": len(r["payload"])})
    for t in sorted(by_type, key=lambda t: -order.index(t) if t in order else 0):
        rank = order.index(t) if t in order else order.index("RCB")
        at = None
        for k, r in enumerate(res):
            rt = r["type"]
            if rt in order and order.index(rt) <= rank:
                at = k + 1
        if at is None:
            at = 0
        res[at:at] = by_type[t]
    return res


# ---------------------------------------------------------------- build

def add_model_rows(g, rec, fields, names, log):
    """Append asset rows to an existing record's own image."""
    ims = {im["image_id"]: im for im in g["images"]}
    im = ims[rec["image_id"]]
    if sum(1 for r in g["records"] if r["image_id"] == rec["image_id"]) != 1:
        log.append("%s: image shared, model not added" % rec["guid"])
        return 0
    have = {g["rows"][j]["field_id"] for j in im["rows"]}
    n = 0
    for cmd, guid in fields.items():
        fid = int(names_field_id(names, cmd), 16)
        if fid in have:
            continue
        im["rows"].insert(0, len(g["rows"]))
        g["rows"].append({"field_id": fid, "desc": 0xFFFF, "flags": FIELD_FLAGS, "vi": 0xFF,
                          "value": struct.pack("<4I", *zs.guid_words(guid))})
        n += 1
    return n


_FIELD_IDS = {}


def spawn_children(data, items, rows, retail, owners, zrep):
    """Records whose model has spawn parts (destructible debris) get the child records the part ctor
    looks up by the owner's GUID (ds2_spawn_parts), copied from a retail owner of the same model."""
    g = sw.read_group(data)
    models = {}
    for it in items:
        if it["meta"]["type"] == "MetaModel":
            models["%08X-%08X-%08X-%08X" % struct.unpack_from("<4I", bytes(it["shdr"]), 16)] = bytes(it["payload"])
    for r in rows.values():
        if r["type"] == "MetaModel":
            models.setdefault(r["guid"], bytes(r["payload"]))
    present = {r["guid"] for r in g["records"]}
    mini = sp.new_group(g["identity"])
    have_images = {im["image_id"] for im in g["images"]}
    added = []
    for rec in g["records"]:
        m = sp.record_model(g, rec)
        n = len(sp.spawn_parts(models[m])) if m in models else 0
        if not n or all(sp.child_guid(rec["guid"], i) in present for i in range(n)):
            continue
        hit = owners.find(m, n)
        if hit is None:
            zrep["missing"].append("spawn children of %s (model %s, %d parts): no retail owner" % (rec["guid"], m, n))
            continue
        arc, src_g, owner = hit
        before = len(mini["records"])
        refs = sp.clone_children(src_g, owner, rec["guid"], rec["matrix"], mini, have_images)
        for ref in refs:
            rid = ref.split("-")[0]
            if ref not in models and retail.closure(rid, "MetaModel", rows, zrep) is None:
                retail.closure(rid, "VFX", rows, zrep)
        for r in mini["records"][before:]:
            present.add(r["guid"])
            added.append({"owner": rec["guid"], "child": r["guid"], "model": m, "from": "%s %s" % (arc, owner["guid"])})
    zrep["spawn_children"] = added
    if not added:
        return data, 0
    # the loader registers records in group order: children must come before their owner
    merged = sw.read_group(sw.merge_groups(g, mini))
    merged["records"] = sp.children_first(merged["records"])
    return sw.write_group(merged), len(added)


def names_field_id(names, cmd):
    if not _FIELD_IDS:
        for c, d in names.classes.items():
            for lv in d["levels"]:
                for a in lv["attrs"]:
                    _FIELD_IDS.setdefault(a["name"], a["field_id"])
    return _FIELD_IDS[cmd]


def plan(level, zones_filter=None, groups=True):
    root, zones = gaps.level_streams(level)
    zmap, whole = zone_entities([z.stem for z in zones], groups)
    out = []
    for f in zones:
        if zones_filter and f.stem not in zones_filter:
            continue
        ents = [e for e in zmap.get(f.stem, []) if e["ds1_class"] in CLASSES and wanted(e).get("CMD_SetModel")]
        if ents or whole.get(f.stem):
            out.append((f, ents, whole.get(f.stem, [])))
    return root, zones, out


def cmd_census(args):
    retail = Retail()
    _, _, todo = plan(Path(args.level))
    rows = collections.Counter()
    for f, ents, _ in todo:
        g, items = gaps.stream_group(f)
        present = {r["guid"] for r in g["records"]}
        keys = {k[1].split("-")[0] for k in stream_keys(items)}
        for e in ents:
            w = wanted(e)["CMD_SetModel"]
            where = "in stream" if w in keys else "retail" if retail.where.get((w, "MetaModel")) else "DS1 only"
            rows[(e["ds1_class"], "in level" if e["guid"] in present else "missing", where)] += 1
    for k, v in sorted(rows.items()):
        print("%-18s %-9s %-10s %4d" % (k + (v,)))


def cmd_build(args):
    level, out = Path(args.level), Path(args.out)
    gaps.refuse_game(out)
    names = gaps.Names()
    rtypes = load_json(gaps.RETAIL_TYPES)
    retail = Retail()
    owners = sp.RetailOwners(DS2_WORK)
    root, zones, todo = plan(level, set(args.zones.split(",")) if args.zones else None)
    taken = set(zs.retail_image_ids())
    groups = {}
    for f in zones + [root]:
        g, items = gaps.stream_group(f)
        groups[f] = (g, items)
        taken.update(im["image_id"] for im in g["images"])
    toc_path = level / (root.stem + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes())
    report = {"level": str(level), "zones": {}}
    written = {}
    for f, ents, group_ents in todo:
        g, items = groups[f]
        if zs.write_stream([item_res(it) for it in items])[0] != f.read_bytes():
            raise SystemExit("%s does not rewrite identically" % f)
        keys = stream_keys(items)
        in_stream = {k[1].split("-")[0]: k[1] for k in keys if k[0] in ASSET_TYPES}
        zrep = {"missing": [], "models": {}, "ds1_only": collections.Counter(), "log": []}
        rows = {}
        amap = {}
        present = {r["guid"]: r for r in g["records"]}
        group_ents = [e for e in group_ents if e["guid"] not in present]
        for e in ents + group_ents:
            for cmd, w in wanted(e, effects=e in group_ents).items():
                if w in amap or w in zrep["ds1_only"]:
                    continue
                if w in in_stream:
                    amap[w] = {"guid": in_stream[w], "name": "(in stream)"}
                    continue
                guid = retail.closure(w, asset_kind(cmd), rows, zrep)
                if not guid and cmd == "CMD_SetModel" and w in SUBSTITUTES:
                    # DS1-only model with a documented DS2 stand-in (entities/tables/ds1_model_substitutes.json)
                    guid = retail.closure(SUBSTITUTES[w]["ds2_resource"], "MetaModel", rows, zrep)
                    if guid:
                        zrep.setdefault("substituted", {})[w] = SUBSTITUTES[w]["ds2"]
                if guid:
                    amap[w] = {"guid": guid, "name": cmd}
                elif cmd == "CMD_SetModel":
                    zrep["ds1_only"][w] += 1
        added_rows, fixed = 0, []
        new_ents = []
        for e in ents:
            w = wanted(e)
            if w["CMD_SetModel"] not in amap:
                continue
            fields = {cmd: amap[x]["guid"] for cmd, x in w.items() if x in amap}
            if e["guid"] in present:
                n = add_model_rows(g, present[e["guid"]], fields, names, zrep["log"])
                if n:
                    added_rows += n
                    fixed.append({"guid": e["guid"], "class": e["ds1_class"], "fields": fields})
            else:
                new_ents.append(e)
        new_ents += [e for e in group_ents if e not in new_ents]
        zrep["group_entities"] = len(group_ents)
        new_specs = []
        if new_ents:
            specs, rep = sw.logic_entities({"zone": f.stem, "entities": new_ents}, names.classes,
                                           dict(rtypes, image_ids=taken), OFFSET, asset_map=amap)
            new_specs = specs
            zrep["new_skipped"] = rep["skipped"]
            zrep["new_records"] = dict(collections.Counter(w["class"] for w in rep["written"]))
        data = sw.write_group(g)
        if new_specs:
            data = sw.merge_groups(sw.read_group(data), sw.read_group(sw.build_logic_group(g["identity"], new_specs, None)))
        data, n_spawn = spawn_children(data, items, rows, retail, owners, zrep)
        if sw.write_group(sw.read_group(data)) != data:
            raise SystemExit("%s: group does not read back" % f)
        new_rows = [r for k, r in rows.items() if k not in keys]
        zrep["resources_added"] = dict(collections.Counter(r["type"] for r in new_rows))
        zrep["resource_bytes"] = sum(len(r["payload"]) for r in new_rows)
        zrep["records_fixed"] = fixed
        zrep["models"] = {w: v for w, v in amap.items()}
        zrep["ds1_only"] = dict(zrep["ds1_only"])
        if not fixed and not new_specs and not n_spawn:
            report["zones"][f.stem] = zrep
            continue
        res = insert_resources(items, new_rows, data)
        blob, _ = zs.write_stream(res)
        zs.validate_layout(blob)
        stem = f.stem.lower()
        hits = [x for x in toc.entries if x["name"].lower().split("\\")[-1] == stem]
        if len(hits) != 1:
            raise SystemExit("%s: %d TOC entries" % (f, len(hits)))
        hits[0]["size"] = sum(r["size"] for r in res)
        written[f] = blob
        report["zones"][f.stem] = zrep
        print("%-20s fixed %3d  new %3d  spawn children %2d  resources +%d (%d KB)  ds1-only models %d" % (
            f.stem, len(fixed), len(new_specs), n_spawn, len(new_rows), zrep["resource_bytes"] // 1024, len(zrep["ds1_only"])))
    if out.exists():
        shutil.rmtree(out)
    for f, blob in written.items():
        dst = out / f.relative_to(level)
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(blob)
    out.mkdir(parents=True, exist_ok=True)
    (out / toc_path.name).write_bytes(toc.write())
    problems = []
    for f in written:
        r = zs.verify(out / f.relative_to(level), out / toc_path.name, quiet=True)
        problems += ["%s: %s" % (f.name, e) for e in r["errors"]]
    report["problems"] = problems
    report["files"] = {str(p.relative_to(out)).replace("\\", "/"): hashlib.sha256(p.read_bytes()).hexdigest()
                       for p in sorted(out.rglob("*")) if p.is_file()}
    write_json(out.parent / ("%s_retail_models_report.json" % out.name), report)
    print("changed %d zones -> %s; problems %d" % (len(written), out, len(problems)))
    for p in problems[:10]:
        print("  PROBLEM", p)
    return 1 if problems else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("census")
    p.add_argument("--level", required=True)
    p = sub.add_parser("build")
    p.add_argument("--level", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--zones", help="comma list of zone stems (default: all)")
    args = ap.parse_args()
    return {"census": cmd_census, "build": cmd_build}[args.cmd](args) or 0


if __name__ == "__main__":
    sys.exit(main())
