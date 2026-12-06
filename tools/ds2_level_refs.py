"""Reference audit of a converted level: GUID fields and messages.

  python -I tools/ds2_level_refs.py LEVEL_DIR [--map ds1_ch01] [--json OUT] [--max 8]

GUID rows (flags 12) must name a record or a resource of the level's load set, of DS2's global
streams (ds_2_global: the Player, global_assets) or be empty. A dangling one is a dead link: a
sequence without its actor, a trigger without its target (30.11.: the opening sequence named DS1's
Player record and never ran).
Audio ids count as resolved when a stream bank (SMB) of the load set or the DS2 globals lists them, or
when their fold key is a key row of a sound bank (SBK) there. Model, RCB and effect ids of records that
load a character stream (CMD_SetModelStream) count as resolved when a DS2 character stream ships them.
Messages: a message sent (flags 17) that no record listens to (flags 16, or a MultiManager/record
name a sequence answers to) does nothing; one listened to that nobody sends never fires. Both are
listed per name; engine and plugin messages (sent by code) show up as "listened, never sent" and are
only a hint.
"""
import argparse
import collections
import json
import re
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

WORK = Path(r"D:/SteamLibrary/steamapps/common/Dead Space 2/work")
GLOBALS = [WORK / "ds2dat9/ds_2/ds_2_global.str", WORK / "ds2dat10/global_assets/global_assets.str",
           WORK / "ds2dat10/global_assets/global_assets_global.str"]
EMPTY = {bytes(16), b"\xff" * 16}
ATTRS = Path(r"E:/DS1_Work/ds1_to_ds2/entities/tables/ds2_class_attributes.json")


def field_names():
    names = {}
    try:
        for cls in json.loads(ATTRS.read_text(encoding="utf-8")).values():
            for lv in cls.get("levels", []):
                for at in lv.get("attrs", []):
                    names[int(at["field_id"], 16)] = at["name"]
    except Exception:
        pass
    return names


DIRECTIONS = Path(r"E:/DS1_Work/ds1_to_ds2/entities/tables/ds2_message_field_directions.json")
SEND_WORDS = re.compile(r"(Target\d*$|ReverseTarget|Output|Death|Pressed|Start|Complete|Finish|Done|Exit|Enter|Event|Reached|^CMD_On|Send)")


def message_directions(names):
    """field id -> 'send' or 'recv': the DS1 directions the entity translation learned, else the name."""
    known = {}
    try:
        known = {int(k, 16): v for k, v in json.loads(DIRECTIONS.read_text(encoding="utf-8")).items()}
    except (OSError, ValueError):
        pass

    # MSG_* declarations carry their direction in the exe (2 listened, 1 sent)
    declared = {}
    try:
        for cls in json.loads(ATTRS.read_text(encoding="utf-8")).values():
            for lv in cls.get("levels", []):
                for at in lv.get("attrs", []):
                    if at["name"].startswith("MSG_") and at.get("packet_offset") in (1, 2):
                        declared[int(at["field_id"], 16)] = "recv" if at["packet_offset"] == 2 else "send"
    except Exception:
        pass

    def direction(fid):
        if fid in known:
            return known[fid]
        if fid in declared:
            return declared[fid]
        n = names.get(fid, "")
        if n.endswith("Name") or n.endswith("MsgName"):
            return "recv"
        return "send" if SEND_WORDS.search(n) else "recv"
    return direction


def kind_of(name):
    n = name.lower()
    if "light" in n:
        return "light"
    if "audio" in n or "sound" in n:
        return "audio"
    if n.endswith("setmodel") or n.endswith("setrcb") or n.endswith("setbnk") or ("vfx" in n and "target" not in n):
        return "asset"
    return "entity"


def gtext(b):
    return "-".join("%08X" % int.from_bytes(b[i:i + 4], "little") for i in range(0, 16, 4))


