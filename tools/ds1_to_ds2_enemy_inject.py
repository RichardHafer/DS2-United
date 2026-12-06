#!/usr/bin/env python3
"""Put DS1 enemy spawns into a converted zone's root SimGroup by cloning retail DS2 records.

Each spawn is a FuncSpawn, its template actor and, for vent arrivals, a VentMarker. All three are
copies of retail DS2 records (same type words, components and field rows) with a new GUID, the DS1
transform plus the chapter offset and a few fields replaced. The spawn plan comes from
ds1_to_ds2_enemies.py (ch01_spawns.json), DS1 transforms from the ds1_level_scene.py dumps.

  python -I tools/ds1_to_ds2_enemy_inject.py --plan ch01_spawns.json --dumps DUMPS \
      --zone-str out_v9/randomizer/ds1_ch01/workshop_z01.str --group global_workshop \
      --offset -67,-283,51 -o workshop_z01_enemies.SimGroup --report report.json

The output is the zone's root group with the new records appended (feed it to ds2_swap_simgroup.py).
Read only on game data.
"""
import argparse
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds2_build_zone_stream as zs  # noqa: E402
from ds2_simgroup_write import read_group, write_group, merge_groups, compose_matrix  # noqa: E402

DS2_WORK = Path("D:/SteamLibrary/steamapps/common/Dead Space 2/work")

# Retail donors (see the enemies report): archive below DS2_WORK, record GUID
DONORS = {
    "zombie_vent_wall": ("ds2dat7/ch02_ase/ch02_ase/shared/design/npcs_mini_globals/area_to_church/npcs_infrastructure.str",
                         "37CA9939-645F13AD-43524F57-39353148"),
    "zombie_none": ("ds2dat8/ch03_chr/ch03_chr/shared/design/mini_globals/npcs_crypt_basement/npcs_crypt_basement.str",
                    "58CA4845-61FA1448-5A54414B-39383230"),
    "funcspawn": ("ds2dat0/ch01_hos/ch01_hos.str", "35CAAF64-C056CBF1-44455257-38343145"),
    # wall vent without cover model and without nav references (elevator ride vents work that way)
    "vent_wall": ("ds2dat9/ch09_mng/ch09_mng/shared/design/mini_globals/elevator_ride/elevator_ride_folderstream.str",
                  "49CA8FD4-8EB762BB-4B544E45-4B53574F"),
    "multimanager": ("ds2dat7/ch01_hos/ch01_hos/hospital_entrance/upper_lobby_z02/upper_lobby_z02.str",
                     "58CB4A61-A0E9CD0B-474E4944-30323230"),
}
# Region visibility hashes of the donor level mean nothing here. The component itself must stay:
# the game builds every component the class declares and indexes the instance list by that count,
# so a shorter list reads past its end (crash at 0x00818FD2 when a VentMarker is re-created on restart).
# With no Set fields InitStatus leaves visibility alone.
CLEAR_COMPONENTS = {"StreamVisAssociationComponent"}
DROP_FIELDS = {"m_navFloorReference", "m_navWallReference1", "m_navWallReference2", "m_connectionGroupArr"}


def sdbm(text):
    h = 0
    for c in text.lower().encode("latin-1"):
        h = (c + (h << 6) + (h << 16) - h) & 0xFFFFFFFF
    return h


def guid_bytes(text):
    return struct.pack("<4I", *zs.guid_words(text))


def load_donor(key, cache={}):
    rel, guid = DONORS[key]
    path = DS2_WORK / rel
    if path not in cache:
        _, items = zs.read_assets(str(path))
        cache[path] = [read_group(it["payload"]) for it in items if it["meta"]["type"] == "SimGroup"]
    for g in cache[path]:
        for r in g["records"]:
            if r["guid"] == guid:
                return g, r
    raise SystemExit("donor %s not found in %s" % (guid, path))


