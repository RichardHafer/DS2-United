"""DS1 chapter in DS2: content gaps, a validator and a SimGroup-only patch pass for a built level.

  python -I tools/ds1_to_ds2_gaps.py census --level LEVEL_DIR -o GAPS.json
  python -I tools/ds1_to_ds2_gaps.py audit  --level LEVEL_DIR [-o AUDIT.json]
  python -I tools/ds1_to_ds2_gaps.py build  --level LEVEL_DIR --out OUT_DIR [--no-chapter]

LEVEL_DIR holds <map>.str, <map>.toc and <map>/<zone>.str (make_ds1_level.py output).
build rewrites only SimGroup payloads (every other chunk stays byte for byte, checked by an
unchanged rewrite first) and the TOC content sizes, so it can run again on any newer level build:
  - records whose component list misses components the class declares get empty ones (retail
    order; empty StreamVisAssociationComponent is a retail pattern),
  - StandardDoor fields with a proven DS1 index mapping are added (see PROVEN),
  - the pure-logic part of the DS1 chapter root group goes into the level root group.
"""
import argparse
import collections
import json
import shutil
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

E = Path("E:/DS1_Work/ds1_to_ds2")
ENT_OUT = E / "entities/out"
CHAPTER_JSON = E / "entities/work/chapter/ch01_flt_chapter.json"
TABLES = E / "entities/tables"
RETAIL_TYPES = E / "entities/simgroup/ds2_retail_types.json"
OFFSET = (-67.0, -283.0, 51.0)
ASSET_TYPES = ("MetaModel", "VFX", "RCB", "BNK", "SBK", "Mesh", "HKX")

# DS1 index rows the table marked low, promoted by evidence (value check against retail and names).
PROVEN = {
    ("StandardDoor", "CMD_DoorLoadingVFX"): "29/29 DS1 doors 7CC936CA door_unlocked_processing; 99/100 retail ch01_hos+ch08_ish "
                                            "doors carry the same effect in this field",
    ("StandardDoor", "CMD_DoorMovingVFX"): "29/29 DS1 doors F4474CD6 door_switchoff; 99/100 retail doors the same",
    ("StandardDoor", "CMD_DoorSetFilter"): "32/32 DS1 doors PLAYERS, same StandardDoorFilter enum as ClosingFilter",
    ("StandardDoor", "CMD_OpenPressedFront"): "values end in _pressed_front",
    ("StandardDoor", "CMD_OpenPressedBack"): "values end in _pressed_back",
    ("StandardDoor", "CMD_OpenStartFront"): "values end in _start_open_front / _open_front; 100/100 retail doors",
    ("StandardDoor", "CMD_OpenStartBack"): "values end in _start_open_back / _open_back; 100/100 retail doors",
    ("StandardDoor", "CMD_OpenFinishFront"): "values like mm_door_..._finish_opened",
    ("StandardDoor", "CMD_OpenFinishBack"): "values like graph_on_door_... (sent after opening)",
    ("StandardDoor", "CMD_CloseFinishMessage"): "sent message next to CloseStartMessage, same naming",
}
DOOR_ADD = {"CMD_DoorLoadingVFX", "CMD_DoorMovingVFX", "CMD_DoorSetFilter", "CMD_OpenPressedFront",
            "CMD_OpenPressedBack", "CMD_OpenStartFront", "CMD_OpenStartBack", "CMD_OpenFinishFront",
            "CMD_OpenFinishBack", "CMD_CloseFinishMessage", "CMD_CloseStartMessage", "CMD_OpenDoor",
            "CMD_ForcedOpenDoor", "CMD_CloseDoor", "CMD_ActivateElevatorMessage", "CMD_DoorOnEventOnly",
            "CMD_IsElevatorDoor", "CMD_StartUsingScriptingVFX", "CMD_StopUsingScriptingVFX",
            "CMD_DoorScriptingVFX", "CMD_DoorScriptingFarVFX", "CMD_LockDoor", "CMD_UnlockDoor",
            "CMD_DoorStartLocked"}

