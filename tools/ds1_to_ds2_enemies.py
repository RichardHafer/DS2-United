#!/usr/bin/env python3
"""Plan DS2 replacements for every enemy spawn of a Dead Space (2008) chapter.

Input is a folder of DS1 SimGroup dumps made by tools/ds1_level_scene.py dump
(one JSON per zone, mini global or chapter archive).  The DS2 side comes from
the randomizer catalog (analysis/catalog): enemy_model_variants.tsv,
enemy_targets.tsv, npc_packages.tsv and entities.jsonl.

DS1 and DS2 author spawns the same way: a FuncSpawn names a template actor
(Zombie, Leaper, ...) in the same group by GUID, the actor's
DSNPCSpawningComponent says how it arrives (vent, animation, play dead) and
which chapter level VentMarker it uses.  DS1 property indices follow the DS2
command declaration order (tables from tools/ds1_to_ds2_entities.py).

  python -I tools/ds1_to_ds2_enemies.py --dumps E:/DS1_Work/ds1_to_ds2/enemies/dumps \
      --out E:/DS1_Work/ds1_to_ds2/enemies/ch01_spawns.json

Read only on game data; writes only the output JSON.
"""

from __future__ import annotations

import argparse
import collections
import csv
import json
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CATALOG = os.path.join(HERE, "..", "analysis", "catalog")

# DS1 index -> DS2 command, from E:/DS1_Work/ds1_to_ds2/entities/tables/ds1_index_tables.json
FUNCSPAWN_CMDS = [
    "CMD_SetTargetName", "CMD_SetSpawnTarget", "CMD_SetMaxSpawn", "CMD_SetSpawnDoneMessage",
    "CMD_SetGroup", "CMD_SetSpawnOptions", "CMD_SetSpawnBlockedMessage", "CMD_SetBlockOffset",
    "CMD_SetPopGroup", "CMD_SetPopThresh", "CMD_SetLocationEntity",
]
SPAWNING_CMDS = [
    "CMD_SetSpawningMode", "CMD_SetActivationFlags", "CMD_SetSpawningVent",
    "CMD_SetSpawningExitVentOnPositiveSide", "CMD_SetSpawningInactiveAnim", "CMD_SetSpawningActiveAnim",
    "CMD_SetSpawningAnimOptions", "CMD_SetSpawningDisableDismembermentZones",
    "CMD_SetSpawningExitOnDismembermentZones", "CMD_SetActivationMessage", "CMD_SetActivationSendMessage",
    "CMD_SetProximityActivationDistance", "CMD_SetSendExitPlayDeadMsg",
]
SPAWN_MODES = ["SPAWNMODE_NONE", "SPAWNMODE_VENT", "SPAWNMODE_ANIM", "SPAWNMODE_ZOMBIE_PLAYDEAD", "SPAWNMODE_INFECTED"]
ACTIVATION_FLAGS = [(1, "IMMEDIATE"), (2, "PAIN"), (4, "PROXIMITY"), (8, "VENTCOVER"), (16, "PLAYDEAD")]
FUNCSPAWN_OPTS = [(1, "NONE"), (2, "CHECK_BLOCKED"), (4, "CHECK_VISIBILITY"), (8, "RETRY"), (16, "DRAW"),
                  (32, "PERSIST"), (64, "NO_DEAD")]
VENT_TYPES = ["Floor", "Wall", "Ceiling", "VENT_TYPE_WALLWALKIN", "VENT_TYPE_CEILINGWALKIN"]

ENEMY_CLASSES = {
    "Zombie", "Leaper", "Lurker", "Pregnant", "Infector", "SwarmEnemy", "Exploder", "Brute", "Hunter",
    "Guardian", "GuardianPod", "Divider", "DividerCore", "Twitcher", "Flier", "Nest", "Kong",
}
NPC_CLASSES = {"NeutralNPC", "GenericNPC"}

