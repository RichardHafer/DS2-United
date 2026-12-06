"""References to the DS1 chapter's Player record turned into DS2's global Player.

  python -I tools/ds2_player_refs.py fix LEVEL_DIR --from GUID[,GUID...] [--map ds1_ch01]
  python -I tools/ds2_player_refs.py check LEVEL_DIR --from GUID[,GUID...] [--map ds1_ch01]

DS1 keeps a Player record in every chapter; DS2 spawns its Player from ds_2_global
(36CAB03F-2C39E63A-45544150-3230314C, what retail EquipCommands and sequences point at). The DS1
record is not written into the converted level, so a scripted sequence whose actor field still names
it has no actor and never starts: 30.11. the opening's se_1_1_player_arriving_idle_opening never
seated Isaac, he stood on a checkpoint without floor and the level restarted. Only GUID rows
(flags 12) may hold the old value; anything else refuses the fix.
"""
import argparse
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_gaps as gaps  # noqa: E402
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

DS2_PLAYER = "36CAB03F-2C39E63A-45544150-3230314C"


def guid_bytes(text):
    return b"".join(int(w, 16).to_bytes(4, "little") for w in text.split("-"))


def level_streams(level, name):
    return [level / (name + ".str")] + sorted((level / name).glob("*.str"))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("check", "fix"))
    ap.add_argument("level")
    ap.add_argument("--from", dest="old", required=True, help="DS1 Player record GUIDs, comma separated")
    ap.add_argument("--map", default="ds1_ch01")
    a = ap.parse_args()
    level = Path(a.level)
    olds = [guid_bytes(g.strip()) for g in a.old.split(",") if g.strip()]
    new = guid_bytes(DS2_PLAYER)
    total = 0
    for f in level_streams(level, a.map):
        _, items = zs.read_assets(f)
        sg = next((it for it in items if it["meta"]["type"] == "SimGroup"), None)
        if sg is None:
            continue
        p = sg["payload"]
        hits = sum(p.count(o) for o in olds)
        if not hits:
            continue
        g = sw.read_group(p)
        rows = [x for x in g["rows"] if isinstance(x["value"], bytes) and x["value"] in olds]
        if any(x["flags"] != 12 for x in rows) or any(guid_bytes(r["guid"]) in olds for r in g["records"]):
            raise SystemExit("%s: the DS1 Player GUID is more than a reference here; not touched" % f.name)
        total += len(rows)
        print("%s: %d reference(s) in %d field(s)" % (f.name, len(rows), len({x["field_id"] for x in rows})))
        if a.cmd == "fix":
            q = p
            for o in olds:
                q = q.replace(o, new)
            data, _ = gaps.rewrite_stream(f, q)
            zs.validate_layout(data)
            f.write_bytes(data)
    print("references to the DS1 Player: %d%s" % (total, " (now the DS2 global Player)" if a.cmd == "fix" else ""))
    return 1 if a.cmd == "check" and total else 0


if __name__ == "__main__":
    sys.exit(main())
