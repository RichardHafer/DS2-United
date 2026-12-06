"""Read-only overapproximation of authored Versus startup damage dependencies."""
import collections
import json

import build_zone_objectives as graph


def walk(listeners, guids, seeds, blocked=()):
    queue = collections.deque((name.lower(), []) for name in seeds)
    seen, effects = set(), []
    classes = collections.Counter()
    while queue:
        message, path = queue.popleft()
        if message in seen or message in blocked:
            continue
        seen.add(message)
        for entity, field in listeners[message]["L"] + listeners[message]["?"]:
            classes[entity.cls] += 1
            trail = path + [message]
            if any(word in (entity.cls + "." + field).lower() for word in ("damage", "kill", "hurt", "explos", "destroy")):
                effects.append(dict(message=message, cls=entity.cls, field=field, guid=entity.guid, path=trail))
            for outgoing, _ in graph.fan_out(entity, field, guids):
                queue.append((outgoing.lower(), trail))
    return dict(messages=len(seen), classes=dict(sorted(classes.items())), effects=effects)


def main():
    entities = graph.load_all()
    rows = []
    for name in graph.MAPS:
        opening = "mm_obj_1" if name == "mp_gov" else "mm_timer" if name == "mp_solar" else "mm_obj_1_trig"
        local = [e for e in entities.values() if e.map == name]
        auto = [n for e in local if e.cls == "TriggerAuto" for _, n, _, d, _ in e.msgs if d == "S"]
        listeners, guids = graph.graph(entities, name), graph.by_guid(entities, name)
        rows.append(dict(map=name, entities=len(local), opening=opening,
                         damage_commands=sum(e.cls == "DamageCommand" for e in local),
                         opening_chain=walk(listeners, guids, [opening]),
                         parallel_auto_chains=walk(listeners, guids, auto, [opening])))
    print(json.dumps({"limits": "Static message graph only. All TriggerAuto targets are seeded, regardless of spawn state. Timer completions and all relay branches are followed. Unknown handler bodies, collision damage, Lua and native initialization are not modeled.", "maps": rows}, indent=2))


if __name__ == "__main__":
    main()
