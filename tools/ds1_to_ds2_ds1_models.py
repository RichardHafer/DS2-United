"""DS1 models, rigs and banks the level's missing records need, converted into the stream that holds them.

  python -I tools/ds1_to_ds2_ds1_models.py check LEVEL_DIR --translated DIR [--root-translated JSON]
          [--map ds1_ch01] [--ds1-level DIR] [--exclude JSON ...] [--json OUT]
  python -I tools/ds1_to_ds2_ds1_models.py fix   (same arguments)

ds2_late_logic.py writes the DS1 records the zone pass skipped once their assets resolve. Props whose
model DS2 does not ship (no retail resource with the DS1 id in GUID word 0 or 3) stayed out: the crashed
Kellion, the gondola gate blocker, the invisible collision under the maintenance bay lift, the hangar
starfield, the floor grates, the corpse pose banks. This pass runs before late logic and, for every
missing record of a prop class, resolves each CMD_SetModel / CMD_SetRCB / CMD_SetBNK id in this order:

  1. already in the record's stream, in a level character stream, or (root records) in any stream
  2. a retail DS2 copy (ds1_to_ds2_retail_models.Retail.closure), then a documented stand-in from
     entities/tables/ds1_model_substitutes.json
  3. the DS1 resource itself: RCB and BNK are byte-identical in both games and copied; a MetaModel is
     rebuilt from a retail DS2 template with the same part layout (m1c1 Mesh + collision, m1 Mesh,
     c1 collision only), its Mesh converted (ds1_to_ds2_geo static, ds1_skinmesh skinned), its Havok 5.5
     collision converted (ds1_to_ds2_collision), Materials and textures converted unless the stream
     already has them. Other layouts go through ds1_mm.to_ds2 (as the character streams do).

Ids that collide with a retail DS2 resource are renamed (MetaModels keep theirs, records find them by
it). Resources go after the last chunk of their type; only the TOC sizes change.
"""
import argparse
import collections
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, r"E:/DS1_Work/ds1_to_ds2/cutscenes/tools")
import ds1_to_ds2_collision as col  # noqa: E402
import ds1_to_ds2_geo as geo  # noqa: E402
import ds1_to_ds2_retail_models as rm  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402
from mesh_materials import mesh_material_hashes  # noqa: E402

DS1_LEVEL = Path(r"W:/SteamLibrary/steamapps/common/Dead Space/ch01_flt/ch01_flt")
TEMPLATE_DIR = Path(r"E:/DS1_Work/ds1_to_ds2/geometry/scratch/ds2_templates")
PORT_CLASSES = {"ScriptableProp", "DamageableProp", "DismemberableProp", "Mover", "StandardContainer",
                "BreakableContainer"}
# classes another step owns (as in ds2_late_logic.OWNED); their records are never written by late logic
SKIP_CLASSES = {"ZoneRender", "Player", "LogEntry", "EquipCommand"}
HKX_TYPES = (0x33A16735, 0x33A1671E)
VFX_TYPE = 0x3A813F08
LAYOUTS = {("Mesh", "HKX"): "m1c1", ("Mesh",): "m1", ("HKX",): "c1"}


def gtext(words):
    return "%08X-%08X-%08X-%08X" % tuple(words)


def id_word(v):
    w = v.split("-") if isinstance(v, str) else []
    return w[0].upper() if len(w) == 4 else None


class Ds1:
    """DS1 chapter archives, read whole on demand (a few kept in memory)."""

    def __init__(self, level):
        self.level = Path(level)
        chap = self.level.parent / (self.level.name + ".str")
        self.chapters = [p for p in (chap, self.level.parent / (self.level.name + "_global.str")) if p.is_file()]
        self.all = self.chapters + sorted(p for p in self.level.rglob("*.str") if not p.name.lower().startswith("le_"))
        self.cache = {}

    def arch(self, p):
        if p not in self.cache:
            if len(self.cache) >= 8:
                self.cache.pop(next(iter(self.cache)))
            self.cache[p] = [a for a in geo.read_archive(p) if a.get("data") is not None]
        return self.cache[p]

    def order(self, stem):
        """Archives with the zone's own first, then the chapter, then the rest."""
        own = [p for p in self.all if p.stem.lower() == stem.lower() or p.parent.name.lower() == stem.lower()]
        return own + [p for p in self.chapters if p not in own] + [p for p in self.all if p not in own and p not in self.chapters]

    def find(self, kind, rid, stem):
        for p in self.order(stem):
            for a in self.arch(p):
                if a["type"] == kind and a["rid"] == rid:
                    return p, a
        return None, None