# Chapter root classes written into the level root: logic only, no asset needed.
ROOT_CLASSES = {"TriggerBox", "MultiManager", "VariableOperator", "VariableWatcher", "VariableSwitch",
                "OrEventGate", "AndEventGate", "ConditionalRelay", "MultiRemoveTarget", "TimerUtil",
                "FuncSpawn", "ScriptedSequence", "TriggerAuto", "Attacher", "MoverController",
                "PushCamera", "PopCamera", "RE4ChaseCameraInfo", "ChaseCameraUpdater",
                "HealthComponentTuningRelay", "MetaModelStateChanger"}
# a record of these classes without its target would act on nothing (or on a null entity)
REQUIRED_REFS = {"FuncSpawn": ("CMD_SetSpawnTarget",), "Attacher": ("CMD_SetParentEntity", "CMD_SetChildEntity"),
                 "MoverController": ("CMD_SetMover",), "MetaModelStateChanger": ("CMD_SetEntity",),
                 "ScriptedSequence": ("CMD_SetScriptedSequenceTarget",)}
CHAPTER_CLASS = {}
LEVEL_GUIDS = set()
# why the rest of the chapter group stays out
CHAPTER_LEFT_OUT = {
    "StreamSet": "rebuilt by make_ds1_level.py", "Checkpoint": "rebuilt by make_ds1_level.py",
    "AnimateLight": "lighting agent", "TriggerShadowLight": "lighting agent", "DirectionalShadowParams": "lighting agent",
    "SetAudioMix": "audio agent", "LuaAudioScript": "audio agent", "SetDspEffect": "audio agent",
    "PlayAudioStream": "audio agent", "VentMarker": "enemies build owns vents (merged cover markers)",
    "MapMarker": "no DS2 class", "Map3dEntity": "no DS2 class", "Player": "DS2 spawns its own Isaac",
    "ZoneWorld": "ds_2_global provides it", "Projectile": "weapon template", "PlasmaCutter": "kit comes from the plugin",
    "CuttingShape": "weapon template", "LevelChange": "would leave for a DS1 chapter name",
    "EquipCommand": "DS1 item GUIDs unproven in DS2; the plugin gives the kit",
    "StreamScripter": "targets DS1 ZoneRender GUIDs that the level does not use",
    "DebugText": "debug only", "883689D3": "unknown DS1 class",
}


def load_json(p):
    return json.loads(Path(p).read_text(encoding="utf-8"))


def write_json(p, obj):
    p = Path(p)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(json.dumps(obj, indent=1).encode("utf-8"))


def refuse_game(p):
    s = str(Path(p).resolve()).lower()
    if "steamapps" in s:
        raise SystemExit("refusing to write into a game folder: %s" % p)


class Names:
    def __init__(self):
        self.classes = load_json(TABLES / "ds2_class_attributes.json")
        self.cls, self.field, self.order = {}, {}, {}
        for c, d in self.classes.items():
            self.cls[sw.sdbm(c)] = c
            k = 0
            for lv in d["levels"]:
                for al in lv["aliases"]:
                    self.cls.setdefault(sw.sdbm(al), al)
                for a in lv["attrs"]:
                    self.field[int(a["field_id"], 16)] = a["name"]
                    self.order.setdefault(c, {})[int(a["field_id"], 16)] = k
                    k += 1

    def cname(self, tid):
        return self.cls.get(tid, "%08X" % tid)


def level_streams(level):
    level = Path(level)
    root = sorted(p for p in level.glob("*.str"))
    if len(root) != 1:
        raise SystemExit("%s: expected one root .str, found %d" % (level, len(root)))
    zones = sorted((level / root[0].stem).glob("*.str"))
    return root[0], zones


def stream_group(path):
    _, items = zs.read_assets(Path(path))
    sgs = [it for it in items if it["meta"]["type"] == "SimGroup"]
    if len(sgs) != 1:
        raise SystemExit("%s: %d SimGroups" % (path, len(sgs)))
    return sw.read_group(sgs[0]["payload"]), items


