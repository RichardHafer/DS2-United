"""DS1 chapter lighting states and stream set messages for a built DS1 level in DS2.

  python -I tools/ds1_to_ds2_lightlogic.py build --level LEVEL_DIR --out OUT_DIR [--intensity-scale 1.0]
  python -I tools/ds1_to_ds2_lightlogic.py audit --level LEVEL_DIR

LEVEL_DIR holds <map>.str, <map>.toc and <map>/<zone>.str. Only the root stream and the TOC change;
OUT_DIR gets those two files (copy them over the level folder). Zone streams stay as they are.

DS1 keeps every light of a chapter in one chapter LightTOC and switches them per area with AnimateLight
(122 of them in retail ch01, 364 of 388 lights targeted): a TriggerAuto sends all_lights_off at start,
stream set and trigger messages (lt_workshop_on, lt_hangar_on, ...) switch on the area the player is in,
and one of seven area ambients (ws_ambient 0.02 ... mb_ambient 0.1, all at the same spot) is on at a time.
Without that the zone LightTOCs keep every loaded zone's lights on, which lights rooms through walls.

  - root LightTOC: the 388 retail ch01 lights (DS2 records, zone offset added, ambients in the DS2 ambient
    form with their DS1 intensity). Retail DS2 chapter roots carry a LightTOC too (ch09_mng 727 lights).
    Zone TOCs hold the same GUIDs; the loader only ref-counts a GUID that is already loaded, and the root
    loads before any zone. The level-wide ambient the light converter put in every zone TOC gets a root
    record with the same GUID, intensity 0 and flag 0x2000 (CreateLight skips AddLightToWorld), so it is off.
  - AnimateLight (122) and TriggerShadowLight (36) records in the root SimGroup. AnimateLight finds its
    lights by GUID when it acts (EARSLightSafePtr::Get 0x82502DC0 -> FindEARSLightByGuid).
  - StreamSet messages: DS1 property 0 is the activate message (sent by triggers, never listened to by
    others), property 1 is the complete message (never sent by others, listened to by the checkpoint
    MultiManagers such as mm_g_checkpoint_workshop). The level builder wrote property 1 as a second
    activate message, so no checkpoint chain ever ran (lights, VFX states, objectives). DS2 sends the
    complete message from StreamSet::StreamSetLoadingCompleted (0x824F0E60).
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
import ds1_to_ds2_light as L  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

E = Path("E:/DS1_Work/ds1_to_ds2")
CHAPTER_JSON = E / "entities/work/chapter/ch01_flt_chapter.json"
# retail ch01: the live ch01_flt.str also holds the user's own le_* rooms (2849 lights)
DS1_RETAIL_CH01 = Path("W:/SteamLibrary/steamapps/common/Dead Space/ch01_fit/ch01_flt.str")
RETAIL_LIGHTS = 388
OFFSET = (-67.0, -283.0, 51.0)
ROOT_TOC_PATH = "levels\\ds1_ch01\\ds1_ch01\\streams\\ds1_ch01.lights.toc"
START_DISABLED = 0x2000

# DS1 AnimateLight property index -> DS2 command. Values checked against all 127 DS1 records:
# 29..32 hold *_on names, 33..36 *_off, 37..40 *_off (fade), 41..44 *_on (fade), 45 fade_in_done (sent).
# 20 = 1 on 43 records (DS2 AnimateLightEnabled is always 1 when set), 28 = 1 on all (LightSwitchEnabled).
# Flicker floats: 21 like DS2 IntensityJitter, 24 period-like values (0.08, 0.02) like DS2 Frequency,
# 25 only where 26 (IntensityChange, aud_lua_global_lights_flicker) is set, so IntensityDeltaTest.
# 22/23 have one or two samples and no clear partner; they are left at the DS2 defaults.
ANIMATE_MAP = {i: "CMD_SetTargetLight" if i == 0 else "CMD_SetTargetLight%d" % (i + 1) for i in range(16)}
ANIMATE_MAP.update({
    16: "CMD_EnableAnimateLightMessage", 17: "CMD_DisableAnimateLightMessage",
    18: "CMD_EnableLightSwitchMessage", 19: "CMD_DisableLightSwitchMessage",
    20: "CMD_AnimateLightEnabled", 21: "CMD_IntensityJitter", 24: "CMD_Frequency",
    25: "CMD_IntensityDeltaTest", 26: "CMD_IntensityChange", 28: "CMD_LightSwitchEnabled",
    29: "CMD_LightOn", 30: "CMD_LightOn2", 31: "CMD_LightOn3", 32: "CMD_LightOn4",
    33: "CMD_LightOff", 34: "CMD_LightOff2", 35: "CMD_LightOff3", 36: "CMD_LightOff4",
    37: "CMD_FadeOut", 38: "CMD_FadeOut2", 39: "CMD_FadeOut3", 40: "CMD_FadeOut4",
    41: "CMD_FadeIn", 42: "CMD_FadeIn2", 43: "CMD_FadeIn3", 44: "CMD_FadeIn4",
    45: "CMD_FadeInDone", 46: "CMD_FadeOutDone", 47: "CMD_FadeInTime", 48: "CMD_FadeOutTime",
    49: "CMD_FadeInMax", 50: "CMD_FadeOutMax",
})
# DS1 TriggerShadowLight: string, guid, guid, int, guid, guid; index 4 names the DirectionalShadowParams
# entity. DirectionalShadowParams has no retail type word, so 4 and 5 stay out.
SHADOW_MAP = {0: "CMD_TriggerEvent", 1: "CMD_SetTargetLight", 2: "CMD_SetTargetLight2", 3: "CMD_SetTriggerFlags"}
SHADOW_FLAGS = {1: "Pop Light", 2: "Set Two Lights", 4: "Turn Shadow Blur On", 8: "Turn Shadow Blur Off"}


def load_json(p):
    return json.loads(Path(p).read_text(encoding="utf-8"))


def write_json(p, obj):
    Path(p).parent.mkdir(parents=True, exist_ok=True)
    Path(p).write_bytes(json.dumps(obj, indent=1).encode("utf-8"))


def refuse_game(p):
    if "steamapps" in str(Path(p).resolve()).lower():
        raise SystemExit("refusing to write into a game folder: %s" % p)


# ---------------------------------------------------------------- lights

def retail_lights():
    _, lights = L.ds1_chapter_lights(DS1_RETAIL_CH01)
    if len(lights) != RETAIL_LIGHTS:
        raise SystemExit("%s: %d lights, expected the retail %d" % (DS1_RETAIL_CH01, len(lights), RETAIL_LIGHTS))
    return lights


def root_light_toc(scale=1.0):
    recs, rows = [], []
    for rec in retail_lights():
        new = bytearray(L.translate(L.ds1_to_ds2(rec), OFFSET))
        info = L.light_info(bytes(new))
        if info["type"] == 2:
            # DS1 ambients are deferred-only (0x800B) with box parameters; DS2 ambients use 0xC00B and range 100
            struct.pack_into("<H", new, 0x56, L.AMBIENT_FLAGS)
            struct.pack_into("<4f", new, 0x6C, *L.DS2_AMBIENT_TAIL)
        elif scale != 1.0:
            struct.pack_into("<f", new, 0x64, info["intensity"] * scale)
        recs.append(bytes(new))
        rows.append(L.light_info(bytes(new)))
    off = bytearray(L.global_ambient(0.0))
    struct.pack_into("<H", off, 0x56, struct.unpack_from("<H", off, 0x56)[0] | START_DISABLED)
    recs.append(bytes(off))
    rows.append(dict(L.light_info(bytes(off)), note="zone TOC ambient, held off from the root"))
    guids = [r[:16] for r in recs]
    if len(set(guids)) != len(guids):
        raise SystemExit("duplicate light GUIDs")
    payload = L.write_toc(recs)
    _, back, boxes = L.read_toc(payload, L.DS2_SIZE)
    if back != recs or boxes:
        raise SystemExit("root LightTOC does not read back")
    return payload, rows


# ---------------------------------------------------------------- DS1 chapter records

def chapter_entities():
    return load_json(CHAPTER_JSON)["entities"]


def raw_values(e, record):
    out = {}
    for c in e["components"]:
        if c["ds1_record"] != record:
            continue
        for f in c["fields"] + c["unmapped"]:
            if "index" in f:
                out[f["index"]] = f["value"]
    return out


def cmd_info(names, cls):
    out = {}
    for lv in names.classes[cls]["levels"]:
        for a in lv["attrs"]:
            out[a["name"]] = a
    return out


def light_entities(names, light_guids, log):
    """AnimateLight and TriggerShadowLight as translated entities with the corrected index map."""
    out, skipped = [], collections.Counter()
    for e in chapter_entities():
        cls = e["ds1_class"]
        if cls not in ("AnimateLight", "TriggerShadowLight"):
            continue
        vals = raw_values(e, cls)
        targets = [v for k, v in vals.items() if isinstance(v, str) and len(v) == 35 and k in (
            range(16) if cls == "AnimateLight" else (1, 2))]
        if not targets:
            skipped[cls + ": no target light in DS1 either"] += 1
            continue
        if any(t not in light_guids for t in targets):
            skipped[cls + ": light outside retail ch01 (user's own rooms)"] += 1
            continue
        cmap = ANIMATE_MAP if cls == "AnimateLight" else SHADOW_MAP
        info = cmd_info(names, cls)
        fields = []
        for k, v in sorted(vals.items()):
            cmd = cmap.get(k)
            if cmd is None:
                skipped["%s index %d not mapped" % (cls, k)] += 1
                continue
            a = info[cmd]
            t = a["type"]
            if cls == "TriggerShadowLight" and cmd == "CMD_SetTriggerFlags":
                v = "|".join(n for b, n in sorted(SHADOW_FLAGS.items()) if int(v) & b)
                if not v:
                    continue
            if t == "guid":
                flags = 12
            elif t == "message":
                flags = 17
            elif t == "float":
                flags, v = 0, float(v)
            elif t == "bool":
                flags, v = 2, int(bool(v))
            elif t == "enum":
                flags = 1
            else:
                skipped["%s %s type %s" % (cls, cmd, t)] += 1
                continue
            fields.append({"index": k, "cmd": cmd, "field_id": a["field_id"], "ds2_type": t, "flags": flags,
                           "value": v, "confidence": "high"})
        out.append({"guid": e["guid"], "ds1_class": cls, "ds2_class": cls, "name": None, "transform": None,
                    "components": [{"ds1_record": cls, "ds2_level": cls, "fields": fields, "unmapped": []}]})
    log["light_records_skipped"] = dict(skipped)
    return out


def ds1_streamsets():
    sets = {}
    for e in chapter_entities():
        if e["ds1_class"] != "StreamSet":
            continue
        v = raw_values(e, "StreamSet")
        sets[e["guid"]] = {"activate": v.get(0) if isinstance(v.get(0), str) else None,
                           "complete": v.get(1) if isinstance(v.get(1), str) else None}
    return sets


# ---------------------------------------------------------------- SimGroup passes

def image_of(g, iid):
    return next(im for im in g["images"] if im["image_id"] == iid)


def fix_streamsets(g, names, log):
    """Move DS1 property 1 from ActivateMessage to CompleteMessage; add it to the property-0 records."""
    fid = {n: int(a["field_id"], 16) for n, a in cmd_info(names, "StreamSet").items()}
    act, comp = fid["CMD_SetActivateMessage"], fid["CMD_SetCompleteMessage"]
    sets = ds1_streamsets()
    by_act = {s["activate"]: k for k, s in sets.items() if s["activate"]}
    by_comp = {s["complete"]: k for k, s in sets.items() if s["complete"]}
    uses = collections.Counter(r["image_id"] for r in g["records"])
    stats, changes = collections.Counter(), []
    for r in g["records"]:
        if gaps.record_class(g, names, r) != "StreamSet":
            continue
        im = image_of(g, r["image_id"])
        rows = {g["rows"][j]["field_id"]: j for j in im["rows"]}
        if comp in rows:
            stats["already has a complete message"] += 1
            continue
        a = g["rows"][rows[act]]["value"] if act in rows else None
        if r["guid"] in sets:
            ds1, how = r["guid"], "ds1 guid"
        elif a in by_act:
            ds1, how = by_act[a], "activate = DS1 property 0"
        elif a in by_comp:
            ds1, how = by_comp[a], "activate = DS1 property 1"
        else:
            stats["no DS1 set found (no messages)"] += 1
            continue
        msg = sets[ds1]["complete"]
        if not msg:
            stats["DS1 set has no complete message"] += 1
            continue
        if uses[r["image_id"]] != 1:
            raise SystemExit("StreamSet %s shares its image" % r["guid"])
        if a == msg:
            # this record only existed to hold property 1; checkpoints still activate it by GUID
            g["rows"][rows[act]]["field_id"] = comp
            stats["activate turned into complete"] += 1
            changes.append({"set": r["guid"], "ds1": ds1, "how": how, "complete": msg, "activate_removed": a})
        else:
            j = len(g["rows"])
            g["rows"].append({"field_id": comp, "desc": 0xFFFF, "flags": 17, "vi": 0xFF, "value": msg})
            at = im["rows"].index(rows[act]) + 1 if act in rows else 0
            im["rows"].insert(at, j)
            stats["complete added"] += 1
            changes.append({"set": r["guid"], "ds1": ds1, "how": how, "complete": msg, "activate": a})
    log["streamsets"] = {"stats": dict(stats), "changes": changes}
    return sum(stats[k] for k in ("activate turned into complete", "complete added"))


# ---------------------------------------------------------------- build

def level_files(level):
    root, zones = gaps.level_streams(level)
    return root, zones, level / (root.stem + ".toc")


def cmd_build(args):
    level, out = Path(args.level), Path(args.out)
    refuse_game(out)
    names = gaps.Names()
    retail = load_json(gaps.RETAIL_TYPES)
    root, zones, toc_path = level_files(level)
    _, ritems = zs.read_assets(root)
    if zs.write_stream([sw_item(it) for it in ritems])[0] != root.read_bytes():
        raise SystemExit("root stream does not rewrite identically")
    if any(it["meta"]["type"] == "LightTOC" for it in ritems):
        raise SystemExit("root already holds a LightTOC (run on the level without this pass)")
    g, _ = gaps.stream_group(root)
    classes = collections.Counter(gaps.record_class(g, names, r) for r in g["records"])
    if classes["AnimateLight"] or classes["TriggerShadowLight"]:
        raise SystemExit("root already holds AnimateLight/TriggerShadowLight records")
    report = {"level": str(level), "intensity_scale": args.intensity_scale}

    # image ids must not meet retail ones or any in the level
    taken = set(zs.retail_image_ids())
    for f in zones + [root]:
        zg, _ = gaps.stream_group(f)
        taken.update(im["image_id"] for im in zg["images"])

    nsets = fix_streamsets(g, names, report)
    payload, light_rows = root_light_toc(args.intensity_scale)
    light_guids = {r["guid"] for r in light_rows}
    ents = light_entities(names, light_guids, report)
    specs, rep = sw.logic_entities({"zone": "ch01_flt", "entities": ents}, names.classes, dict(retail, image_ids=taken),
                                   OFFSET)
    if rep["skipped"] or rep["dropped_fields"]:
        report["logic_skipped"] = rep["skipped"]
        report["logic_dropped"] = rep["dropped_fields"]
    new = sw.read_group(sw.build_logic_group(g["identity"], specs, None))
    merged = sw.merge_groups(g, new)
    if sw.write_group(sw.read_group(merged)) != merged:
        raise SystemExit("root SimGroup does not read back")
    report["records_added"] = dict(collections.Counter(w["class"] for w in rep["written"]))
    report["streamset_records_changed"] = nsets
    report["lights"] = {"count": len(light_rows), "by_type": dict(collections.Counter(L.TYPE_NAMES.get(r["type"], r["type"])
                                                                                   for r in light_rows)),
                        "ambients": [(r["name"], r["intensity"]) for r in light_rows if r["type"] == 2]}

    # root stream: LightTOC right before the SimGroup, SimGroup payload swapped
    res = []
    for it in ritems:
        if it["meta"]["type"] == "SimGroup":
            res.append(zs_new(zs.shdr_body({"type": "LightTOC", "name": "LightTOC", "path": ROOT_TOC_PATH,
                                            "guid": "00000000-00000000-00000000-00000000", "size": len(payload)}),
                              payload, "LightTOC"))
            shdr = bytearray(it["shdr"])
            struct.pack_into("<I", shdr, 32, len(merged))
            res.append(zs_new(bytes(shdr), merged, "SimGroup"))
        else:
            res.append(sw_item(it))
    data, _ = zs.write_stream(res)
    zs.validate_layout(data)
    toc = zs.Toc.read(toc_path.read_bytes())
    stem = root.stem.lower()
    hits = [e for e in toc.entries if e["name"].lower() == stem + "\\" + stem]
    if len(hits) != 1:
        raise SystemExit("TOC: %d root entries" % len(hits))
    hits[0]["size"] = sum(r["size"] for r in res)
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    (out / root.name).write_bytes(data)
    (out / toc_path.name).write_bytes(toc.write())
    rep_v = zs.verify(out / root.name, out / toc_path.name, quiet=True)
    if rep_v["errors"]:
        raise SystemExit("verify: %s" % rep_v["errors"][:3])
    # zones must still match the new TOC (only the root entry changed)
    for f in zones:
        zr = zs.verify(f, out / toc_path.name, quiet=True)
        if zr["errors"]:
            raise SystemExit("zone %s against the new TOC: %s" % (f.name, zr["errors"][:2]))
    report["root_content"] = hits[0]["size"]
    report["files"] = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(out.iterdir())}
    write_json(out.parent / ("%s_lightlogic_report.json" % out.name), report)
    print("root: %d lights, %s, %d stream sets changed -> %s" % (
        len(light_rows), report["records_added"], nsets, out))
    return 0


def sw_item(it):
    return {"type": it["meta"]["type"], "shdr": it["shdr"].hex(), "raw": it["pieces"], "payload": b"",
            "size": it["meta"]["size"]}


def zs_new(shdr, payload, t):
    return {"type": t, "shdr": shdr.hex(), "payload": payload, "size": len(payload)}


# ---------------------------------------------------------------- audit

def cmd_audit(args):
    """Checks a level (optionally with this pass laid over it): lights, light logic and stream sets."""
    level = Path(args.level)
    names = gaps.Names()
    root, zones, toc_path = level_files(level)
    if args.overlay:
        root = Path(args.overlay) / root.name
    _, ritems = zs.read_assets(root)
    root_lights = {}
    for it in ritems:
        if it["meta"]["type"] == "LightTOC":
            for r in L.read_toc(it["payload"], L.DS2_SIZE)[1]:
                root_lights[L.light_info(r)["guid"]] = r
    g, _ = gaps.stream_group(root)
    errors, warnings = [], []
    zone_lights = collections.Counter()
    for f in zones:
        for meta, p in L.stream_resources(f, {"LightTOC"}):
            for r in L.read_toc(p, L.DS2_SIZE)[1]:
                gid = L.light_info(r)["guid"]
                zone_lights[gid] += 1
                if root_lights and gid not in root_lights:
                    warnings.append("%s: light %s not in the root TOC (stays on while the zone is loaded)" % (f.stem, gid))
    targets = collections.Counter()
    fid = {}
    for c in ("AnimateLight", "TriggerShadowLight", "StreamSet"):
        fid.update({int(a["field_id"], 16): n for n, a in cmd_info(names, c).items()})
    ims = {im["image_id"]: im for im in g["images"]}
    counts = collections.Counter()
    for r in g["records"]:
        c = gaps.record_class(g, names, r)
        counts[c] += 1
        rows = [g["rows"][j] for j in ims[r["image_id"]]["rows"]]
        if c in ("AnimateLight", "TriggerShadowLight"):
            for row in rows:
                if fid.get(row["field_id"], "").startswith("CMD_SetTargetLight"):
                    gtxt = "-".join("%08X" % x for x in struct.unpack("<4I", row["value"]))
                    targets[gtxt] += 1
                    if gtxt not in root_lights:
                        errors.append("%s %s targets %s, not in the root LightTOC" % (c, r["guid"], gtxt))
        if c == "StreamSet":
            have = {fid.get(row["field_id"]) for row in rows}
            if "CMD_SetCompleteMessage" in have:
                counts["StreamSet with complete message"] += 1
    rep = {"root_lights": len(root_lights), "zone_light_refs": sum(zone_lights.values()),
           "lights_targeted": len(targets), "records": dict((k, counts[k]) for k in (
               "AnimateLight", "TriggerShadowLight", "StreamSet", "StreamSet with complete message")),
           "errors": errors, "warnings": warnings[:50]}
    print(json.dumps({k: v for k, v in rep.items() if k not in ("warnings",)}, indent=1))
    for w in warnings[:20]:
        print("warn", w)
    if args.output:
        write_json(args.output, rep)
    return 1 if errors else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("build")
    p.add_argument("--level", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--intensity-scale", type=float, default=1.0,
                   help="scale for every non-ambient light (DS1 values at 1.0)")
    p = sub.add_parser("audit")
    p.add_argument("--level", required=True)
    p.add_argument("--overlay", help="folder with this pass's root stream")
    p.add_argument("-o", "--output")
    args = ap.parse_args()
    return {"build": cmd_build, "audit": cmd_audit}[args.cmd](args) or 0


if __name__ == "__main__":
    sys.exit(main())