# DS1 MetaModel id (name hash x4) -> DS1 asset, package and the DS2 model asset that replaces it.
# DS1 names from the char_str @archive.xml files (zombie.str, zombievar1.str, leaper.str).
DS1_MODELS = {
    "99A9EDC1": ("zombieb_ragdoll.meta.xml", "char_str/npc/zomB_cct/zombie.str", "zombieb.meta.xml",
                 "DS1 standard slasher; DS2 'slasher' package is the same zombieb rig"),
    "3925D0E1": ("zombievar1.meta.xml", "char_str/npc/zomB_cct/zombievar1.str", "zombievar1.meta.xml",
                 "same asset name in DS2 (slasher_var1)"),
    "ACB61CC3": ("leaperb.meta.xml", "char_str/npc/leap_cct/leaper.str", "leaperb.meta.xml",
                 "identical MetaModel name hash in both games"),
}
# Fallback per DS1 class when the model is not in the table above.
CLASS_FALLBACK = {
    "Zombie": "zombieb.meta.xml", "Leaper": "leaperb.meta.xml", "Lurker": "lurker.meta.xml",
    "Pregnant": "pregnant.meta.xml", "Infector": "infector.meta.xml", "SwarmEnemy": "swarm.meta.xml",
    "Exploder": "exploder.meta.xml", "Brute": "brute.meta.xml",
}
DS2_FAMILY = {
    "Zombie": "Zombie (slasher)", "Leaper": "Leaper", "Lurker": "Lurker", "Pregnant": "Pregnant",
    "Infector": "Infector", "SwarmEnemy": "Swarmer", "Exploder": "Exploder", "Brute": "Brute",
}

# Which DS1 retail zones each mini global or scripted stream serves (names and world positions).
GROUP_AREA = {
    "global_hangar": "hangar_z01..z04 (flight lounge side, Kellion landing bay)",
    "global_workshop": "workshop_z01 / liftA_z01",
    "global_halla": "hallA_z01 / hallB / hallC",
    "global_maintenance_bay": "mainBay_z01..z03 / lift_mainBay_z01",
    "global_tram_reapir": "tramRepair_z01..z02",
    "global_tram_tunnel": "tramTunnel_z01..z02 / tramCtrl",
    "liftA_z01_zombie_se": "liftA_z01 (scripted first slasher)",
    "kellWreck_crew_se": "kellWreck_z01..z02 (crew deaths scripted event)",
}


def flags_text(value, table, prefix):
    if value is None:
        return None
    names = [prefix + n for bit, n in table if value & bit]
    rest = value & ~sum(bit for bit, _ in table)
    if rest:
        names.append(hex(rest))
    return "|".join(names) or str(value)


def record(entity, cls):
    for r in entity.get("records", []):
        if r.get("class") == cls:
            return r
    return None


def props(rec):
    out = {}
    if not rec:
        return out
    for v in rec.get("values", []):
        if "string" in v:
            out[v["i"]] = v["string"]
        elif "id" in v:
            out[v["i"]] = v["id"]
        elif "matrix" in v:
            out[v["i"]] = v["matrix"]
        else:
            out[v["i"]] = v
    return out


def num(v, kind="int"):
    if isinstance(v, dict):
        return v.get(kind, v.get("int"))
    return v


def load_dumps(folder):
    groups = {}
    for name in sorted(os.listdir(folder)):
        if not name.endswith(".json"):
            continue
        with open(os.path.join(folder, name), encoding="utf-8") as f:
            try:
                d = json.load(f)
            except ValueError:
                continue
        if "entity_list" not in d:
            continue
        groups[name[:-5]] = d
    return groups


def index_groups(groups):
    by_guid = {}
    senders = collections.defaultdict(list)
    for gname, d in groups.items():
        for e in d["entity_list"]:
            by_guid.setdefault(e["guid"], (gname, e))
            for r in e.get("records", []):
                for v in r.get("values", []):
                    s = v.get("string")
                    if s:
                        senders[s].append((gname, e, r.get("class"), v["i"]))
    return by_guid, senders


def read_tsv(path):
    with open(path, encoding="utf-8", newline="") as f:
        return list(csv.DictReader(f, delimiter="\t"))