LIGHT_BLOBS = []
AUDIO_IDS, AUDIO_KEYS = set(), set()
CHAR_DIR = WORK / "ds2dat10/global_assets/global_assets/ds_assets/char_str"
CHAR_CACHE = Path(r"E:/DS1_Work/ds1_to_ds2/cache/ds2_char_stream_assets.json")
MODEL_STREAM = sw.sdbm("CMD_SetModelStream")


def audio_index(items):
    """Stream bank ids and sound bank keys of one stream's SMB/SBK resources."""
    import ds1_to_ds2_audio as A
    for it in items:
        t = it["meta"]["type"]
        try:
            if t == "SMB":
                b = A.StreamBank(bytes(it["payload"]))
                AUDIO_IDS.update(struct.pack("<4I", *b.ident(e)) for e in b.entries)
            elif t == "SBK":
                AUDIO_KEYS.update(r[0] for r in A.Bank(bytes(it["payload"])).key_rows)
        except Exception:
            pass


def audio_ok(v):
    if v in AUDIO_IDS:
        return True
    w = struct.unpack("<4I", v)
    k = 0
    for x in w:
        k = (k * 33 + x) & 0xFFFFFFFF
    return k in AUDIO_KEYS


def char_assets():
    """Resource GUIDs of every DS2 character stream (cached; the scan reads a few hundred streams)."""
    if CHAR_CACHE.exists():
        return {bytes.fromhex(x) for x in json.loads(CHAR_CACHE.read_text(encoding="utf-8"))}
    out = set()
    for p in sorted(CHAR_DIR.rglob("*.str")):
        try:
            _, items = zs.read_assets(p)
        except Exception:
            continue
        out.update(bytes(it["shdr"][16:32]) for it in items if len(it["shdr"]) >= 32)
    CHAR_CACHE.parent.mkdir(parents=True, exist_ok=True)
    CHAR_CACHE.write_text(json.dumps(sorted(x.hex() for x in out)), encoding="utf-8")
    return out


