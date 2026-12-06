"""DS1 logic records the first zone pass skipped, written into the merged level after all.

  python -I tools/ds2_late_logic.py check LEVEL_DIR --translated DIR --retail-types JSON --tables DIR
          [--map ds1_ch01] [--offset x,y,z] [--exclude JSON ...]
  python -I tools/ds2_late_logic.py fix   (same arguments)

The zone logic pass (entities/build_v12.py -> ds2_simgroup_write.cmd_logic) skipped every class its
retail type table had no word for (TimerUtil, TriggerHurt, KeyLock, SaveKiosk, ...: the table came from a
sample of streams) and every record whose asset was not converted yet. Later steps supplied most of them
(effects, props, sounds); 138 stayed missing (30.11.). For each zone this takes the translated DS1
entities (<zone>_translated.json) that are in no stream of the level, neither under their own GUID nor
under a copy that differs in word 2 only (the enemies build salts word 2), and not removed on purpose by
another step (--exclude: manifests whose remove_level_records / replaces_level_records list GUIDs), and
runs the same logic writer on them with a full retail type table and the zone's current assets merged
into the zone root. What the writer still skips is reported with its reason.
"""
import argparse
import json
import shutil
import struct
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

ASSET_TYPES = ("MetaModel", "VFX", "RCB", "BNK", "SBK", "Mesh", "HKX")
# classes another step owns or that have no place in a DS2 level
OWNED = {"ZoneRender", "Player", "VentMarker", "StreamSet", "Checkpoint", "AnimateLight", "TriggerShadowLight",
         "DirectionalShadowParams", "LevelChange", "EquipCommand", "PlasmaCutter", "Projectile", "CuttingShape",
         "DebugText", "ZoneWorld", "LogEntry",
         # its LevelChange names the DS1 chapter 2 map (ch02_med), which DS2 cannot load
         "UIEndOfLevelData"}
# chapter (root) classes the audio, item and level steps write themselves, under their own GUIDs
ROOT_OWNED = OWNED | {"SetAudioMix", "LuaAudioScript", "SetDspEffect", "PlayAudioStream", "MapMarker", "Map3dEntity",
                      "StreamScripter", "KeyItem", "ItemStoreList"}


# placed classes another tool may have written under a GUID of its own: one at the same spot counts as present
PLACED = {"Switch", "StandardDoor", "Mover", "KeyLock", "ScriptableProp", "DamageableProp", "DismemberableProp",
          "StandardContainer", "BreakableContainer", "Rotate", "KeyItem", "SaveKiosk", "UpgradeBench", "ShipStore"}


# DS2 classes no retail level places, written with the type word of their ClassDesc (the version argument;
# it equals the retail word for all 357 classes retail does place) and the components of the nearest placed
# class that shares their levels. ObjectiveEntry fields verified 30.11. against retail ObjectiveEntry texts.
UNPLACED = {
    "TriggerHurt": ("TriggerLOS", {}),                     # Entity/TriggerBase chain, kellion fire
    "FearEmitter": ("FearSegmentEmitter", {"FearSegmentComponent": "FearComponent"}),
    "MultiScreenVidMarker": ("VidScreen", {}),
    "PlayerSetHealth": ("PlayerFearReact", {}),            # PlayerSetBehavior chain, no components
    "LinearConstraint": ("PrismaticConstraint", {}),       # Constraint chain
    "UIEndOfLevelData": ("LevelChange", {}),               # LevelChange chain, only with --end-level
}


def end_of_level(e, spec):
    """UIEndOfLevelData with its LevelChange part aimed at the next converted level instead of the DS1 map.
    UIEndOfLevelSequence::Update always ends in LevelChange::Activate -> GameMainLoop::LoadMap(map, stream),
    so the record is only written when that level exists (spec: map,stream,checkpoint)."""
    if e.get("ds1_class") != "UIEndOfLevelData" or not spec:
        return e
    m, st, cp = (spec.split(",") + ["", "", ""])[:3]
    new = {"CMD_SetMap": m, "CMD_SetStream": st, "CMD_SetCheckpoint": cp}
    out = json.loads(json.dumps(e))
    for c in out["components"]:
        for f in c.get("fields", []):
            if f["cmd"] in new:
                f["value"] = new[f["cmd"]]
        c["fields"] = [f for f in c.get("fields", []) if not (f["cmd"] in new and not f["value"])]
    return out