class Porter:
    def __init__(self, ds1, report):
        self.ds1 = ds1
        self.report = report
        self.retail_ids = geo.catalog_ids()
        self.taken = set(self.retail_ids)
        self.bank = geo.TemplateBank()
        # one retail Material per shader signature (geometry/scratch/ds2_templates), as the character streams use
        for f in sorted(TEMPLATE_DIR.glob("*.Material")):
            self.bank.add(f.read_bytes())
        for p in geo.ds2_template_archives():
            for a in geo.read_archive(p, {"Material"}):
                self.bank.add(a["data"])
        self.tpl = col.Templates(col.load_donors())
        self.mm_tpl = {}
        self.retail = rm.Retail()

    def template(self, alias):
        if alias not in self.mm_tpl:
            self.mm_tpl[alias] = zs.metamodel_template(alias)
        return self.mm_tpl[alias]

    def own_id(self, rid, text, have):
        if rid in self.retail_ids or rid in have["ids"]:
            new = geo.fresh_id("ds1:" + text, self.taken)
            self.report["renamed"].append("%08X %s -> %08X" % (rid, text, new))
            return new
        return rid

    @staticmethod
    def row(kind, name, path, words, data, why):
        r = {"type": kind, "name": name, "path": path, "words": list(words), "data": data}
        return {"type": kind, "name": name, "path": path, "guid": gtext(words[3:7]), "shdr": rm.shdr_bytes(r),
                "payload": data, "why": why}

    def copy(self, kind, rid, stem, rows, why):
        """RCB / BNK: the DS1 resource as it is."""
        p, a = self.ds1.find(kind, rid, stem)
        if a is None:
            return None
        rows.append(self.row(kind, a["name"], a["path"], a["words"], a["data"], why))
        return gtext(a["words"][3:7])

    def metamodel(self, rid, stem, rows, have, why):
        p, mm = self.ds1.find("MetaModel", rid, stem)
        if mm is None:
            return None, "no DS1 MetaModel %08X" % rid
        arcs = [p] + [c for c in self.ds1.chapters if c != p]
        by = {}
        for q in arcs:
            for a in self.ds1.arch(q):
                by.setdefault((a["type"], a["rid"]), a)
        refs = [w for _, w in geo.mm_assets(mm["data"])]
        kinds, parts, mats, start = [], [], set(), len(rows)
        skinned = False
        remap = {}
        for w in refs:
            if w[2] == geo.MESH:
                a = by.get(("Mesh", w[1]))
                if a is None:
                    return None, "mesh %08X of %s not found" % (w[1], mm["name"])
                import ds1_skinmesh
                if ds1_skinmesh.is_skinned(a["data"]):
                    skinned = True
                    mesh, vol, notes = ds1_skinmesh.convert(a["data"])
                    bad = ds1_skinmesh.check(mesh, vol)
                    if bad:
                        return None, "skinned mesh %s: %s" % (a["name"], bad[:2])
                else:
                    mesh, vol, notes = geo.convert_mesh(a["data"])
                mw = list(a["words"])
                mw[0], mw[2], mw[7] = geo.SHDR_MESH, geo.MESH, len(mesh)
                mrid = self.own_id(a["rid"], a["path"] + "|" + mm["name"], have)
                mw[3:6] = [mrid] * 3
                rows.append(self.row("Mesh", a["name"], a["path"], mw, mesh, mm["name"]))
                if vol:
                    vw = [geo.SHDR_VOLATILE, mw[1], geo.VOLATILE] + [~mrid & 0xFFFFFFFF] * 3 + [~mw[6] & 0xFFFFFFFF, len(vol)]
                    rows.append(self.row("MeshVolatile", a["name"] + ".volatile", a["path"], vw, vol, mm["name"]))
                mats |= set(mesh_material_hashes(mesh))
                kinds.append("Mesh")
                parts.append(gtext(mw[3:7]))
                remap[w[1]] = mw[3:7]
            elif w[2] in HKX_TYPES:
                a = by.get(("HKX", w[1]))
                if a is None:
                    return None, "collision %08X of %s not found" % (w[1], mm["name"])
                data, _rows, val = col.convert_data([a["data"]], self.tpl, {})
                if val["problems"] or val["geometry"]["missing"]:
                    return None, "collision of %s: %s" % (mm["name"], str(val["problems"][:2] or val["geometry"])[:160])
                hw = list(a["words"])
                hrid = self.own_id(a["rid"], a["path"] + "|" + mm["name"], have)
                hw[0], hw[1], hw[2] = 0x5393AC01, 0x00010010, 0x33A16735
                hw[3:6] = [hrid] * 3
                hw[7] = len(data)
                rows.append(self.row("HKX", a["name"], a["path"], hw, data, mm["name"]))
                kinds.append("HKX")
                parts.append(gtext(hw[3:7]))
                remap[w[1]] = hw[3:7]
            elif w[2] == VFX_TYPE:
                guid = self.effect(w[1], stem, rows, have, mm["name"])
                if guid is None:
                    return None, "effect %08X of %s not found" % (w[1], mm["name"])
                kinds.append("VFX")
                remap[w[1]] = [int(x, 16) for x in guid.split("-")]
            else:
                return None, "part type %08X of %s not handled" % (w[2], mm["name"])
        if not self.materials(mats, arcs, rows, have, mm["name"]):
            del rows[start:]
            return None, "a material of %s has no DS2 shader template" % mm["name"]
        mm_words = list(mm["words"])
        guid = gtext(mm_words[3:7])
        # the templates are static zone models; skinned ones keep their own layout
        alias = None if skinned else LAYOUTS.get(tuple(kinds))
        if alias:
            tpl = self.template(alias)
            want = len([q for q in zs.metamodel_parts(tpl) if q[1] != zs.MM_TYPE_NAV])
            if alias == "c1":
                parts = parts * want
            data = zs.retarget_metamodel(tpl, guid, parts)
            how = "template " + alias
        else:
            import ds1_mm
            m = ds1_mm.to_ds2(ds1_mm.parse(mm["data"]))
            assets = []
            for a in m["assets"]:
                words = list(struct.unpack("<8I", a))
                if words[1] in remap:
                    nw = remap[words[1]]
                    words[1], words[3], words[4], words[5], words[6] = nw[0], nw[0], nw[1], nw[2], nw[3]
                assets.append(struct.pack("<8I", *words))
            m["assets"] = assets
            data = ds1_mm.write(m)
            how = "ds1_mm.to_ds2"
        mm_words[7] = len(data)
        rows.append(self.row("MetaModel", mm["name"], mm["path"], mm_words, data, why))
        self.report["models"].append({"model": mm["name"], "id": "%08X" % rid, "how": how, "parts": kinds,
                                      "resources": len(rows) - start, "for": why})
        return guid, None

    def effect(self, rid, stem, rows, have, why):
        """An effect part: DS2's copy of the same effect, else the DS1 one converted."""
        found = {}
        guid = self.retail.closure("%08X" % rid, "VFX", found, {"missing": self.report["missing"]})
        if guid:
            for r in found.values():
                rows.append({"type": r["type"], "name": r["name"], "path": r["path"], "guid": r["guid"],
                             "shdr": r["shdr"], "payload": r["payload"], "why": why})
            return guid
        p, a = self.ds1.find("VFX", rid, stem)
        if a is None:
            return None
        import ds1_to_ds2_vfx as vfx
        conv, notes = vfx.convert(a["data"], json.loads((vfx.OUT / "upgrade_rules.json").read_text(encoding="utf-8")))
        if conv is None:
            return None
        w = list(a["words"])
        w[7] = len(conv)
        rows.append(self.row("VFX", a["name"], a["path"], w, conv, why))
        return gtext(w[3:7])

    def materials(self, keys, arcs, rows, have, why):
        mats = {}
        for q in arcs:
            for a in self.ds1.arch(q):
                if a["type"] == "Material" and len(a["data"]) > 8:
                    mats.setdefault(geo.u32(a["data"], 8), a)
        heads, datas = geo.texture_index([(q.stem, self.ds1.arch(q)) for q in arcs])
        by_tex = {k[1]: k for k in heads}
        used = set()
        for key in sorted(keys):
            if key in have["material_keys"]:
                continue
            a = mats.get(key)
            if a is None:
                self.report["missing"].append("material %08X (%s)" % (key, why))
                continue
            try:
                data, m1, _notes = geo.convert_material(a["data"], self.bank)
            except geo.FormatError as exc:
                self.report["missing"].append("material %s: %s (%s)" % (a["name"], exc, why))
                return False
            words = list(a["words"])
            if a["rid"] in self.retail_ids:
                rid = geo.fresh_id("ds1:" + a["name"], self.taken)
                words[3:7] = [rid] * 4
            words[7] = len(data)
            rows.append(self.row("Material", a["name"], a["path"], words, data, why))
            have["material_keys"].add(key)
            for prm in m1["params"]:
                if prm["type"] == 5:
                    used.add(struct.unpack("<II", prm["value"]))
        for dir_id, tex_id in sorted(used):
            k = (dir_id, tex_id) if (dir_id, tex_id) in heads else by_tex.get(tex_id)
            if k is None or k not in datas:
                self.report["missing"].append("texture %08X/%08X (%s)" % (dir_id, tex_id, why))
                continue
            if k in have["textures"]:
                continue
            h, d = heads[k][1], datas[k][1]
            hdata = geo.convert_tg4h(h["data"])
            hw = list(h["words"])
            hw[7] = len(hdata)
            dw = list(d["words"])
            dw[7] = len(d["data"])
            rows.append(self.row("tg4h", h["name"], h["path"], hw, hdata, why))
            rows.append(self.row("tg4d", d["name"], d["path"], dw, d["data"], why))
            have["textures"].add(k)
        return True