def stream_asset_map(items):
    out = {}
    for it in items:
        if it["meta"]["type"] not in ASSET_TYPES:
            continue
        w = struct.unpack_from("<4I", bytes(it["shdr"]), 16)
        if w[0] == w[1] == w[2]:
            g = "%08X-%08X-%08X-%08X" % w
            out.setdefault("%08X" % w[0], {"guid": g, "name": it["meta"]["name"], "type": it["meta"]["type"]})
            out.setdefault("%08X" % w[3], {"guid": g, "name": it["meta"]["name"], "type": it["meta"]["type"]})
    return out


TRANS = {}


def translations():
    ents = {}
    for p in sorted(ENT_OUT.glob("*__*.json")):
        d = load_json(p)
        for e in d["entities"]:
            ents[e["guid"]] = dict(e, _zone=d["zone"])
    return ents


def record_class(g, names, r):
    ims = {im["image_id"]: im for im in g["images"]}
    return names.cname(g["types"][ims[r["image_id"]]["type"]][0])


# ---------------------------------------------------------------- census

def cmd_census(args):
    names = Names()
    root, zones = level_streams(args.level)
    ours = {}
    for f in zones + [root]:
        g, _ = stream_group(f)
        for r in g["records"]:
            ours[r["guid"]] = (f.stem, record_class(g, names, r))
    rows = collections.defaultdict(lambda: collections.Counter())
    per_group = collections.defaultdict(lambda: collections.defaultdict(lambda: [0, 0]))
    sources = [(p, load_json(p)) for p in sorted(ENT_OUT.glob("*__*.json"))]
    if CHAPTER_JSON.exists():
        sources.append((CHAPTER_JSON, dict(load_json(CHAPTER_JSON), zone="ch01_flt (chapter root)")))
    for p, d in sources:
        for e in d["entities"]:
            c = e["ds1_class"]
            hit = e["guid"] in ours
            rows[c]["ds1"] += 1
            rows[c]["level"] += hit
            per_group[d["zone"]][c][0] += 1
            per_group[d["zone"]][c][1] += hit
    res = {"classes": {c: {"ds1": v["ds1"], "in_level": v["level"], "missing": v["ds1"] - v["level"]}
                       for c, v in sorted(rows.items(), key=lambda x: -(x[1]["ds1"] - x[1]["level"]))},
           "groups": {z: {c: {"ds1": a, "in_level": b} for c, (a, b) in sorted(cs.items()) if a != b}
                      for z, cs in per_group.items()},
           "level_classes": dict(collections.Counter(v[1] for v in ours.values()).most_common())}
    if args.output:
        write_json(args.output, res)
    for c, v in res["classes"].items():
        if v["missing"]:
            print("%-28s ds1 %5d  level %5d  missing %5d" % (c, v["ds1"], v["in_level"], v["missing"]))


# ---------------------------------------------------------------- audit (validator)