def unplaced_types(retail_path, tables, out_path):
    """Retail type table plus the UNPLACED classes; returns the classes added."""
    rt = json.loads(Path(retail_path).read_text(encoding="utf-8"))
    cls = json.loads((Path(tables) / "ds2_class_attributes.json").read_text(encoding="utf-8"))
    added = []
    for name, (like, swap) in UNPLACED.items():
        tid = "%08X" % sw.sdbm(name)
        if tid in rt["type_words"] or name not in cls:
            continue
        rt["type_words"][tid] = cls[name]["args"][-1]
        sets = rt["component_sets"].get("%08X" % sw.sdbm(like)) or [["", 1]]
        comps = sets[0][0].split()
        for a, b in swap.items():
            comps = ["%08X" % sw.sdbm(b) if c == "%08X" % sw.sdbm(a) else c for c in comps]
        if any(c not in rt["type_words"] for c in comps):
            continue
        rt["component_sets"][tid] = [[" ".join(comps), 1]]
        added.append(name)
    Path(out_path).write_bytes(json.dumps(rt).encode("utf-8"))
    return added


def substitute(e, attrs):
    """DS1 classes DS2 lacks, written as the DS2 class that does the same, or None.
    ConditionalRelay in first-playthrough mode with an open gate passes its input to its output, which
    is DS2's MessageRelay (ch01: the plasma cutter spawn, melee off, casual animations)."""
    if e.get("ds1_class") != "ConditionalRelay":
        return None
    f = {x["cmd"]: x["value"] for c in e["components"] for x in c.get("fields", [])}
    if f.get("CMD_SetCondRelayMode") != "CONDRELAYTYPE_FIRSTPLAYTHROUGH" or int(f.get("CMD_SetCondRelayInitGateState", 0)) != 1:
        return None
    if not f.get("CMD_SetCondRelayInputMessage") or not f.get("CMD_SetCondRelayOutputMessage"):
        return None
    ids = attrs.get("MessageRelayBase", {})
    fields = [{"index": i, "cmd": cmd, "field_id": ids[cmd], "ds2_type": "message", "flags": 17, "value": v, "confidence": "derived"}
              for i, (cmd, v) in enumerate((("CMD_SetInputMessage", f["CMD_SetCondRelayInputMessage"]),
                                            ("CMD_SetOutputMessage", f["CMD_SetCondRelayOutputMessage"])))]
    out = dict(e, ds2_class="MessageRelay")
    out["components"] = [{"ds1_record": "ConditionalRelay", "ds1_hash": "", "ds2_level": "MessageRelayBase", "fields": fields,
                          "unmapped": []}] + [c for c in e["components"] if c.get("ds2_level") not in ("ConditionalRelay", None)]
    return out


def level_attrs(tables):
    out = {}
    cls = json.loads((Path(tables) / "ds2_class_attributes.json").read_text(encoding="utf-8"))
    for v in cls.values():
        for lv in v.get("levels", []):
            out.setdefault(lv["class"], {}).update({at["name"]: at["field_id"] for at in lv.get("attrs", [])})
    return out


def stream_asset_map(path):
    _, items = zs.read_assets(path)
    out = {}
    for it in items:
        if it["meta"]["type"] not in ASSET_TYPES:
            continue
        w = struct.unpack_from("<4I", bytes(it["shdr"]), 16)
        if w[0] == w[1] == w[2]:
            out.setdefault("%08X" % w[3], {"guid": "%08X-%08X-%08X-%08X" % w, "name": it["meta"]["name"]})
            # retail DS2 copies of DS1 models keep the DS1 id in word 0 (door_pubh01_pub: EF322648-...-38E39880)
            out.setdefault("%08X" % w[0], {"guid": "%08X-%08X-%08X-%08X" % w, "name": it["meta"]["name"]})
    return out