def load_ds2(catalog, scan_entities):
    streams = {}
    msm = os.path.join(catalog, "..", "model_stream_matches.json")
    if os.path.exists(msm):
        with open(msm, encoding="utf-8") as f:
            for g, hits in json.load(f).get("matches", {}).items():
                streams[g] = [h["archive"] for h in hits]
    variants = read_tsv(os.path.join(catalog, "enemy_model_variants.tsv"))
    packages = {r["package"]: r for r in read_tsv(os.path.join(catalog, "npc_packages.tsv"))}
    targets = read_tsv(os.path.join(catalog, "enemy_targets.tsv"))
    by_asset = {}
    for r in variants:
        by_asset.setdefault(r["model_assets"].lower(), r)
    actor_fields = collections.defaultdict(lambda: collections.defaultdict(collections.Counter))
    vents = {"models": collections.Counter(), "fields": collections.defaultdict(collections.Counter)}
    if scan_entities:
        wanted = {r["model_guid"] for r in by_asset.values()}
        path = os.path.join(catalog, "entities.jsonl")
        keep = ("CMD_SetModelStream", "CMD_SetRCB", "CMD_SetBNK", "CMD_SetDismembermentEntity",
                "CMD_SetNavRoutingSettings", "CMD_SetItemDropListGUID", "CMD_SetScriptName",
                "CMD_SetVentMovementSpeed")
        with open(path, encoding="utf-8") as f:
            for line in f:
                if '"class": "VentMarker"' in line:
                    collect_vent(json.loads(line), vents)
                    continue
                if "CMD_SetModel" not in line or "DSNPCSpawningComponent" not in line:
                    continue
                d = json.loads(line)
                if d["archive"].startswith("ds2dat10\\mp_"):
                    continue
                fields = {}
                for im in d["images"]:
                    for fld in im["fields"]:
                        n = fld.get("name")
                        if n:
                            fields.setdefault(n, fld.get("guid_candidate") or fld.get("string_candidate") or fld.get("value"))
                model = fields.get("CMD_SetModel")
                if model not in wanted:
                    continue
                for k in keep:
                    if k in fields:
                        actor_fields[model][k][str(fields[k])] += 1
    return by_asset, packages, targets, actor_fields, streams, vents


def collect_vent(d, vents):
    """Retail DS2 VentMarkers: cover model per vent type and the usual prop fields."""
    if "\\mp_" in d["archive"]:
        return
    for im in d["images"]:
        if im["class"] != "VentMarker":
            continue
        f = {x.get("name"): x.get("string_candidate") or x.get("guid_candidate") or x.get("value")
             for x in im["fields"] if x.get("name")}
        vt = f.get("CMD_SetVentType", "Floor")
        if f.get("CMD_SetModel"):
            vents["models"][(vt, f["CMD_SetModel"])] += 1
        for k in ("CMD_SetPropOptions", "CMD_SetInitialHealth", "CMD_SetDamageTypeFilter"):
            if k in f:
                vents["fields"][k][str(f[k])] += 1


def ds2_vent_cover(ds1_model_id, vent_type, vents):
    """Same MetaModel name hash in DS2 if any, else the most used DS2 cover for that vent type."""
    if not vents or not vents["models"]:
        return None
    same = [(n, m) for (vt, m), n in vents["models"].items() if ds1_model_id and m.startswith(ds1_model_id + "-")]
    if same:
        n, m = max(same)
        return {"model_guid": m, "match": "same name hash", "ds2_uses": n}
    typed = [(n, m) for (vt, m), n in vents["models"].items() if vt == vent_type]
    if typed:
        n, m = max(typed)
        return {"model_guid": m, "match": "most used DS2 %s cover (substitute)" % vent_type, "ds2_uses": n}
    return None


def pick_donor(targets, model_guid, mode, vent_type):
    """Retail DS2 actor with the same model and arrival, campaign first."""
    best = None
    for r in targets:
        if r["model_guid"] != model_guid or "\\mp_" in r["archive"]:
            continue
        score = 0
        if r["mode"] == mode or (mode == "SPAWNMODE_NONE" and r["mode"] == "default_NONE_descriptor"):
            score += 4
        if vent_type and vent_type.lower() in r["vent_type"].lower():
            score += 2
        if "ch01_hos" in r["archive"] or "ch02_ase" in r["archive"]:
            score += 1
        if "mini_globals" in r["archive"] or "mini-globals" in r["archive"]:
            score += 1
        if "_resource" in r["archive"] or "\\se_" in r["archive"]:
            score -= 2
        if best is None or score > best[0]:
            best = (score, r)
    if not best:
        return None
    r = best[1]
    return {"guid": r["guid"], "archive": r["archive"], "mode": r["mode"], "vent_type": r["vent_type"],
            "script_name": r["script_name"], "match_score": best[0]}


