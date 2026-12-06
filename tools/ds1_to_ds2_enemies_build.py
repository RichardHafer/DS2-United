#!/usr/bin/env python3
"""Add every DS1 chapter enemy spawn to a built DS1-in-DS2 chapter.

For each spawn of ch01_spawns.json (ds1_to_ds2_enemies.py):
  - the zone that already holds its FuncSpawn (written by the logic translation) hosts the template;
    otherwise the zone nearest to the DS1 FuncSpawn position hosts a cloned FuncSpawn too;
  - the template is a retail DS2 actor clone keeping the DS1 template GUID, so CMD_SetSpawnTarget resolves;
  - vent arrivals get a bare retail VentMarker (no cover model, no nav references) at the cover position.
The roots get the records appended (everything already there stays), the zone streams are rewritten with
the packer's Writer as in ds2_swap_simgroup.py and only their TOC entries change.

  python -I tools/ds1_to_ds2_enemies_build.py --plan ch01_spawns.json --dumps DUMPS \
      --src out_v12_logic_all --dst out_v13_enemies_all --offset -67,-283,51 --report report.json
"""
import argparse
import json
import math
import shutil
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_swap_simgroup as swap  # noqa: E402
import ds1_to_ds2_enemy_inject as inj  # noqa: E402
from ds2_simgroup_write import read_group, write_group, merge_groups, compose_matrix  # noqa: E402

CH02 = "ds2dat7/ch02_ase/ch02_ase/shared/design/npcs_mini_globals/"
inj.DONORS.update({
    "zombie_vent_ceiling": (CH02 + "area_to_church/npcs_zergog.str", "37CA9877-FAA23359-43524F57-39353148"),
    "zombie_vent_floor": ("ds2dat9/ch08_ish/ch08_ish/shared/design/mini-globals/tram_tunnel/tunnel_combat01.str",
                          "58CADCAE-1D3362A9-30393730-58585858"),
    "zombie_anim": (CH02 + "area_to_tram/public_sector01/npcs_se_2_02.str", "31CB0C48-E4C0FB94-43524F57-31313048"),
    "zombie_playdead": (CH02 + "area_to_church/npcs_public_sector03.str", "31CB09B8-BD336D1D-43524F57-31313048"),
    "leaper_none": ("ds2dat8/ch03_chr/ch03_chr/shared/design/mini_globals/npcs_crypt_basement/npcs_crypt_basement.str",
                    "5ACA8E6A-5AF550D0-52444F52-45554749"),
    "leaper_vent": (CH02 + "area_to_church/npcs_infrastructure.str", "31CAFBAB-4C32CBAF-43524F57-31313048"),
})
# DS2 slasher_var1 actor identity (retail catalog values)
VAR1 = {"CMD_SetModel": "CF24BACD-CF24BACD-CF24BACD-1EDA91DB", "CMD_SetRCB": "1EB3AD2A-1EB3AD2A-1EB3AD2A-3B28A336",
        "CMD_SetModelStream": "36C83B8F-08891768-44455257-34303245"}
NOT_ZONES = ("global_", "chapter_")


def donor_key(cls, mode, vent_type):
    if cls == "Leaper":
        return "leaper_vent" if mode == "SPAWNMODE_VENT" else "leaper_none"
    if mode == "SPAWNMODE_VENT":
        return {"Wall": "zombie_vent_wall", "Ceiling": "zombie_vent_ceiling", "Floor": "zombie_vent_floor"}[vent_type]
    return {"SPAWNMODE_ANIM": "zombie_anim", "SPAWNMODE_ZOMBIE_PLAYDEAD": "zombie_playdead"}.get(mode, "zombie_none")


def zone_points(dumps, zones):
    pts = []
    for p in Path(dumps).glob("*.json"):
        name = p.stem
        if name.startswith(NOT_ZONES) or name not in zones:
            continue
        try:
            d = json.loads(p.read_text(encoding="utf-8"))
        except ValueError:
            continue
        for e in d.get("entity_list", []):
            t = e.get("transform")
            if t and e["class"] not in ("ZoneRender",):
                pts.append((t["position"], name))
    return pts


def nearest_zone(pos, pts):
    best = min(pts, key=lambda q: sum((q[0][k] - pos[k]) ** 2 for k in range(3)))
    return best[1], math.sqrt(sum((best[0][k] - pos[k]) ** 2 for k in range(3)))