def excluded(paths):
    out = set()
    for p in paths:
        try:
            d = json.loads(Path(p).read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue

        def walk(o):
            if isinstance(o, dict):
                for k, v in o.items():
                    if k in ("remove_level_records", "replaces_level_records") and isinstance(v, list):
                        out.update(x for x in v if isinstance(x, str))
                    else:
                        walk(v)
            elif isinstance(o, list):
                for v in o:
                    walk(v)
        walk(d)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--translated", required=True)
    ap.add_argument("--retail-types", required=True)
    ap.add_argument("--tables", required=True)
    ap.add_argument("--zone-manifests", required=True, help="streaming zones folder (<zone>/manifest.json: stream, stream_guid)")
    ap.add_argument("--map", default="ds1_ch01")
    ap.add_argument("--offset", default="0,0,0")
    ap.add_argument("--exclude", nargs="*", default=[])
    ap.add_argument("--root-translated", help="translated chapter group (entities list) for the root stream")
    ap.add_argument("--root-guid", help="the root stream's GUID (level_info root_stream_guid)")
    ap.add_argument("--work", help="folder for intermediate files (default: system temp)")
    ap.add_argument("--end-level", default="", help="map,stream,checkpoint of the next converted level; writes "
                    "UIEndOfLevelData (chapter end screen, save, level change) aimed there")
    a = ap.parse_args()
    level = Path(a.level)
    files = [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str")) + sorted((level / "chars").glob("*.str"))
    have, keys = set(), set()
    placed = {}   # class type word -> [(guid, position)]
    for f in files:
        _, items = zs.read_assets(f)
        for it in items:
            if it["meta"]["type"] == "SimGroup":
                g = sw.read_group(it["payload"])
                tid = {im["image_id"]: g["types"][im["type"]][0] for im in g["images"]}
                for r in g["records"]:
                    have.add(r["guid"])
                    w = r["guid"].split("-")
                    keys.add((w[0], w[1], w[3]))
                    if r.get("matrix") and r["image_id"] in tid:
                        placed.setdefault(tid[r["image_id"]], []).append((r["guid"], r["matrix"][12:15]))
    offset = [float(x) for x in a.offset.split(",")]

    def same_spot(e):
        if e.get("ds2_class") not in PLACED or not e.get("transform"):
            return None
        pos = [e["transform"]["position"][k] + offset[k] for k in range(3)]
        for guid, q in placed.get(sw.sdbm(e["ds2_class"]), []):
            if sum((pos[k] - q[k]) ** 2 for k in range(3)) < 0.25:
                return guid
        return None
    skip = excluded(a.exclude)
    toc_path = level / (a.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes()) if a.cmd == "fix" else None
    total_missing = total_written = 0
    still = {}
    tmp = Path(tempfile.mkdtemp(prefix="late_logic_", dir=a.work))
    retail_types = tmp / "retail_types.json"
    print("unplaced DS2 classes written with their ClassDesc type word: %s"
          % ", ".join(unplaced_types(a.retail_types, a.tables, retail_types)))
    jobs = []
    for zf in sorted((level / a.map).glob("*.str")):
        tpath = Path(a.translated) / ("%s_translated.json" % zf.stem)
        if tpath.is_file():
            jobs.append((zf, tpath, OWNED, None))
    if a.root_translated and a.root_guid:
        jobs.append((level / (a.map + ".str"), Path(a.root_translated), ROOT_OWNED, a.root_guid))
    twins = {}
    attrs = level_attrs(a.tables)
    all_assets = {}
    for zf in sorted((level / a.map).glob("*.str")) + [level / (a.map + ".str")]:
        all_assets.update(stream_asset_map(zf))
    # models of records that load a character stream (corpses: CMD_SetModelStream) live in that stream
    char_assets = {}
    for cf in sorted((level / "chars").glob("*.str")):
        char_assets.update(stream_asset_map(cf))
    for k, v in char_assets.items():
        all_assets.setdefault(k, v)
    if a.end_level:
        jobs = [(zf, tp, owned - {"UIEndOfLevelData"}, rg) for zf, tp, owned, rg in jobs]
    for zf, tpath, owned, root_guid in jobs:
        tz = json.loads(tpath.read_text(encoding="utf-8"))
        tz["entities"] = [end_of_level(e, a.end_level) for e in tz["entities"]]
        miss = []
        for e in tz["entities"]:
            w = e["guid"].split("-")
            if e["guid"] in have or (w[0], w[1], w[3]) in keys or e["guid"] in skip or e.get("ds1_class") in owned:
                continue
            sub_e = substitute(e, attrs)
            if sub_e:
                print("%s: %s %s written as %s" % (zf.name, e["ds1_class"], e["guid"], sub_e["ds2_class"]))
                e = sub_e
            if not e.get("ds2_class"):
                continue
            twin = same_spot(e)
            if twin:
                twins[e["guid"]] = twin
                print("%s: %s %s left out, %s stands at the same spot (references follow it)" % (zf.name, e["ds2_class"], e["guid"], twin))
                continue
            miss.append(e)
        if not miss:
            continue
        total_missing += len(miss)
        sub = tmp / ("%s_translated.json" % zf.stem)
        sub.write_bytes(json.dumps({"zone": tz.get("zone", zf.stem), "entities": miss}).encode("utf-8"))
        amap = tmp / ("%s_asset_map.json" % zf.stem)
        # the root names effects and models the zones carry; a zone its own
        zmap = dict(char_assets, **stream_asset_map(zf))
        amap.write_bytes(json.dumps(all_assets if root_guid else zmap).encode("utf-8"))
        _, items = zs.read_assets(zf)
        sg = next(it for it in items if it["meta"]["type"] == "SimGroup")
        ident = sw.read_group(sg["payload"])["identity"]
        if root_guid:
            man = {"stream": a.map + "\\" + a.map, "stream_guid": root_guid}
        else:
            mpath = Path(a.zone_manifests) / zf.stem / "manifest.json"
            if not mpath.is_file():
                print("%s: no zone manifest, %d record(s) left out" % (zf.name, len(miss)))
                continue
            man = json.loads(mpath.read_text(encoding="utf-8"))
        if zs.stream_hash(zs.guid_words(man["stream_guid"])) != ident:
            print("%s: the zone manifest's stream GUID does not give the root identity; left out" % zf.name)
            continue
        ns = argparse.Namespace(replace_type=None,
            translated=str(sub), output=str(tmp / ("%s_logic.SimGroup" % zf.stem)),
            root_output=str(tmp / ("%s_root.SimGroup" % zf.stem)), manifest=str(tmp / ("%s_logic.json" % zf.stem)),
            tables=a.tables, retail_types=str(retail_types), stream=man["stream"], stream_guid=man["stream_guid"], offset=a.offset,
            keep_assetless=False, merge_root=str(zf), zone_manifest=None, asset_map=[str(amap)], props_report=None)
        try:
            sw.cmd_logic(ns)
        except (ValueError, SystemExit, KeyError) as exc:
            print("%s: logic writer failed: %s" % (zf.name, exc))
            still[zf.stem] = [{"reason": "writer failed: %s" % exc}]
            continue
        rep = json.loads(Path(ns.manifest).read_text(encoding="utf-8"))
        written = rep.get("written", [])
        total_written += len(written)
        still[zf.stem] = [{"guid": s.get("guid"), "class": s.get("class"), "reason": s.get("reason")} for s in rep.get("skipped", [])]
        print("%s: %d missing, %d written (%s), %d still skipped" % (zf.name, len(miss), len(written),
                                                                    ", ".join(sorted({w.get("class", "?") for w in written})),
                                                                    len(still[zf.stem])))
        if a.cmd != "fix" or not written:
            continue
        root = Path(ns.root_output).read_bytes()
        if struct.unpack_from("<I", root, 0x2C)[0] != ident and sw.read_group(root)["identity"] != ident:
            raise SystemExit("%s: merged root has another identity" % zf.name)
        data, content = gaps.rewrite_stream(zf, root)
        zs.validate_layout(data)
        zf.write_bytes(data)
        hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == zf.stem.lower()]
        if len(hits) != 1:
            raise SystemExit("%s: %d TOC entries" % (zf.name, len(hits)))
        hits[0]["size"] = content
    # references to a record left out for its twin point at the twin
    if a.cmd == "fix" and twins:
        gb = lambda s: b"".join(int(w, 16).to_bytes(4, "little") for w in s.split("-"))
        tw = {gb(k): gb(v) for k, v in twins.items()}
        for f in [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str")):
            _, items = zs.read_assets(f)
            sgs = [it for it in items if it["meta"]["type"] == "SimGroup"]
            if len(sgs) != 1:
                continue
            g = sw.read_group(sgs[0]["payload"])
            n = 0
            for x in g["rows"]:
                if x["flags"] == 12 and isinstance(x["value"], bytes) and x["value"] in tw:
                    x["value"] = tw[x["value"]]
                    n += 1
            if not n:
                continue
            data, content = gaps.rewrite_stream(f, sw.write_group(g))
            zs.validate_layout(data)
            f.write_bytes(data)
            hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == f.stem.lower()]
            if len(hits) == 1:
                hits[0]["size"] = content
            print("%s: %d reference(s) moved to twins" % (f.name, n))
    if a.cmd == "fix" and (total_written or twins):
        toc_path.write_bytes(toc.write())
    reasons = {}
    for z, lst in still.items():
        for s in lst:
            key = "%s: %s" % (s.get("class"), (s.get("reason") or "")[:80])
            reasons[key] = reasons.get(key, 0) + 1
    for k, v in sorted(reasons.items(), key=lambda kv: -kv[1])[:30]:
        print("   still skipped %3d  %s" % (v, k))
    print("DS1 logic records missing from the level: %d, written now: %d" % (total_missing, total_written if a.cmd == "fix" else 0))
    shutil.rmtree(tmp, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
