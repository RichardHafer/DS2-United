"""Map exact listeners to native initial StreamSet members using decoded retail TOCs."""
import argparse
import hashlib
import json
import re
from pathlib import Path
import build_zone_objectives as source
import build_versus_listeners as listeners
from ds2_paths import WORK

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "analysis/UNITED_VERSUS_LISTENER_RESIDENCY_2026-12-02.json"


def stream_hash(guid):
    value = 0
    for word in guid.split("-"):
        value = (value * 33 + int(word, 16)) & 0xFFFFFFFF
    return f"{value:08X}"


def audit():
    entities = source.load_all()
    _, catalog = listeners.collect()
    tocs = json.loads((ROOT / "analysis/stock_toc_dependencies.json").read_text(encoding="utf-8"))["tocs"]
    maps = []
    for map_id, map_name in enumerate(source.MAPS[:5]):
        toc_path = f"ds2dat10\\{map_name}\\{map_name}.toc".lower()
        toc = next(t for t in tocs if t["file"].lower() == toc_path)
        actual = WORK / toc["file"]
        if hashlib.sha256(actual.read_bytes()).hexdigest() != toc["sha256"]:
            raise ValueError(f"decoded TOC no longer matches extracted file: {actual}")
        checkpoint = next(e for e in entities.values() if e.map == map_name and e.cls == "Checkpoint" and e.values.get("CMD_SetDefault") == 1)
        set_guid = checkpoint.values["CMD_SetStreamSet"]

        def expand(guid, seen=None):
            seen = set() if seen is None else seen
            if guid in seen:
                return {}
            seen.add(guid)
            entity = entities[map_name, guid]
            result = {}
            for field, value in entity.values.items():
                if re.fullmatch(r"CMD_Set\d+", field):
                    result[stream_hash(value)] = dict(guid=value, owner_set=guid,
                        hidden=entity.values.get(field.replace("Set", "SetFlags")) == "SPAWN_HIDDEN")
                elif field.startswith("CMD_IncludedStreamSet"):
                    result.update(expand(value, seen))
            return result

        members = expand(set_guid)
        records = []
        for row in catalog:
            if row["map"] != map_id:
                continue
            entity = entities[map_name, row["guid"]]
            matches = [e for e in toc["entries"] if e["identity"]["name"].lower().endswith("\\" + entity.zone.lower())]
            if len(matches) != 1:
                raise ValueError(f"ambiguous/missing receiver stream {row['guid']}")
            stream = matches[0]["identity"]
            root = stream["name"].lower() == f"{map_name}\\{map_name}".lower()
            member = members.get(stream["hash"])
            if not root and not member:
                raise ValueError(f"receiver is not initially requested: {row['guid']}")
            if entity.sf != 1:
                raise ValueError(f"receiver is not an automatic stream spawn: {row['guid']}")
            records.append(dict(guid=row["guid"], cls=row["cls"], message=row["message"], spawn_flags=entity.sf,
                                stream=stream, residency="map-root" if root else "initial-streamset", member=member))
        maps.append(dict(map=map_id, name=map_name, checkpoint=checkpoint.guid, initial_set=set_guid,
                         toc=str(actual), toc_sha256=toc["sha256"], receivers=records))
    return maps


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    result = audit()
    text = json.dumps(result, indent=2) + "\n"
    if args.check:
        if OUT.read_text(encoding="utf-8") != text:
            raise SystemExit("receiver residency evidence changed")
    else:
        OUT.write_text(text, encoding="utf-8")
    records = [r for m in result for r in m["receivers"]]
    root = sum(r["residency"] == "map-root" for r in records)
    hidden = sum(bool(r["member"] and r["member"]["hidden"]) for r in records)
    print(f"Listener residency: {len(records)} automatic receivers; {root} map-root, {len(records)-root} initial-set ({hidden} hidden); all TOC hashes verified")


if __name__ == "__main__":
    main()