def audit_group(g, names, retail, assets, path, report):
    sets = retail["component_sets"]
    ims = {im["image_id"]: im for im in g["images"]}
    guids = collections.Counter(r["guid"] for r in g["records"])
    for k, n in guids.items():
        if n > 1:
            report["errors"].append("%s: GUID %s written %d times" % (path, k, n))
    for r in g["records"]:
        if r["image_id"] not in ims or any(c not in ims for c in r["components"]):
            report["errors"].append("%s %s: image reference outside the group" % (path, r["guid"]))
            continue
        tid = g["types"][ims[r["image_id"]]["type"]][0]
        cls = names.cname(tid)
        have = " ".join("%08X" % g["types"][ims[c]["type"]][0] for c in r["components"])
        variants = [v[0] for v in sets.get("%08X" % tid, [])]
        if variants and have not in variants:
            report["errors"].append("%s %s %s: components [%s] not a retail set (%s)" % (
                path, cls, r["guid"], have, " | ".join(variants)))
        if cls == "StandardDoor":
            fields = {names.field.get(g["rows"][j]["field_id"]): g["rows"][j] for j in ims[r["image_id"]]["rows"]}
            for cmd in ("CMD_DoorLockedNearVFX", "CMD_DoorLockedFarVFX", "CMD_DoorUnlockedNearVFX",
                        "CMD_DoorUnlockedFarVFX", "CMD_DoorLoadingVFX", "CMD_DoorMovingVFX", "CMD_SetModel",
                        "CMD_SetRCB", "CMD_SetBNK", "CMD_DoorScriptingVFX", "CMD_DoorScriptingFarVFX"):
                row = fields.get(cmd)
                if row is None:
                    if cmd in ("CMD_DoorLockedNearVFX", "CMD_DoorUnlockedNearVFX", "CMD_DoorLoadingVFX",
                               "CMD_DoorMovingVFX", "CMD_SetModel"):
                        report["warnings"].append("%s door %s: no %s" % (path, r["guid"], cmd))
                    continue
                gtxt = "-".join("%08X" % x for x in struct.unpack("<4I", row["value"])) if row["value"] else None
                if gtxt and gtxt not in assets:
                    report["errors"].append("%s door %s: %s %s not in this stream" % (path, r["guid"], cmd, gtxt))
            report["doors"] += 1
    report["records"] += len(g["records"])


AUDIO_ID_FIELDS = {"CMD_SetAudioScriptFile", "CMD_SetAudioScript", "CMD_SetAudioStream"}
# slasher, slasher_var1 and leaper assets: loaded with the DS2 character streams the stream sets list
EXTERNAL_ASSETS = {
    "3068B6C5-3068B6C5-3068B6C5-9727C4C3", "ACB61CC3-ACB61CC3-ACB61CC3-2F24BB5B", "CF24BACD-CF24BACD-CF24BACD-1EDA91DB",
    "1EB3AD2A-1EB3AD2A-1EB3AD2A-3B28A336", "F1999482-F1999482-F1999482-8F7A9E6E", "48047A29-48047A29-48047A29-FBABFF51",
    "17A8679F-17A8679F-17A8679F-8265B2B4", "1BA45DA9-1BA45DA9-1BA45DA9-51E6BF00", "9387F061-9387F061-9387F061-9B7CC9F2",
    "79A6B5F4-79A6B5F4-79A6B5F4-FE594B94", "1B6ED544-1B6ED544-1B6ED544-00EC6892", "9D940E57-9D940E57-9D940E57-3E4C4E49",
    "687D4064-687D4064-687D4064-70709D1F", "5CC0C1B3-5CC0C1B3-5CC0C1B3-674EB685", "AD34C0FE-AD34C0FE-AD34C0FE-847C41D3"}


def overlaid(level, overlay, f):
    if overlay:
        o = Path(overlay) / f.relative_to(level)
        if o.is_file():
            return o
    return f


def cmd_audit(args):
    names = Names()
    retail = load_json(RETAIL_TYPES)
    level = Path(args.level)
    root, zones = level_streams(level)
    report = {"errors": [], "warnings": [], "records": 0, "doors": 0, "streams": 0, "asset_refs": 0}
    rg, ritems = stream_group(overlaid(level, args.overlay, root))
    root_assets = {v["guid"] for v in stream_asset_map(ritems).values()}
    for f in zones + [root]:
        g, items = stream_group(overlaid(level, args.overlay, f))
        assets = {v["guid"] for v in stream_asset_map(items).values()}
        audit_group(g, names, retail, assets, f.stem, report)
        # asset-like GUID values (three equal words) must resolve in the stream or the always-loaded root
        for row in g["rows"]:
            if row["flags"] == 12 and row["value"]:
                w = struct.unpack("<4I", row["value"])
                if w[0] == w[1] == w[2] and w[0]:
                    report["asset_refs"] += 1
                    t = "-".join("%08X" % x for x in w)
                    fname = names.field.get(row["field_id"], "%08X" % row["field_id"])
                    if fname in AUDIO_ID_FIELDS:
                        continue        # bank lookup keys, not resources
                    if t in EXTERNAL_ASSETS:
                        report["external_refs"] = report.get("external_refs", 0) + 1
                        continue
                    if t not in assets and t not in root_assets:
                        report["warnings"].append("%s: asset %s %s not in the stream or root" % (
                            f.stem, names.field.get(row["field_id"], "%08X" % row["field_id"]), t))
        report["streams"] += 1
    if args.output:
        write_json(args.output, report)
    print("streams %d records %d doors %d errors %d warnings %d" % (
        report["streams"], report["records"], report["doors"], len(report["errors"]), len(report["warnings"])))
    for e in report["errors"][:40]:
        print("ERROR", e)
    for w in report["warnings"][:60]:
        print("warn ", w)
    return 1 if report["errors"] else 0