def ds2_model(ds1_model_id, ds1_class, by_asset, packages, actor_fields, targets, mode, vent_type):
    info = DS1_MODELS.get(ds1_model_id)
    ds2_asset = info[2] if info else CLASS_FALLBACK.get(ds1_class)
    v = by_asset.get((ds2_asset or "").lower())
    out = {
        "family": DS2_FAMILY.get(ds1_class, ds1_class),
        "class": ds1_class,
        "model_asset": ds2_asset,
        "model_guid": v["model_guid"] if v else None,
        "package": v["package_candidates"] if v else None,
        "reason": info[3] if info else "class fallback",
    }
    if v:
        pkg = packages.get(v["package_candidates"])
        out["character_stream"] = pkg["archive"] if pkg else None
        out["ds2_authored_contexts"] = v["contexts"]
        fields = actor_fields.get(v["model_guid"], {})
        for k, cnt in fields.items():
            out[k] = cnt.most_common(1)[0][0]
            if len(cnt) > 1:
                out[k + "_alternatives"] = len(cnt)
        donor = pick_donor(targets, v["model_guid"], mode, vent_type)
        if (donor and donor["match_score"] < 4 and ds1_class in CLASS_FALLBACK
                and CLASS_FALLBACK[ds1_class] != ds2_asset):
            base = by_asset.get(CLASS_FALLBACK[ds1_class].lower())
            alt = pick_donor(targets, base["model_guid"], mode, vent_type) if base else None
            if alt and alt["match_score"] >= 4:
                alt["swap_model_to"] = ds2_asset
                alt["note"] = ("no DS2 %s donor with this arrival; clone the base model donor and swap "
                               "CMD_SetModel/CMD_SetRCB/CMD_SetModelStream" % ds2_asset)
                donor = alt
        out["ds2_donor"] = donor
    return out


def identity_check(actor, ds2):
    """DS2 reuses DS1 GUIDs for shared assets; compare what the actor names."""
    out = {}
    ms = ds2.get("CMD_SetModelStream")
    if ms and actor.get("model_stream"):
        out["model_stream_same_guid"] = ms == actor["model_stream"]
    rcb = ds2.get("CMD_SetRCB")
    if rcb and actor.get("rcb"):
        out["rcb_same_name_hash"] = rcb.split("-")[0] == actor["rcb"].split("-")[0]
    if ds2.get("model_guid") and actor.get("model_id"):
        out["model_same_name_hash"] = ds2["model_guid"].split("-")[0] == actor["model_id"]
    idl = ds2.get("CMD_SetItemDropListGUID")
    if idl and actor.get("item_drop_list"):
        out["item_drop_list_same_guid"] = idl == actor["item_drop_list"]
    return out


def add_vent_plan(row, vents):
    v = row["template"]["spawning"].get("vent")
    if not v or not v.get("resolved"):
        return
    cover = v.get("cover") or {}
    row["ds2_vent"] = {
        "class": "VentMarker",
        "position": cover.get("position") or v.get("position"),
        "marker_position": v.get("position"),
        "rotation": v.get("rotation"),
        "CMD_SetVentType": v.get("vent_type"),
        "CMD_SetModel": ds2_vent_cover(cover.get("model_id"), v.get("vent_type"), vents),
        "CMD_SetPropOptions": "Persist",
        "notes": "DS2 VentMarker is the cover prop itself; DS1 marker + DamageableProp cover merge into one "
                 "entity. m_navFloorReference / m_connectionGroupArr come from the DS2 nav build.",
    }


def sdbm(text):
    h = 0
    for c in text.lower().encode():
        h = (c + (h << 6) + (h << 16) - h) & 0xFFFFFFFF
    return h


class BankIndex:
    """Animation clip ids are sdbm hashes of the lower case clip name; look for them in the char streams."""

    def __init__(self, ds1_root, ds2_root):
        self.roots = {"ds1": ds1_root, "ds2": ds2_root}
        self.cache = {}

    def data(self, game, rel):
        if not rel or not self.roots.get(game):
            return None
        key = (game, rel)
        if key not in self.cache:
            path = os.path.join(self.roots[game], rel.replace("\\", "/"))
            if game == "ds1":
                path = os.path.join(self.roots[game], "global_assets/ds_assets", rel)
            try:
                with open(path, "rb") as f:
                    self.cache[key] = f.read()
            except OSError:
                self.cache[key] = None
        return self.cache[key]

    def check(self, name, ds1_rel, ds2_rel):
        out = {}
        for game, rel in (("ds1", ds1_rel), ("ds2", ds2_rel)):
            b = self.data(game, rel)
            if b is not None:
                out[game + "_char_bank"] = struct.pack("<I", sdbm(name)) in b
        return out