class Cloner:
    def __init__(self, identity, taken):
        self.identity = identity
        self.taken = taken
        self.groups = []
        self.log = []

    def image_id(self, guid, k):
        iid = zs.stream_hash(zs.guid_words(guid) + [0x454E454D + k])  # "ENEM"
        while iid in self.taken:
            iid = (iid * 33 + 1) & 0xFFFFFFFF
        self.taken.add(iid)
        return iid

    def clone(self, key, guid, matrix, set_fields=None, drop_fields=()):
        """Copy a donor record. set_fields: {cmd: value}; text, GUID text or int, replacing or adding."""
        g, rec = load_donor(key)
        clear_types = {sdbm(n) for n in CLEAR_COMPONENTS}
        drop_ids = {sdbm(n) for n in DROP_FIELDS | set(drop_fields)}
        set_fields = {sdbm(k): (k, v) for k, v in (set_fields or {}).items()}
        by_id = {im["image_id"]: im for im in g["images"]}
        own = by_id[rec["image_id"]]
        comps = [by_id[c] for c in rec["components"]]
        types, rows, images = [], [], []
        tmap = {}

        def tix(k):
            if k not in tmap:
                tmap[k] = len(types)
                types.append(tuple(g["types"][k]))
            return tmap[k]

        done = set()
        for n, im in enumerate([own] + comps):
            ids = []
            cleared = n > 0 and g["types"][im["type"]][0] in clear_types
            for j in ([] if cleared else im["rows"]):
                row = dict(g["rows"][j])
                fid = row["field_id"]
                if fid in drop_ids:
                    self.log.append("%s %s: dropped field %08X" % (key, guid, fid))
                    continue
                if n == 0 and fid in set_fields:
                    name, value = set_fields[fid]
                    row["value"] = guid_bytes(value) if row["flags"] == 12 else value
                    done.add(fid)
                if row["desc"] != 0xFFFF:
                    row["desc"] = tix(row["desc"])
                ids.append(len(rows))
                rows.append(row)
            images.append({"image_id": self.image_id(guid, n), "type": tix(im["type"]), "rows": ids})
        missing = [set_fields[f][0] for f in set_fields if f not in done]
        if missing:
            # fields the donor's own image lacks: copy kind from a donor row of the same command if any
            raise SystemExit("%s: donor has no row for %s" % (key, ", ".join(missing)))
        record = {"guid": guid, "image_id": images[0]["image_id"], "spawn_flags": rec["spawn_flags"],
                  "components": [im["image_id"] for im in images[1:]], "matrix": matrix, "matrix_raw": None,
                  "extra": rec["extra"]}
        self.groups.append({"identity": self.identity, "word30": 1, "types": types, "rows": rows,
                            "images": images, "records": [record]})
        return record

    def set_component_field(self, guid, comp_type, cmd, value):
        grp = next(gr for gr in self.groups if gr["records"][0]["guid"] == guid)
        t = sdbm(comp_type)
        fid = sdbm(cmd)
        for im in grp["images"][1:]:
            if grp["types"][im["type"]][0] == t:
                for j in im["rows"]:
                    if grp["rows"][j]["field_id"] == fid:
                        row = grp["rows"][j]
                        row["value"] = guid_bytes(value) if row["flags"] == 12 else value
                        return True
        raise SystemExit("%s: no %s.%s row" % (guid, comp_type, cmd))


def new_guid(ds1_guid, salt):
    w = zs.guid_words(ds1_guid)
    # keep the DS1 words, mark the copy in word 2 so it never equals a DS1 or retail GUID
    return "%08X-%08X-%08X-%08X" % (w[0], w[1], (w[2] ^ 0x44533200 ^ salt) & 0xFFFFFFFF, w[3])