# ---------------------------------------------------------------- build passes

def type_index(g, t):
    t = tuple(t)
    for k, x in enumerate(g["types"]):
        if tuple(x) == t:
            return k
    g["types"].append(t)
    return len(g["types"]) - 1


def new_image_id(taken, seed):
    iid = zs.stream_hash(zs.guid_words(seed))
    while iid in taken or iid == 0:
        iid = (iid * 33 + 1) & 0xFFFFFFFF
    taken.add(iid)
    return iid


def fix_component_sets(g, names, retail, taken, log):
    """Give records the components their class declares (retail order) as empty images."""
    sets, words = retail["component_sets"], retail["type_words"]
    ims = {im["image_id"]: im for im in g["images"]}
    shared = {}
    fixed = 0
    for r in g["records"]:
        tid = g["types"][ims[r["image_id"]]["type"]][0]
        variants = [[int(x, 16) for x in v[0].split()] for v in sets.get("%08X" % tid, [])]
        have = [g["types"][ims[c]["type"]][0] for c in r["components"]]
        if not variants or have in variants:
            continue
        # the smallest retail set that contains the present components in order
        best = None
        for v in sorted(variants, key=len):
            it = iter(v)
            if all(any(h == x for x in it) for h in have):
                best = v
                break
        if best is None:
            log.append("%s %s: components do not fit any retail set, left alone" % (names.cname(tid), r["guid"]))
            continue
        comps, k = [], 0
        for t in best:
            if k < len(have) and have[k] == t:
                comps.append(r["components"][k])
                k += 1
                continue
            if t not in shared:
                tw = words.get("%08X" % t)
                if tw is None:
                    break
                iid = new_image_id(taken, "47415053-00000000-00000000-%08X" % t)   # "GAPS"
                shared[t] = iid
                g["images"].append({"image_id": iid, "type": type_index(g, (t, tw)), "rows": []})
                ims[iid] = g["images"][-1]
            comps.append(shared[t])
        if len(comps) != len(best):
            log.append("%s %s: no type word for a missing component" % (names.cname(tid), r["guid"]))
            continue
        log.append("%s %s: components %d -> %d (added %s)" % (
            names.cname(tid), r["guid"], len(have), len(best),
            ", ".join(names.cname(t) for t in best if t not in have)))
        r["components"] = comps
        fixed += 1
    return fixed


# fields retail never sets, typed like a sibling with the same enum descriptor (exe attribute setup)
ENUM_LIKE = {"CMD_DoorSetFilter": "CMD_SetClosingFilter"}   # both StandardDoorFilter, desc 020986B4


def field_row(names, retail, g, cmd, value, ds2_type):
    fid = sw.sdbm(cmd)
    like = sw.sdbm(ENUM_LIKE.get(cmd, cmd))
    fl = retail["field_flags"].get("%08X" % fid, retail["field_flags"].get("%08X" % like))
    if fl is None:
        fl = {"guid": 12, "message": 17, "bool": 7, "float": 0, "int": 2, "enum": 1, "string": 16,
              "hstring": 16}.get(ds2_type)
    desc = 0xFFFF
    if fl in (1, 5):
        enum = retail["field_enum"].get("%08X" % fid) or retail["field_enum"].get("%08X" % like)
        if not enum or not isinstance(value, str):
            return None
        t, w = enum.split(":")
        desc = type_index(g, (int(t, 16), int(w)))
    elif fl == 12:
        value = struct.pack("<4I", *zs.guid_words(value))
    elif fl == 0:
        value = struct.unpack("<I", struct.pack("<f", float(value)))[0]
    elif fl in (16, 17):
        if not isinstance(value, str):
            return None
    elif fl in (2, 7, 11):
        value = int(value) & 0xFFFFFFFF
    else:
        return None
    return {"field_id": fid, "desc": desc, "flags": fl, "vi": 0xFF, "value": value}


