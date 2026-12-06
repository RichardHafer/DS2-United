"""DS1 message fields the entity translation could not map, added to the converted records.

  python -I tools/ds2_field_repair.py check LEVEL_DIR --translated DIR [--chapter JSON] [--map ds1_ch01]
  python -I tools/ds2_field_repair.py fix   (same arguments)

The DS1 -> DS2 index tables had no DS2 field for some DS1 message slots, so those values were left out
("index not mapped") and the records came out deaf or mute (30.11.): elevator and tram controllers that
never hear their call, switches that never report a press, attachers that never attach. DS2 keeps
these as MSG_* fields that the class attribute table lacks; the ids below are the ones retail records
carry for the same purpose (names from the PDB, checked against retail values and the DS1 directions):
  MoverController 1 (recv, contr_elevator_04_bottom)            -> MSG_CALL     F2B6E8BC
  MoverController 3 (send, mm_elevator_04_call_bottom_reached)  -> MSG_ARRIVAL  610701FB
  Switch 9 (recv, disable_elevator_04_controls)                 -> MSG_DISABLE  E1E007EA
  Switch 14 (send, mm_elevator_04_go_bottom)                    -> MSG_ON       DB88EEBD
  Attacher 0 (recv, attach_rifle_to_hammond)                    -> MSG_ATTACH   DFB78983
Each such value is added as a message row to the record's own image in the level, found under its
GUID or a copy that differs in word 2 only; an image several records share is copied first.
"""
import argparse
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

FIELDS = {"MoverController": {1: 0xF2B6E8BC, 3: 0x610701FB},
          "Switch": {9: 0xE1E007EA, 14: 0xDB88EEBD},
          "Attacher": {0: 0xDFB78983}}


def wanted(translated, chapter):
    """{ds1 guid: [(field id, message)]} from the translated entities' unmapped slots."""
    out = {}
    paths = sorted(Path(translated).glob("*_translated.json")) + ([Path(chapter)] if chapter else [])
    for p in paths:
        for e in json.loads(p.read_text(encoding="utf-8")).get("entities", []):
            for comp in e.get("components", []):
                table = FIELDS.get(comp.get("ds1_record"))
                if not table:
                    continue
                for u in comp.get("unmapped", []):
                    fid = table.get(u.get("index"))
                    if fid and isinstance(u.get("value"), str) and u["value"]:
                        out.setdefault(e["guid"], []).append((fid, u["value"]))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--translated", required=True)
    ap.add_argument("--chapter")
    ap.add_argument("--map", default="ds1_ch01")
    a = ap.parse_args()
    level = Path(a.level)
    want = wanted(a.translated, a.chapter)
    byw = {}
    for g in want:
        w = g.split("-")
        byw[(w[0], w[1], w[3])] = g
    toc_path = level / (a.map + ".toc")
    toc = zs.Toc.read(toc_path.read_bytes()) if a.cmd == "fix" else None
    missing = added = 0
    found = set()
    for f in [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str")):
        _, items = zs.read_assets(f)
        sgs = [it for it in items if it["meta"]["type"] == "SimGroup"]
        if len(sgs) != 1:
            continue
        g = sw.read_group(sgs[0]["payload"])
        by = {im["image_id"]: im for im in g["images"]}
        users = {}
        for r in g["records"]:
            for iid in [r["image_id"]] + r["components"]:
                users[iid] = users.get(iid, 0) + 1
        taken = {im["image_id"] for im in g["images"]}
        n = 0
        for r in g["records"]:
            w = r["guid"].split("-")
            src = r["guid"] if r["guid"] in want else byw.get((w[0], w[1], w[3]))
            if not src:
                continue
            found.add(src)
            im = by.get(r["image_id"])
            if im is None:
                continue
            have = {(g["rows"][j]["field_id"], g["rows"][j]["value"]) for j in im["rows"]}
            todo = [(fid, msg) for fid, msg in want[src] if (fid, msg) not in have]
            if not todo:
                continue
            missing += len(todo)
            if a.cmd != "fix":
                print("%s: %s needs %s" % (f.name, r["guid"], ", ".join("%08X=%s" % t for t in todo)))
                continue
            if users.get(im["image_id"], 0) > 1:
                # shared image: this record gets a copy of its own
                iid = zs.stream_hash(zs.guid_words(r["guid"]) + [0x4D534746])  # "FGSM"
                while iid in taken:
                    iid = (iid * 33 + 1) & 0xFFFFFFFF
                taken.add(iid)
                im = {"image_id": iid, "type": im["type"], "rows": list(im["rows"])}
                g["images"].append(im)
                by[iid] = im
                r["image_id"] = iid
            for fid, msg in todo:
                g["rows"].append({"field_id": fid, "desc": 0xFFFF, "flags": 17, "vi": 0xFF, "value": msg})
                im["rows"].append(len(g["rows"]) - 1)
                n += 1
        if a.cmd == "fix" and n:
            payload = sw.write_group(g)
            if sw.write_group(sw.read_group(payload)) != payload:
                raise SystemExit("%s: group does not read back" % f.name)
            data, content = gaps.rewrite_stream(f, payload)
            zs.validate_layout(data)
            f.write_bytes(data)
            hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == f.stem.lower()]
            if len(hits) == 1:
                hits[0]["size"] = content
            added += n
            print("%s: %d message field(s) added" % (f.name, n))
    if a.cmd == "fix" and added:
        toc_path.write_bytes(toc.write())
    absent = sorted(set(want) - found)
    print("unmapped DS1 message fields: %d missing in the level%s; %d source records not in the level" %
          (missing, ", %d added" % added if a.cmd == "fix" else "", len(absent)))
    return 1 if a.cmd == "check" and missing else 0


if __name__ == "__main__":
    sys.exit(main())