def spawning_overrides(c, guid, sp):
    """DS1 arrival settings onto the donor's DSNPCSpawningComponent rows; donor-level messages are cleared."""
    want = {"CMD_SetActivationFlags": sp.get("activation_flags"),
            "CMD_SetSpawningActiveAnim": sp.get("active_anim"),
            "CMD_SetSpawningInactiveAnim": sp.get("inactive_anim"),
            "CMD_SetActivationMessage": sp.get("activation_message") or "",
            "CMD_SetActivationSendMessage": sp.get("activation_send_message") or "",
            "CMD_SetSpawnDoneSendMessage": ""}
    grp = next(gr for gr in c.groups if gr["records"][0]["guid"] == guid)
    t = inj.sdbm("DSNPCSpawningComponent")
    done = {}
    for im in grp["images"][1:]:
        if grp["types"][im["type"]][0] != t:
            continue
        for j in im["rows"]:
            row = grp["rows"][j]
            for cmd, value in want.items():
                if value is None or row["field_id"] != inj.sdbm(cmd):
                    continue
                if isinstance(row["value"], str):
                    if row["value"] != value:
                        done[cmd] = [row["value"], value]
                    row["value"] = value
    return done


def funcspawns_in(group):
    fs, tn, st = inj.sdbm("FuncSpawn"), inj.sdbm("CMD_SetTargetName"), inj.sdbm("CMD_SetSpawnTarget")
    by = {im["image_id"]: im for im in group["images"]}
    out = []
    for r in group["records"]:
        im = by[r["image_id"]]
        if group["types"][im["type"]][0] != fs:
            continue
        d = {"guid": r["guid"]}
        for j in im["rows"]:
            row = group["rows"][j]
            if row["field_id"] == tn:
                d["name"] = row["value"]
            elif row["field_id"] == st and row["value"]:
                d["target"] = "%08X-%08X-%08X-%08X" % struct.unpack("<4I", row["value"])
        out.append(d)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--plan", required=True)
    ap.add_argument("--dumps", required=True)
    ap.add_argument("--src", required=True)
    ap.add_argument("--dst", required=True)
    ap.add_argument("--chapter", default="randomizer/ds1_ch01")
    ap.add_argument("--offset", default="0,0,0")
    ap.add_argument("--report", required=True)
    a = ap.parse_args()
    src, dst = Path(a.src), Path(a.dst)
    for g in (Path("W:/SteamLibrary/steamapps/common/Dead Space"), Path("D:/SteamLibrary/steamapps/common/Dead Space 2")):
        if str(dst.resolve()).lower().startswith(str(g.resolve()).lower()):
            raise SystemExit("refusing to write into a game folder")
    offset = [float(x) for x in a.offset.split(",")]
    plan = json.loads(Path(a.plan).read_text(encoding="utf-8"))
    xf = inj.ds1_transforms(a.dumps)
    zdir = src / a.chapter
    zones = {p.stem: p for p in zdir.glob("*.str")}
    roots, payloads = {}, {}
    for z, p in zones.items():
        _, items = zs.read_assets(str(p))
        sg = [it for it in items if it["meta"]["type"] == "SimGroup"]
        if len(sg) != 1:
            raise SystemExit("%s: %d SimGroups" % (p, len(sg)))
        roots[z] = read_group(sg[0]["payload"])
    existing = {}
    for z, g in roots.items():
        for f in funcspawns_in(g):
            existing.setdefault(f.get("name"), []).append((z, f))
    all_guids = {r["guid"]: z for z, g in roots.items() for r in g["records"]}
    taken = zs.retail_image_ids() | {im["image_id"] for g in roots.values() for im in g["images"]}
    pts = zone_points(a.dumps, zones)
    cloners = {}
    report = {"src": str(src), "dst": str(dst), "offset": offset, "spawns": [], "zones": {}}
    placed_templates = {}

    def cloner(z):
        if z not in cloners:
            cloners[z] = inj.Cloner(roots[z]["identity"], taken)
        return cloners[z]

    for row in plan["spawns"]:
        fs, t = row["funcspawn"], row["template"]
        sp = t["spawning"]
        mode, vent = sp.get("mode"), sp.get("vent")
        item = {"message": fs["target_name"], "class": t["class"], "model": t["model_ds1"], "mode": mode,
                "ds1_funcspawn": fs["guid"], "ds1_template": t["guid"]}
        have = [h for h in existing.get(fs["target_name"], [])]
        if have:
            host, f = have[0]
            item["funcspawn"] = {"zone": host, "guid": f["guid"], "written_by": "logic translation"}
            tguid = f.get("target")
            if tguid in all_guids:
                item["template"] = {"guid": tguid, "zone": all_guids[tguid], "status": "already resolves"}
                report["spawns"].append(item)
                continue
            if tguid != t["guid"]:
                item["note"] = "FuncSpawn names %s, plan template %s" % (tguid, t["guid"])
        else:
            host, dist = nearest_zone(xf[fs["guid"]]["position"], pts)
            tguid = t["guid"]
            fguid = fs["guid"]
            if fguid in all_guids:
                raise SystemExit("FuncSpawn GUID %s already in %s" % (fguid, all_guids[fguid]))
            cloner(host).clone("funcspawn", fguid, compose_matrix(xf[fguid], offset),
                               {"CMD_SetTargetName": fs["target_name"], "CMD_SetSpawnTarget": tguid,
                                "CMD_SetMaxSpawn": 1})
            all_guids[fguid] = host
            item["funcspawn"] = {"zone": host, "guid": fguid, "written_by": "this tool",
                                 "nearest_entity_m": round(dist, 2)}
            if fs.get("spawn_done_message"):
                item["dropped_spawn_done_message"] = fs["spawn_done_message"]
        if tguid in placed_templates:
            item["template"] = {"guid": tguid, "zone": placed_templates[tguid], "status": "shared template"}
            report["spawns"].append(item)
            continue
        key = donor_key(t["class"], mode, (vent or {}).get("vent_type"))
        tx = xf.get(t["guid"]) or xf[fs["guid"]]
        c = cloner(host)
        edits = {}
        if t["model_ds1"] == "zombievar1.meta.xml":
            edits.update(VAR1)
        if mode == "SPAWNMODE_VENT":
            vguid = inj.new_guid(vent["guid"], 3)
            vt = dict(xf[vent["guid"]])
            cover = vent.get("cover") or {}
            if cover.get("guid") in xf:
                vt["position"] = xf[cover["guid"]]["position"]
            if vguid not in all_guids:
                c.clone("vent_wall", vguid, compose_matrix(vt, offset),
                        {"CMD_SetVentType": vent["vent_type"]} if vent["vent_type"] != "Wall" else None)
                all_guids[vguid] = host
            item["vent"] = {"guid": vguid, "type": vent["vent_type"], "ds1_marker": vent["guid"],
                            "ds1_cover": cover.get("guid"), "cover_model": cover.get("model")}
        c.clone(key, tguid, compose_matrix(tx, offset), edits)
        if mode == "SPAWNMODE_VENT":
            c.set_component_field(tguid, "DSNPCSpawningComponent", "CMD_SetSpawningVent", vguid)
        item["spawning_overrides"] = spawning_overrides(c, tguid, sp)
        all_guids[tguid] = host
        placed_templates[tguid] = host
        item["template"] = {"guid": tguid, "zone": host, "status": "cloned", "donor": inj.DONORS[key][1]}
        report["spawns"].append(item)

    # write roots, rewrite streams, update TOC
    toc_path = src / (a.chapter + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes())
    new_streams = {}
    for z, c in sorted(cloners.items()):
        root = roots[z]
        data = None
        merged = root
        for gr in c.groups:
            data = merge_groups(merged, gr)
            merged = read_group(data)
        if write_group(read_group(data)) != data:
            raise SystemExit("%s: merged root does not read back" % z)
        p = zones[z]
        original = p.read_bytes()
        again, old_content, _ = swap.rewrite(p)
        if again != original:
            raise SystemExit("%s: unchanged rewrite differs" % p)
        out, new_content, n = swap.rewrite(p, {"SimGroup": data})
        if n != 1:
            raise SystemExit("%s: %d SimGroups swapped" % (p, n))
        zs.validate_layout(out)
        hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == z.lower()]
        if len(hits) != 1 or hits[0]["size"] != old_content or hits[0]["key"] != merged["identity"]:
            raise SystemExit("%s: TOC entry mismatch" % z)
        hits[0]["size"] = new_content
        new_streams[p.relative_to(src)] = out
        report["zones"][z] = {"records_before": len(root["records"]), "records_after": len(merged["records"]),
                              "added": len(c.groups), "bytes": len(out), "content": [old_content, new_content]}
    toc_data = toc.write()
    for f in sorted(src.rglob("*")):
        if f.is_file():
            o = dst / f.relative_to(src)
            o.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(f, o)
    for rel, data in new_streams.items():
        (dst / rel).write_bytes(data)
    (dst / (a.chapter + ".toc")).write_bytes(toc_data)
    report["log"] = [line for c in cloners.values() for line in c.log]
    Path(a.report).write_text(json.dumps(report, indent=1) + "\n", encoding="utf-8", newline="\n")
    for z, v in report["zones"].items():
        print("%-34s %4d -> %4d records (+%d)" % (z, v["records_before"], v["records_after"], v["added"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