def ds1_transforms(dumps):
    out = {}
    for p in Path(dumps).glob("*.json"):
        try:
            d = json.loads(p.read_text(encoding="utf-8"))
        except ValueError:
            continue
        for e in d.get("entity_list", []):
            if "transform" in e:
                out[e["guid"]] = e["transform"]
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--plan", required=True)
    ap.add_argument("--dumps", required=True)
    ap.add_argument("--zone-str", required=True)
    ap.add_argument("--group", required=True, help="DS1 group whose spawns go in, e.g. global_workshop")
    ap.add_argument("--offset", default="0,0,0")
    ap.add_argument("--test-relay", help="message;target:delay,target:delay  extra MultiManager for testing")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--report", required=True)
    a = ap.parse_args()
    offset = [float(x) for x in a.offset.split(",")]
    plan = json.loads(Path(a.plan).read_text(encoding="utf-8"))
    xf = ds1_transforms(a.dumps)
    _, items = zs.read_assets(a.zone_str)
    roots = [it for it in items if it["meta"]["type"] == "SimGroup"]
    if len(roots) != 1:
        raise SystemExit("expected one SimGroup in %s" % a.zone_str)
    root = read_group(roots[0]["payload"])
    taken = zs.retail_image_ids() | {im["image_id"] for im in root["images"]}
    have = {r["guid"] for r in root["records"]}
    cl = Cloner(root["identity"], taken)
    report = {"zone": a.zone_str, "offset": offset, "spawns": [], "notes": []}

    for row in plan["spawns"]:
        if row["group"] != a.group or row["template"]["class"] != "Zombie":
            continue
        fs, t = row["funcspawn"], row["template"]
        sp = t["spawning"]
        mode = sp.get("mode")
        item = {"message": fs["target_name"], "ds1_funcspawn": fs["guid"], "ds1_template": t["guid"], "mode": mode,
                "ds1_senders": row["trigger_senders"]}
        tguid = new_guid(t["guid"], 1)
        fguid = new_guid(fs["guid"], 2)
        if mode == "SPAWNMODE_VENT":
            v = sp["vent"]
            if v.get("vent_type") != "Wall":
                raise SystemExit("only wall vents have a donor here: %s" % v.get("vent_type"))
            vguid = new_guid(v["guid"], 3)
            vt = dict(xf[v["guid"]])
            cover = v.get("cover") or {}
            if cover.get("guid") in xf:
                vt["position"] = xf[cover["guid"]]["position"]  # DS2 vent marker = the cover prop
            cl.clone("vent_wall", vguid, compose_matrix(vt, offset))
            cl.clone("zombie_vent_wall", tguid, compose_matrix(xf[t["guid"]], offset))
            cl.set_component_field(tguid, "DSNPCSpawningComponent", "CMD_SetSpawningVent", vguid)
            item["vent"] = {"guid": vguid, "ds1_marker": v["guid"], "ds1_cover": cover.get("guid"),
                            "position": [vt["position"][k] + offset[k] for k in range(3)]}
            donor = "zombie_vent_wall"
        else:
            cl.clone("zombie_none", tguid, compose_matrix(xf[t["guid"]], offset))
            donor = "zombie_none"
        cl.clone("funcspawn", fguid, compose_matrix(xf[fs["guid"]], offset),
                 {"CMD_SetTargetName": fs["target_name"], "CMD_SetSpawnTarget": tguid,
                  "CMD_SetMaxSpawn": 1})
        item.update({"funcspawn": fguid, "template": tguid, "donor": DONORS[donor][1],
                     "position": [xf[fs["guid"]]["position"][k] + offset[k] for k in range(3)]})
        if fs.get("spawn_done_message"):
            item["dropped_spawn_done_message"] = fs["spawn_done_message"]
        report["spawns"].append(item)

    if a.test_relay:
        msg, targets = a.test_relay.split(";")
        pairs = [p.split(":") for p in targets.split(",")]
        if len(pairs) != 2:
            raise SystemExit("the MultiManager donor has exactly two target slots")
        mguid = "4453314D-454E454D-00000001-%08X" % root["identity"]
        cl.clone("multimanager", mguid, None,
                 {"CMD_SetTargetName": msg, "CMD_SetTarget1": pairs[0][0], "CMD_SetDelay1": float_bits(pairs[0][1]),
                  "CMD_SetTarget2": pairs[1][0], "CMD_SetDelay2": float_bits(pairs[1][1])})
        report["test_relay"] = {"guid": mguid, "listens": msg, "targets": pairs}

    for gr in cl.groups:
        if gr["records"][0]["guid"] in have:
            raise SystemExit("GUID %s already in the root group" % gr["records"][0]["guid"])
    data = roots[0]["payload"]
    merged = root
    for gr in cl.groups:
        data = merge_groups(merged, gr)
        merged = read_group(data)
    if write_group(read_group(data)) != data:
        raise SystemExit("result does not read back")
    out = Path(a.output)
    for game in (Path("W:/SteamLibrary/steamapps/common/Dead Space"), Path("D:/SteamLibrary/steamapps/common/Dead Space 2")):
        if str(out.resolve()).lower().startswith(str(game.resolve()).lower()):
            raise SystemExit("refusing to write into a game folder")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data)
    report["records_before"] = len(root["records"])
    report["records_after"] = len(merged["records"])
    report["bytes"] = len(data)
    report["identity"] = "%08X" % merged["identity"]
    report["log"] = cl.log
    Path(a.report).write_text(json.dumps(report, indent=1) + "\n", encoding="utf-8", newline="\n")
    print("records %d -> %d, %d bytes, identity %s" % (report["records_before"], report["records_after"],
                                                        len(data), report["identity"]))
    return 0


def float_bits(text):
    return struct.unpack("<I", struct.pack("<f", float(text)))[0]


if __name__ == "__main__":
    sys.exit(main())
