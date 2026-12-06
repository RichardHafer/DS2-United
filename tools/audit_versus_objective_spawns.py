"""Report authored FuncSpawns reachable from key unlock messages; no game mutation."""
import json
from collections import deque
from pathlib import Path
import build_zone_objectives as graph
import build_versus_objectives as catalog


def main():
    entities = graph.load_all()
    _, locks = catalog.normalize([*catalog.stock_records(catalog.maps.catalog_lines()), *catalog.baked_records()])
    rows = []
    for index, name in enumerate(graph.MAPS):
        listeners = graph.graph(entities, name)
        guids = graph.by_guid(entities, name)
        for lock in locks:
            if not lock["mask"] & (1 << index):
                continue
            queue = deque([(lock["message"].lower(), [])])
            seen = set()
            while queue:
                message, path = queue.popleft()
                if message in seen:
                    continue
                seen.add(message)
                path = path + [message]
                for entity, field in listeners[message]["L"] + listeners[message]["?"]:
                    if entity.cls == "FuncSpawn":
                        target = guids.get(entity.spawns)
                        rows.append(dict(map=name, unlock=lock["message"], request=message,
                                         hash=f"{graph.name_hash(message):08X}", spawner=entity.guid,
                                         target=entity.spawns, target_class=target.cls if target else "unknown",
                                         maximum=entity.values.get("CMD_SetMaxSpawns"), path=path))
                    for outgoing, _ in graph.fan_out(entity, field, guids):
                        queue.append((outgoing.lower(), path))
    output = Path(__file__).resolve().parents[1] / "analysis/UNITED_VERSUS_OBJECTIVE_SPAWN_REACHABILITY_2026-12-01.json"
    output.write_text(json.dumps({"note":"Static overapproximation: relay branches and timer completion are followed; no player action is assumed.",
                                  "spawns":rows},indent=2)+"\n",encoding="utf-8")
    print(f"wrote {len(rows)} reachable FuncSpawn records to {output}")
    for row in rows:
        if row["target_class"] in {"KeyItem","KeyLock","DamageableProp"}:
            print(row["map"],row["unlock"],row["request"],row["spawner"],row["target_class"],row["target"])


if __name__ == "__main__":
    main()