def anim_plan(row, senders, banks):
    """Spawn animations: active anim plus the clips of the sequence the spawn-done message starts."""
    t = row["template"]
    names = []
    if t["spawning"].get("active_anim"):
        names.append(("spawning_active_anim", t["spawning"]["active_anim"]))
    msg = row.get("funcspawn", {}).get("spawn_done_message")
    if msg:
        for gname, e, cls, idx in senders.get(msg, []):
            if idx != 0 or cls not in ("ScriptedSequence", "MultiManager"):
                continue
            for st in e.get("strings", []):
                if st != msg and not st.startswith(("ss_", "mm_", "spawn_", "remove_", "activate_", "aud_",
                                                     "death_", "group", "var_", "player_")):
                    names.append(("sequence " + msg, st))
    out = []
    ds2_rel = row["ds2"].get("character_stream")
    for where, n in names:
        item = {"anim": n, "used_by": where}
        item.update(banks.check(n, t.get("ds1_package"), ds2_rel))
        if item.get("ds2_char_bank"):
            item["status"] = "in DS2 character bank"
        elif item.get("ds1_char_bank"):
            item["status"] = "DS1 only: substitute a DS2 clip or port the clip"
        else:
            item["status"] = "not in either character bank: scene or zone bank (check Animated[3] BNK)"
        out.append(item)
    return out


def describe_entity(gname, e):
    return {"group": gname, "guid": e["guid"], "class": e["class"], "name": e.get("name")}


def triggers_for(message, senders, skip_guid):
    out = []
    for gname, e, cls, idx in senders.get(message, []):
        if e["guid"] == skip_guid:
            continue
        item = describe_entity(gname, e)
        item["field"] = "%s[%d]" % (cls, idx)
        out.append(item)
    return out


def vent_info(guid, by_guid):
    if not guid:
        return None
    hit = by_guid.get(guid)
    if not hit:
        return {"guid": guid, "resolved": False}
    gname, e = hit
    p = props(record(e, "VentMarker"))
    vt = num(p.get(0)) or 0
    return {
        "guid": guid, "resolved": True, "group": gname, "class": e["class"],
        "position": e.get("transform", {}).get("position"),
        "rotation": e.get("transform", {}).get("rotation"),
        "vent_type": VENT_TYPES[vt] if 0 <= vt < len(VENT_TYPES) else vt,
        "cover_guid": p.get(1),
        "cover": cover_info(p.get(1), by_guid),
        "flag2": num(p.get(2)),
    }


def cover_info(guid, by_guid):
    """DS1 vent covers are separate DamageableProps; DS2 folds the cover into the VentMarker."""
    hit = by_guid.get(guid) if guid else None
    if not hit:
        return None
    gname, e = hit
    res = {x.split(" ", 1)[0]: x.split(":", 1)[1] for x in e.get("resources", []) or [] if ":" in x}
    ent = props(record(e, "Entity"))
    return {"group": gname, "guid": guid, "class": e["class"], "model": res.get("Entity[1]"),
            "model_id": (ent.get(1) or "").split("-")[0] or None, "rcb": res.get("Animated[2]"),
            "position": e.get("transform", {}).get("position")}