def patch_doors(g, names, retail, trans, amap, log):
    """Add proven DS1 door fields the first door writer left out."""
    ims = {im["image_id"]: im for im in g["images"]}
    users = collections.Counter(r["image_id"] for r in g["records"])
    order = names.order["StandardDoor"]
    added = 0
    for r in g["records"]:
        if record_class(g, names, r) != "StandardDoor":
            continue
        src = trans.get(r["guid"])
        if src is None:
            log.append("door %s: no DS1 translation" % r["guid"])
            continue
        im = ims[r["image_id"]]
        if users[r["image_id"]] != 1:
            log.append("door %s: own image shared, left alone" % r["guid"])
            continue
        present = {g["rows"][j]["field_id"] for j in im["rows"]}
        new = []
        for c in src["components"]:
            if c["ds2_level"] != "StandardDoor":
                continue
            for f in c["fields"]:
                cmd = f["cmd"]
                if cmd not in DOOR_ADD or sw.sdbm(cmd) in present:
                    continue
                if f["confidence"] == "low" and ("StandardDoor", cmd) not in PROVEN:
                    continue
                value = f["value"]
                if f["ds2_type"] == "guid":
                    a = amap.get(str(value).split("-")[0].upper())
                    if not a:
                        log.append("door %s: %s %s not in the stream, field left out" % (r["guid"], cmd, value))
                        continue
                    value = a["guid"]
                row = field_row(names, retail, g, cmd, value, f["ds2_type"])
                if row is None:
                    log.append("door %s: %s value %r does not fit" % (r["guid"], cmd, value))
                    continue
                new.append(row)
                present.add(row["field_id"])
        if not new:
            continue
        base = len(g["rows"])
        g["rows"].extend(new)
        rows = im["rows"] + list(range(base, base + len(new)))
        im["rows"] = sorted(rows, key=lambda j: order.get(g["rows"][j]["field_id"], 999))
        log.append("door %s: +%s" % (r["guid"], ", ".join(names.field[x["field_id"]][4:] for x in new)))
        added += len(new)
    return added


ZONE_EXTRA = {"kellWreck_z01": ["kellWreck_crew_se"], "liftA_z01": ["liftA_z01_zombie_se"],
              "tramstation_z01": ["tramStation_crew_se"]}
ZONE_CLASSES = {"PlaySound", "PlayAudioStream"}


def zone_audio(g, zone, names, retail, taken, amap, log):
    """Sound entities the first logic pass dropped for want of an audio id (audio agent's id maps)."""
    present = {r["guid"] for r in g["records"]}
    groups = {zone} | set(ZONE_EXTRA.get(zone, []))
    keep = [e for e in TRANS.values() if e["_zone"] in groups and e["ds1_class"] in ZONE_CLASSES
            and e["guid"] not in present]
    if not keep:
        return None, {}
    ents, rep = sw.logic_entities({"zone": zone, "entities": keep}, names.classes, dict(retail, image_ids=taken),
                                  OFFSET, asset_map=amap)
    info = {"written": len(ents), "skipped": [s["reason"] for s in rep["skipped"]],
            "assets_mapped": len(rep["assets_mapped"])}
    if not ents:
        return None, info
    log.append("audio: %d sound records" % len(ents))
    return sw.read_group(sw.build_logic_group(g["identity"], ents, None)), info