def stream_assets(items):
    """word0/word3 -> GUID of the assets in a stream, plus material keys and texture keys."""
    ids, mkeys, tex = {}, set(), set()
    for it in items:
        t = it["meta"]["type"]
        w = struct.unpack_from("<8I", bytes(it["shdr"]), 4)
        if t in ("MetaModel", "RCB", "BNK", "VFX", "Mesh", "HKX"):
            ids.setdefault("%08X" % w[3], gtext(w[3:7]))
            ids.setdefault("%08X" % w[6], gtext(w[3:7]))
        elif t == "Material":
            try:
                mkeys.add(struct.unpack_from("<I", bytes(it["payload"]), 8)[0])
            except struct.error:
                pass
        elif t in ("tg4h", "tg4d"):
            tex.add((w[5], w[6]))
    return ids, mkeys, tex


def excluded(paths):
    out = set()
    for p in paths:
        try:
            d = json.loads(Path(p).read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        stack = [d]
        while stack:
            o = stack.pop()
            if isinstance(o, dict):
                for k, v in o.items():
                    if k in ("remove_level_records", "replaces_level_records") and isinstance(v, list):
                        out.update(x for x in v if isinstance(x, str))
                    else:
                        stack.append(v)
            elif isinstance(o, list):
                stack.extend(o)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--translated", required=True)
    ap.add_argument("--root-translated")
    ap.add_argument("--map", default="ds1_ch01")
    ap.add_argument("--ds1-level", default=str(DS1_LEVEL))
    ap.add_argument("--exclude", nargs="*", default=[])
    ap.add_argument("--json")
    a = ap.parse_args()
    level = Path(a.level)
    root = level / (a.map + ".str")
    zones = sorted((level / a.map).glob("*.str"))
    chars = sorted((level / "chars").glob("*.str"))
    have_rec, keys, per = set(), set(), {}
    char_ids = {}
    for f in [root] + zones + chars:
        _, items = zs.read_assets(f)
        per[f] = items
        for it in items:
            if it["meta"]["type"] == "SimGroup":
                for r in sw.read_group(it["payload"])["records"]:
                    have_rec.add(r["guid"])
                    w = r["guid"].split("-")
                    keys.add((w[0], w[1], w[3]))
        if f in chars:
            char_ids.update(stream_assets(items)[0])
    any_ids = dict(char_ids)
    for f in [root] + zones:
        any_ids.update(stream_assets(per[f])[0])
    skip = excluded(a.exclude)
    jobs = [(z, Path(a.translated) / ("%s_translated.json" % z.stem)) for z in zones]
    jobs = [(z, t) for z, t in jobs if t.is_file()]
    if a.root_translated:
        jobs.append((root, Path(a.root_translated)))
    report = {"models": [], "copied": [], "retail": [], "substituted": [], "renamed": [], "missing": [],
              "unresolved": [], "streams": {}}
    porter = None
    toc_path = level / (a.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes())
    changed = 0
    for zf, tpath in jobs:
        ents = json.loads(tpath.read_text(encoding="utf-8"))["entities"]
        items = per[zf]
        ids, mkeys, tex = stream_assets(items)
        visible = dict(any_ids) if zf == root else dict(ids, **{k: v for k, v in char_ids.items() if k not in ids})
        have = {"material_keys": set(mkeys), "textures": set(tex), "ids": {int(k, 16) for k in ids}}
        rows, done, why_of = [], {}, {}
        for e in ents:
            w = e["guid"].split("-")
            if e["guid"] in have_rec or (w[0], w[1], w[3]) in keys or e["guid"] in skip:
                continue
            if e.get("ds1_class") not in PORT_CLASSES or e.get("ds1_class") in SKIP_CLASSES:
                continue
            for cmd, word in rm.wanted(e).items():
                if word in visible or word in done:
                    continue
                kind = rm.asset_kind(cmd)
                why = "%s %s" % (e["ds1_class"], e["guid"])
                if a.cmd == "check":
                    report["unresolved"].append({"stream": zf.name, "record": e["guid"], "cmd": cmd, "id": word})
                    done[word] = None
                    continue
                if porter is None:
                    porter = Porter(Ds1(a.ds1_level), report)
                found = {}
                guid = porter.retail.closure(word, kind, found, {"missing": report["missing"]})
                if guid:
                    report["retail"].append({"stream": zf.name, "id": word, "kind": kind, "for": why})
                elif kind == "MetaModel" and word in rm.SUBSTITUTES:
                    guid = porter.retail.closure(rm.SUBSTITUTES[word]["ds2_resource"], "MetaModel", found,
                                                 {"missing": report["missing"]})
                    if guid:
                        report["substituted"].append({"stream": zf.name, "id": word, "ds2": rm.SUBSTITUTES[word]["ds2"]})
                for r in found.values():
                    rows.append({"type": r["type"], "name": r["name"], "path": r["path"], "guid": r["guid"],
                                 "shdr": r["shdr"], "payload": r["payload"], "why": why})
                if not guid and kind in ("RCB", "BNK"):
                    guid = porter.copy(kind, int(word, 16), zf.stem, rows, why)
                    if guid:
                        report["copied"].append({"stream": zf.name, "id": word, "kind": kind, "for": why})
                elif not guid and kind == "MetaModel":
                    guid, err = porter.metamodel(int(word, 16), zf.stem, rows, have, why)
                    if err:
                        report["unresolved"].append({"stream": zf.name, "record": e["guid"], "cmd": cmd, "id": word,
                                                     "why": err})
                elif not guid:
                    report["unresolved"].append({"stream": zf.name, "record": e["guid"], "cmd": cmd, "id": word,
                                                 "why": "no retail copy"})
                done[word] = guid
                if guid:
                    visible[word] = guid
                    if zf == root:
                        any_ids[word] = guid
        if a.cmd != "fix" or not rows:
            continue
        present = rm.stream_keys(items)
        new, seen = [], set()
        for r in rows:
            k = (r["type"], r["guid"], r["name"].lower())
            if k in present or k in seen:
                continue
            seen.add(k)
            new.append(r)
        sg = next(it for it in items if it["meta"]["type"] == "SimGroup")
        res = rm.insert_resources(items, new, bytes(sg["payload"]))
        blob, _ = zs.write_stream(res)
        zs.validate_layout(blob)
        hits = [x for x in toc.entries if x["name"].lower().split("\\")[-1] == zf.stem.lower()]
        if len(hits) != 1:
            raise SystemExit("%s: %d TOC entries" % (zf.name, len(hits)))
        hits[0]["size"] = sum(r["size"] for r in res)
        zf.write_bytes(blob)
        changed += 1
        report["streams"][zf.name] = {"added": dict(collections.Counter(r["type"] for r in new)),
                                      "bytes": sum(len(r["payload"]) for r in new)}
        print("%-36s +%d resources (%d KB) %s" % (zf.name, len(new), report["streams"][zf.name]["bytes"] // 1024,
                                                  report["streams"][zf.name]["added"]))
    if changed:
        toc_path.write_bytes(toc.write())
        for zf in report["streams"]:
            f = root if zf == root.name else level / a.map / zf
            r = zs.verify(f, toc_path, quiet=True)
            if r["errors"]:
                raise SystemExit("%s: %s" % (zf, r["errors"][:3]))
    for m in report["models"]:
        print("  model %-40s %-14s parts %s" % (m["model"], m["how"], ",".join(m["parts"])))
    for u in report["unresolved"]:
        print("  unresolved %s %s %s %s %s" % (u["stream"], u["record"], u["cmd"], u["id"], u.get("why", "")))
    if a.json:
        Path(a.json).write_bytes(json.dumps(report, indent=1).encode("utf-8"))
    print("DS1 assets of missing records: %d models ported, %d rigs/banks copied, %d retail, %d substituted, "
          "%d unresolved%s" % (len(report["models"]), len(report["copied"]), len(report["retail"]),
                               len(report["substituted"]), len(report["unresolved"]),
                               ", %d streams changed" % changed if a.cmd == "fix" else ""))
    return 1 if a.cmd == "check" and report["unresolved"] else 0


if __name__ == "__main__":
    sys.exit(main())