def actor_info(gname, e, by_guid):
    ent = props(record(e, "Entity"))
    anim = props(record(e, "Animated"))
    npc = props(record(e, "DeadSpaceNPC"))
    sp = props(record(e, "DSNPCSpawningComponent"))
    hp = props(record(e, "HealthComponent"))
    model = (ent.get(1) or "").split("-")[0] or None
    mode_i = num(sp.get(0)) or 0
    vent = vent_info(sp.get(2), by_guid)
    spawning = {
        "mode": SPAWN_MODES[mode_i] if 0 <= mode_i < len(SPAWN_MODES) else mode_i,
        "mode_explicit": 0 in sp,
        "activation_flags": flags_text(num(sp.get(1)), ACTIVATION_FLAGS, "SPAWNACTIVATIONFLAG_"),
        "vent": vent,
        "exit_vent_positive_side": num(sp.get(3)),
        "inactive_anim": sp.get(4),
        "active_anim": sp.get(5),
        "anim_options": num(sp.get(6)),
        "disable_dismember_zones": num(sp.get(7)),
        "exit_on_dismember_zones": num(sp.get(8)),
        "activation_message": sp.get(9),
        "activation_send_message": sp.get(10),
        "proximity_distance": num(sp.get(11), "float"),
    }
    spawning = {k: v for k, v in spawning.items() if v is not None}
    t = e.get("transform", {})
    return {
        "guid": e["guid"], "group": gname, "class": e["class"],
        "script_group": ent.get(2),
        "type_name": next((s for s in e.get("strings", []) if s in ("slasher", "leaper", "lurker", "pregnant",
                                                                      "infector", "swarmer", "exploder")), None),
        "model_id": model,
        "model_ds1": DS1_MODELS.get(model, (None,))[0],
        "ds1_package": DS1_MODELS.get(model, (None, None))[1],
        "rcb": anim.get(2), "bnk": anim.get(3), "model_stream": anim.get(4),
        "item_drop_list": npc.get(0),
        "health": num(hp.get(0), "float"),
        "position": t.get("position"), "rotation": t.get("rotation"),
        "spawning": spawning,
    }


def build(groups, ds2, banks):
    by_asset, packages, targets, actor_fields, streams, vents = ds2
    by_guid, senders = index_groups(groups)
    spawned = set()
    rows = []
    for gname, d in groups.items():
        for e in d["entity_list"]:
            if e["class"] != "FuncSpawn":
                continue
            p = props(record(e, "FuncSpawn"))
            tguid = p.get(1)
            hit = by_guid.get(tguid) if tguid else None
            tcls = hit[1]["class"] if hit else None
            if tcls not in ENEMY_CLASSES:
                continue
            spawned.add(tguid)
            actor = actor_info(hit[0], hit[1], by_guid)
            sp = actor["spawning"]
            vent_type = (sp.get("vent") or {}).get("vent_type")
            opts = num(p.get(5))
            target_name = p.get(0)
            row = {
                "kind": "funcspawn",
                "group": gname,
                "area": GROUP_AREA.get(gname, gname),
                "ds1_file": d.get("file"),
                "funcspawn": {
                    "guid": e["guid"],
                    "position": e.get("transform", {}).get("position"),
                    "rotation": e.get("transform", {}).get("rotation"),
                    "target_name": target_name,
                    "max_spawn": num(p.get(2)),
                    "spawn_done_message": p.get(3),
                    "group": p.get(4),
                    "options": flags_text(opts, FUNCSPAWN_OPTS, "FUNCSPAWN_OPT_"),
                    "spawn_blocked_message": p.get(6),
                    "pop_group": p.get(8),
                    "pop_thresh": num(p.get(9)),
                    "location_entity": p.get(10),
                },
                "trigger_senders": triggers_for(target_name, senders, e["guid"]) if target_name else [],
                "template": actor,
                "ds2": ds2_model(actor["model_id"], tcls, by_asset, packages, actor_fields, targets,
                                 sp.get("mode"), vent_type),
            }
            row["funcspawn"] = {k: v for k, v in row["funcspawn"].items() if v is not None}
            row["identity"] = identity_check(actor, row["ds2"])
            row["identity"]["ds1_model_stream_in_ds2"] = streams.get(actor.get("model_stream"))
            add_vent_plan(row, vents)
            row["animations"] = anim_plan(row, senders, banks)
            if p.get(3):
                row["spawn_done_listeners"] = triggers_for(p.get(3), senders, e["guid"])
            rows.append(row)
    # Enemies placed without a spawner
    for gname, d in groups.items():
        for e in d["entity_list"]:
            if e["class"] in ENEMY_CLASSES and e["guid"] not in spawned:
                actor = actor_info(gname, e, by_guid)
                sp = actor["spawning"]
                rows.append({
                    "kind": "placed",
                    "group": gname,
                    "area": GROUP_AREA.get(gname, gname),
                    "ds1_file": d.get("file"),
                    "template": actor,
                    "activation_senders": triggers_for(sp.get("activation_message"), senders, e["guid"])
                    if sp.get("activation_message") else [],
                    "ds2": ds2_model(actor["model_id"], e["class"], by_asset, packages, actor_fields, targets,
                                     sp.get("mode"), (sp.get("vent") or {}).get("vent_type")),
                })
    return rows


