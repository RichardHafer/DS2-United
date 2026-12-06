"""Classify mixed FuncSpawn messages and catalog exact state-setting listeners."""
import argparse
import json
import re
from pathlib import Path
import build_zone_objectives as source
import build_versus_spawns as spawns

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "src/generated_versus_listeners.h"
REPORT = ROOT / "analysis/UNITED_VERSUS_MIXED_LISTENERS_2026-12-02.json"
# Only branches whose retail handlers use the message hash and expose local state.
KINDS = {
    ("Switch", "MSG_ENABLE"): ("Switch", 0x98, 0x234, 1, 1),
    ("ProximitySwitch", "CMD_SetEnabled"): ("Proximity", 0x14, 0x150, 1, 1),
    ("SimplePressAndHoldSwitch", "CMD_SetEnabled"): ("Hold", 0x94, 0x250, 1, 1),
    ("VentMarker", "m_activateSelection"): ("Vent", 0x1D4, 0x2F0, 0x40, 0),
    ("ObjectiveEntry", "MSG_AttachSub1"): ("Attach", 0x18C, 0x79, 1, 1),
    ("ObjectiveEntry", "MSG_RcvNewObjective"): ("Objective", 0xB0, 0x450, 1, 1),
    ("ObjectiveEntry", "MSG_ForceCompleteObjective"): ("Complete", 0xEC, 0x6C, 0xFF, 3),
    ("DamageableProp", "m_showHealthMeterMsg"): ("Health", 0x10C, 0x2C2, 4, 4),
}


def objective_hashes(map_name, experimental=True):
    result = [source.name_hash(f"obj_{i}_new") for i in range(1, 6)]
    for _, names in source.PLAN[map_name]["steps"]:
        result.extend(source.name_hash(n) for n in names)
    for i in range(1, 6):
        h = source.name_hash(f"obj_{i}_complete")
        if h not in result and len(result) < 30:
            result.append(h)
    if experimental and map_name == "mp_solar":
        result.append(source.name_hash("spawn_coordinates"))
    header = (ROOT / "src/generated_objective_table.h").read_text(encoding="utf-8")
    block = re.search(r"kObjectiveBonuses_" + map_name + r"\[\] = \{(.*?)\n\};", header, re.S).group(1)
    for value in re.findall(r"\{0x([A-F0-9]+)u", block):
        h = int(value, 16)
        if h not in result and len(result) < 30:
            result.append(h)
    return set(result[:30])


def collect():
    entities = source.load_all()
    spawn_rows = spawns.rows()
    mixed, records = [], []
    for map_id, map_name in enumerate(source.MAPS):
        graph = source.graph(entities, map_name)
        once = objective_hashes(map_name)
        prior_once = objective_hashes(map_name, False)
        requests = sorted({r["message"].lower() for r in spawn_rows if r["map"] == map_id})
        for name in requests:
            listeners = [(e, f) for e, f in graph[name]["L"] if e.cls != "FuncSpawn"]
            if not listeners:
                continue
            h = source.name_hash(name)
            row = dict(map=map_id, map_name=map_name, message=name, hash=h,
                       objonce=h in once, prior_objonce=h in prior_once, senders=[], listeners=[])
            for e, field, delay in graph[name]["S"]:
                inputs = [n for f, n, _, d, _ in e.msgs if d == "L"]
                row["senders"].append(dict(guid=e.guid, cls=e.cls, field=field, delay=delay, inputs=inputs,
                                           objonce_inputs=[n for n in inputs if source.name_hash(n) in once]))
            for e, field in listeners:
                kind = KINDS.get((e.cls, field))
                path = ("objonce-full-dispatch" if h in once else "existing-split-manager" if e.cls == "MultiManager"
                        else "exact-state-listener" if kind else "cosmetic-local" if e.cls in {"DebugText", "AnimateLight"}
                        else "existing-removal-policy" if e.cls == "MultiRemoveTarget" else "native-chain-audit")
                item = dict(guid=e.guid, cls=e.cls, field=field, path=path, zone=e.zone)
                if e.cls == "OrEventGate":
                    item["outputs"] = [n for f, n, _, d, _ in e.msgs if d == "S"]
                    item["output_receivers"] = [dict(message=n, guid=target.guid, cls=target.cls, field=f)
                                                for n in item["outputs"] for target, f in graph[n.lower()]["L"]]
                    if h not in once and item["output_receivers"] and all(target["cls"] == "NetExecuteVFX" for target in item["output_receivers"]):
                        item["path"] = "cosmetic-native-vfx-fanout"
                if e.cls == "MultiRemoveTarget":
                    item["targets"] = [dict(guid=g, cls=entities[(map_name, g)].cls if (map_name, g) in entities else "unknown")
                                       for f, g in e.values.items() if f.startswith("CMD_SetRemoveEntity") and isinstance(g, str)]
                row["listeners"].append(item)
                if kind and h not in once:
                    records.append(dict(map=map_id, guid=e.guid, cls=e.cls, message=name, hash=h, field=field,
                                        kind=kind[0], attr=kind[1], state=kind[2], mask=kind[3], wanted=kind[4]))
            mixed.append(row)
    records.sort(key=lambda r: (r["map"], r["hash"], r["guid"]))
    keys = {(r["map"], r["hash"], r["guid"]) for r in records}
    if len(keys) != len(records) or len(mixed) != 24:
        raise ValueError("unexpected mixed listener catalog")
    return mixed, records


def render(records):
    result = ["// Generated by tools/build_versus_listeners.py from authored map records.", "#pragma once",
              '#include "coop_versus_objectives.h"', "namespace coop_versus_listener_catalog {",
              "using Guid = coop_versus_objectives::Guid;",
              "enum class Kind : uint8_t { Switch, Proximity, Hold, Vent, Attach, Objective, Complete, Health };",
              "struct Record { Guid guid; uint32_t hash, classHash; uint16_t attr, state; uint8_t map, mask, wanted; Kind kind; };",
              "constexpr Record kRows[] = {"]
    for r in records:
        guid = "{{" + ",".join("0x" + w + "u" for w in r["guid"].split("-")) + "}}"
        result.append(f"    {{{guid},0x{r['hash']:08X}u,0x{source.name_hash(r['cls']):08X}u,0x{r['attr']:X},0x{r['state']:X},"
                      f"{r['map']},{r['mask']},{r['wanted']},Kind::{r['kind']}}}, // {r['message']} {r['cls']}")
    result += ["};", "constexpr size_t kCount = sizeof(kRows)/sizeof(kRows[0]);",
               "constexpr bool Satisfied(const Record& row, uint8_t state) { return (state & row.mask) == row.wanted; }",
               "} // namespace coop_versus_listener_catalog", ""]
    return "\n".join(result)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    mixed, records = collect()
    text = render(records)
    if args.check:
        if OUT.read_text(encoding="utf-8") != text:
            raise SystemExit("listener catalog differs from extracted records")
    else:
        OUT.write_text(text, encoding="utf-8", newline="\n")
        REPORT.write_text(json.dumps(mixed, indent=2) + "\n", encoding="utf-8")
    print(f"Mixed listeners: {len(mixed)} hashes; {sum(r['prior_objonce'] for r in mixed)} prior objonce roots; "
          f"{sum(r['objonce'] and not r['prior_objonce'] for r in mixed)} additional root; {len(records)} exact state receivers")


if __name__ == "__main__":
    main()