def chapter_logic(root_group, names, retail, taken, log):
    """Pure-logic records of the DS1 chapter root group, as a group with the root identity."""
    chap = load_json(CHAPTER_JSON)
    CHAPTER_CLASS.update({e["guid"]: e["ds1_class"] for e in chap["entities"]})
    present = {r["guid"] for r in root_group["records"]}
    keep, left = [], collections.Counter()
    for e in chap["entities"]:
        c = e["ds1_class"]
        if c in ROOT_CLASSES and e["guid"] not in present:
            keep.append(e)
        else:
            left[c] += 1
    classes = names.classes
    retail = dict(retail, image_ids=taken)
    ents, rep = sw.logic_entities({"zone": "ch01_flt", "entities": keep}, classes, retail, OFFSET)
    # records that act on another entity are only written when that entity exists in the level
    level_guids = set(present) | LEVEL_GUIDS
    known = {e["guid"] for e in ents} | level_guids
    unsafe = []
    for e in ents:
        need = REQUIRED_REFS.get(names.cname(e["type"][0]), ())
        for f in e["fields"]:
            if f["cmd"] in need and f["flags"] == 12 and f["value"] not in known:
                unsafe.append({"guid": e["guid"], "class": names.cname(e["type"][0]), "cmd": f["cmd"],
                               "target": f["value"], "target_ds1_class": CHAPTER_CLASS.get(f["value"], "?")})
                break
    drop = {u["guid"] for u in unsafe}
    ents = [e for e in ents if e["guid"] not in drop]
    data = sw.build_logic_group(root_group["identity"], ents, None)
    written = {e["guid"] for e in ents}
    known = written | level_guids
    dangling = collections.Counter()
    for e in ents:
        for im in [e] + e["components"]:
            for f in im["fields"]:
                if f["flags"] == 12 and f["value"] not in known:
                    dangling[f["cmd"]] += 1
    info = {"written": len(ents), "by_class": dict(collections.Counter(w["class"] for w in rep["written"])),
            "skipped": rep["skipped"], "dropped_fields": len(rep["dropped_fields"]),
            "dropped_by_reason": dict(collections.Counter(d["reason"] for d in rep["dropped_fields"]).most_common()),
            "left_out_classes": {k: [v, CHAPTER_LEFT_OUT.get(k, "not in ROOT_CLASSES")] for k, v in left.most_common()},
            "dangling_guid_fields": dict(dangling), "left_out_missing_target": unsafe}
    log.append("chapter: %d records written" % len(ents))
    return sw.read_group(data), info


def rewrite_stream(path, new_sg=None):
    """Stream rebuilt from its own chunk pieces (as level/swap_nav.py does); new_sg replaces the
    single SimGroup payload. Returns bytes, old and new content size."""
    _, items = zs.read_assets(path)
    res, n = [], 0
    for it in items:
        m = it["meta"]
        if new_sg is not None and m["type"] == "SimGroup":
            shdr = bytearray(it["shdr"])
            struct.pack_into("<I", shdr, 32, len(new_sg))
            res.append({"type": "SimGroup", "shdr": bytes(shdr).hex(), "payload": new_sg, "size": len(new_sg)})
            n += 1
        else:
            res.append({"type": m["type"], "shdr": it["shdr"].hex(), "raw": it["pieces"], "payload": b"",
                        "size": m["size"]})
    data, _ = zs.write_stream(res)
    if new_sg is not None and n != 1:
        raise SystemExit("%s: %d SimGroups swapped" % (path, n))
    return data, sum(r["size"] for r in res)


def swap_stream(path, new_sg):
    original = path.read_bytes()
    again, old_content = rewrite_stream(path)
    if again != original:
        raise SystemExit("%s does not rewrite identically; packer rules changed" % path)
    data, new_content = rewrite_stream(path, new_sg)
    zs.validate_layout(data)
    return data, old_content, new_content