def summarize(rows, groups):
    per_group = collections.defaultdict(lambda: {"spawns": 0, "classes": collections.Counter(),
                                                 "modes": collections.Counter(), "ds2_streams": set(),
                                                 "unresolved_vents": 0, "untriggered": 0})
    for r in rows:
        g = per_group[r["group"]]
        g["spawns"] += 1
        g["classes"][r["template"]["class"] + "/" + str(r["template"]["model_ds1"])] += 1
        g["modes"][r["template"]["spawning"].get("mode")] += 1
        if r["ds2"].get("character_stream"):
            g["ds2_streams"].add(r["ds2"]["character_stream"])
        v = r["template"]["spawning"].get("vent")
        if v and not v.get("resolved"):
            g["unresolved_vents"] += 1
        if r["kind"] == "funcspawn" and not r["trigger_senders"]:
            g["untriggered"] += 1
    out = {}
    for k, g in sorted(per_group.items()):
        out[k] = {"area": GROUP_AREA.get(k, k), "spawns": g["spawns"], "classes": dict(g["classes"]),
                  "modes": dict(g["modes"]), "ds2_streams": sorted(g["ds2_streams"]),
                  "unresolved_vents": g["unresolved_vents"], "funcspawns_without_sender": g["untriggered"]}
    npc = collections.Counter(e["class"] for d in groups.values() for e in d["entity_list"] if e["class"] in NPC_CLASSES)
    return out, dict(npc)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dumps", required=True, help="folder of ds1_level_scene.py dump JSON files")
    ap.add_argument("--catalog", default=CATALOG)
    ap.add_argument("--out", required=True)
    ap.add_argument("--no-entities", action="store_true", help="skip the entities.jsonl scan (faster)")
    ap.add_argument("--ds1-root", default="W:/SteamLibrary/steamapps/common/Dead Space/global_assets",
                    help="DS1 global_assets folder (read only, for the clip check)")
    ap.add_argument("--ds2-root", default="D:/SteamLibrary/steamapps/common/Dead Space 2/work",
                    help="extracted DS2 archives (read only, for the clip check)")
    a = ap.parse_args()
    groups = load_dumps(a.dumps)
    ds2 = load_ds2(a.catalog, not a.no_entities)
    rows = build(groups, ds2, BankIndex(a.ds1_root, a.ds2_root))
    per_group, npcs = summarize(rows, groups)
    streams = sorted({r["ds2"].get("character_stream") for r in rows if r["ds2"].get("character_stream")})
    doc = {
        "about": "DS1 chapter enemy spawns and their planned DS2 replacements; generated by "
                 "DeadSpace2Randomizer/tools/ds1_to_ds2_enemies.py",
        "groups_scanned": sorted(groups),
        "counts": {"rows": len(rows), "funcspawn": sum(r["kind"] == "funcspawn" for r in rows),
                   "placed": sum(r["kind"] == "placed" for r in rows),
                   "by_class": dict(collections.Counter(r["template"]["class"] for r in rows)),
                   "non_enemy_npcs": npcs},
        "ds2_character_streams": streams,
        "per_group": per_group,
        "field_maps": {"FuncSpawn": FUNCSPAWN_CMDS, "DSNPCSpawningComponent": SPAWNING_CMDS,
                       "VentMarker": ["CMD_SetVentType", "cover prop GUID (DS2 has no field, see report)",
                                      "CMD_SetCoverIsAnimated (low confidence)"]},
        "ds2_vent_defaults": {k: c.most_common(3) for k, c in ds2[5]["fields"].items()},
        "spawns": rows,
    }
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(doc, f, indent=1)
        f.write("\n")
    print("rows %d (funcspawn %d, placed %d) -> %s" % (len(rows), doc["counts"]["funcspawn"],
                                                     doc["counts"]["placed"], a.out))
    for k, g in per_group.items():
        print("  %-34s %3d %s %s" % (k, g["spawns"], g["classes"], g["modes"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