def stream_index(path):
    """record GUIDs, resource GUIDs (SHDR words), groups (rows, records, images)"""
    _, items = zs.read_assets(path)
    audio_index(items)
    recs, res, groups = set(), set(), []
    for it in items:
        if it["meta"]["type"] == "LightTOC":
            LIGHT_BLOBS.append(bytes(it["payload"]))
        sh = it["shdr"]
        if len(sh) >= 32:
            res.add(bytes(sh[16:32]))
        if it["meta"]["type"] == "SimGroup":
            try:
                g = sw.read_group(it["payload"])
            except Exception as exc:  # a group we cannot read is a finding of its own
                groups.append({"error": repr(exc)})
                continue
            for r in g["records"]:
                recs.add(bytes.fromhex("".join(w[6:8] + w[4:6] + w[2:4] + w[0:2] for w in r["guid"].split("-"))))
            groups.append(g)
    return recs, res, groups


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("level")
    ap.add_argument("--map", default="ds1_ch01")
    ap.add_argument("--json")
    ap.add_argument("--max", type=int, default=8)
    a = ap.parse_args()
    level = Path(a.level)
    files = [level / (a.map + ".str")] + sorted((level / a.map).glob("*.str")) + sorted((level / "chars").glob("*.str")) + \
        sorted((level / "suits").glob("*.str"))
    known_rec, known_res = set(), set()
    per_file = {}
    for f in files:
        recs, res, groups = stream_index(f)
        known_rec |= recs
        known_res |= res
        per_file[f] = groups
    # stream set members name streams by GUID; the TOCs key them by stream_hash of those words
    toc_keys = set()
    for toc in [level / (a.map + ".toc")] + sorted(WORK.glob("*/**/*.toc")):
        try:
            toc_keys |= {e["key"] for e in zs.Toc.read(toc.read_bytes()).entries}
        except Exception:
            pass
    glob_rec, glob_res = set(), set()
    for f in GLOBALS:
        if f.exists():
            recs, res, _ = stream_index(f)
            glob_rec |= recs
            glob_res |= res
    names = field_names()
    direction = message_directions(names)
    chars = char_assets()
    resolved = collections.Counter()
    dangling = collections.defaultdict(list)
    sent, heard = collections.defaultdict(set), collections.defaultdict(set)
    group_errors = []
    for f, groups in per_file.items():
        for g in groups:
            if "error" in g:
                group_errors.append("%s: %s" % (f.name, g["error"]))
                continue
            rows = g["rows"]
            imgs = {im["image_id"]: im for im in g["images"]}
            for r in g["records"]:
                im = imgs.get(r["image_id"])
                if not im:
                    continue
                streamed = any(rows[i]["field_id"] == MODEL_STREAM for i in im["rows"])
                for i in im["rows"]:
                    x = rows[i]
                    v = x["value"]
                    if x["flags"] == 12 and isinstance(v, bytes) and len(v) == 16 and v not in EMPTY:
                        if v in known_rec or v in known_res:
                            continue
                        kind = kind_of(names.get(x["field_id"], ""))
                        if kind == "audio" and audio_ok(v):
                            resolved["audio bank"] += 1
                            continue
                        if streamed and v in chars:
                            resolved["character stream"] += 1
                            continue
                        if zs.stream_hash([int.from_bytes(v[i:i + 4], "little") for i in range(0, 16, 4)]) in toc_keys:
                            continue
                        where = "global" if (v in glob_rec or v in glob_res) else None
                        if where:
                            continue
                        if any(v in blob for blob in LIGHT_BLOBS):
                            continue
                        dangling["%08X" % x["field_id"]].append((f.name, r["guid"], gtext(v)))
                    elif x["flags"] in (16, 17) and isinstance(v, str) and v:
                        if x["flags"] == 16 or direction(x["field_id"]) == "recv":
                            heard[v].add(f.name)
                        else:
                            sent[v].add(f.name)
    # a record's own name (first 17 row of MultiManagers etc.) is how it is addressed: count a message as
    # heard when any record carries it as its first message row
    for f, groups in per_file.items():
        for g in groups:
            if "error" in g:
                continue
            rows = g["rows"]
            imgs = {im["image_id"]: im for im in g["images"]}
            for r in g["records"]:
                im = imgs.get(r["image_id"])
                if im and im["rows"]:
                    first = rows[im["rows"][0]]
                    if first["flags"] == 17 and isinstance(first["value"], str):
                        heard[first["value"]].add(f.name)
    total = sum(len(v) for v in dangling.values())
    print("GUID references that point at nothing in the load set or the DS2 globals: %d in %d field(s)" % (total, len(dangling)))
    print("  resolved through %s" % (", ".join("%s %d" % kv for kv in sorted(resolved.items())) or "nothing else"))
    order = sorted(dangling.items(), key=lambda kv: (kind_of(names.get(int(kv[0], 16), "?")), -len(kv[1])))
    for fid, items in order:
        targets = collections.Counter(t for _, _, t in items)
        nm = names.get(int(fid, 16), "?")
        print("  [%s] field %s %s: %d, targets %s" % (kind_of(nm), fid, nm, len(items), ", ".join("%s x%d" % (t, n) for t, n in targets.most_common(4))))
        for fn, rg, t in items[:a.max]:
            print("     %s record %s -> %s" % (fn, rg, t))
    never_heard = sorted(m for m in sent if m not in heard)
    never_sent = sorted(m for m in heard if m not in sent)
    print("messages sent but heard by no record: %d" % len(never_heard))
    for m in never_heard[:200]:
        print("   ", m, sorted(sent[m])[:3])
    print("messages heard but sent by no record (engine/plugin may send these): %d" % len(never_sent))
    for m in never_sent[:200]:
        print("   ", m, sorted(heard[m])[:3])
    for e in group_errors:
        print("unreadable group:", e)
    if a.json:
        Path(a.json).write_text(json.dumps({"dangling": dangling, "never_heard": never_heard, "never_sent": never_sent,
                                            "group_errors": group_errors}, indent=1), encoding="utf-8")
    return 1 if total or group_errors else 0


if __name__ == "__main__":
    sys.exit(main())