def cmd_build(args):
    names = Names()
    retail = load_json(RETAIL_TYPES)
    level, out = Path(args.level), Path(args.out)
    refuse_game(out)
    root, zones = level_streams(level)
    taken = set(zs.retail_image_ids())
    groups = {}
    for f in zones + [root]:
        g, items = stream_group(f)
        groups[f] = (g, items)
        taken.update(im["image_id"] for im in g["images"])
        LEVEL_GUIDS.update(r["guid"] for r in g["records"])
    trans = translations()
    TRANS.update(trans)
    audio_maps = {}
    for p in sorted(Path(args.audio_maps).glob("*_audio_asset_map.json")) if args.audio_maps else []:
        audio_maps[p.name[:-len("_audio_asset_map.json")]] = {
            k.upper(): {"guid": v["guid"], "name": v["name"]} for k, v in load_json(p).items()}
    report = {"level": str(level), "streams": {}, "proven_door_fields": {"%s.%s" % k: v for k, v in PROVEN.items()}}
    new_payloads = {}
    for f in zones + [root]:
        g, items = groups[f]
        before = sw.write_group(g)
        log = []
        nfix = fix_component_sets(g, names, retail, taken, log)
        ndoor = patch_doors(g, names, retail, trans, stream_asset_map(items), log)
        info = {"component_fixes": nfix, "door_fields_added": ndoor, "log": log}
        if f != root and f.stem in audio_maps:
            amap = dict(stream_asset_map(items), **audio_maps[f.stem])
            ag, ainfo = zone_audio(g, f.stem, names, retail, taken, amap, log)
            info["audio"] = ainfo
            if ag is not None:
                g = sw.read_group(sw.merge_groups(g, ag))
        if f == root and not args.no_chapter:
            chap, cinfo = chapter_logic(g, names, retail, taken, log)
            merged = sw.merge_groups(g, chap)
            g = sw.read_group(merged)
            info["chapter"] = cinfo
        data = sw.write_group(g)
        if sw.write_group(sw.read_group(data)) != data:
            raise SystemExit("%s: patched group does not read back" % f)
        if data != before:
            new_payloads[f] = data
        report["streams"][f.stem] = info
        print("%-34s components +%d  door fields +%d%s%s" % (
            f.stem, nfix, ndoor, "  chapter +%d" % info["chapter"]["written"] if "chapter" in info else "",
            "  sounds +%d" % info["audio"].get("written", 0) if "audio" in info else ""))

    toc_path = level / (root.stem + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes())
    if out.exists():
        shutil.rmtree(out)
    changed = []
    for f, sg in new_payloads.items():
        data, old_c, new_c = swap_stream(f, sg)
        stem = f.stem.lower()
        hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == stem]
        if len(hits) != 1 or hits[0]["size"] != old_c or struct.unpack_from("<I", sg, 0x2C)[0] != hits[0]["key"]:
            raise SystemExit("%s: TOC entry, size or identity check failed" % f)
        hits[0]["size"] = new_c
        rel = f.relative_to(level)
        dst = out / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
        changed.append(str(rel).replace("\\", "/"))
        report["streams"][f.stem]["content"] = [old_c, new_c]
    (out / toc_path.name).write_bytes(toc.write())
    changed.append(toc_path.name)
    report["changed_files"] = changed
    write_json(out.parent / ("%s_build_report.json" % out.name), report)
    print("changed %d files -> %s" % (len(changed), out))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("census")
    p.add_argument("--level", required=True)
    p.add_argument("-o", "--output")
    p = sub.add_parser("audit")
    p.add_argument("--level", required=True)
    p.add_argument("--overlay", help="folder with patched files laid over LEVEL (build --out)")
    p.add_argument("-o", "--output")
    p = sub.add_parser("build")
    p.add_argument("--level", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--no-chapter", action="store_true", help="skip the chapter root logic")
    p.add_argument("--audio-maps", default=str(E / "audio/out_next/asset_maps"),
                   help="folder of <zone>_audio_asset_map.json (audio agent); empty to skip")
    args = ap.parse_args()
    return {"census": cmd_census, "audit": cmd_audit, "build": cmd_build}[args.cmd](args) or 0


if __name__ == "__main__":
    sys.exit(main())
