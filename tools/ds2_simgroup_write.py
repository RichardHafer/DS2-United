"""Read and write DS2 PC SimGroups with every field kind, for level logic entities.

ds2_build_zone_stream.build_group covers StreamSets and ZoneRenders; this module adds
the blob kinds it refuses (13 angles, 14 vectors, 15 matrices), keeps the retail
image, type, row and pool order so retail groups rebuild byte exact, and builds
groups from entity specs (class, GUID, matrix, components with named CMD fields).

  python -I tools/ds2_simgroup_write.py check STR ...        rebuild every SimGroup in the streams
  python -I tools/ds2_simgroup_write.py logic ENTITIES.json -o OUT.SimGroup --manifest OUT.json

Layout notes (checked by `check` on retail ch01 zone streams):
  value pool items sit in field row order, deduplicated by content, unaligned;
  an empty text or a missing blob points at its own (zero) value dword instead of the pool;
  blob sizes: 13 -> 12 bytes, 14 -> 16 bytes, 15 -> 64 bytes, 12 -> 16 bytes (GUID).
"""
import argparse
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds2_build_zone_stream as zs  # noqa: E402
from ds2_assets import simgroup, u32, u16  # noqa: E402

SG_MAGIC, SG_VERSION, PARAM_MAGIC, LIST_HEAD = zs.SG_MAGIC, zs.SG_VERSION, zs.PARAM_MAGIC, zs.LIST_HEAD
BLOB_SIZES = {12: 16, 13: 12, 14: 16, 15: 64}
TEXT_FLAGS = (16, 17)
SHARE_TEXT_TAILS = True
WATCH = ("MultiManager", "TriggerPhysical", "FuncSpawn", "ScriptedSequence", "DamageableProp", "StandardDoor",
         "ExecuteVFX", "ScriptableProp", "PlaySound", "VariableSwitch")


def is_text(flags, desc):
    return flags in TEXT_FLAGS or (flags in (1, 5) and desc != 0xFFFF)


def sdbm(text):
    h = 0
    for c in text.lower().encode("latin-1"):
        h = (c + (h << 6) + (h << 16) - h) & 0xFFFFFFFF
    return h


# ---------------------------------------------------------------- read

def read_group(data):
    """Everything needed to write the group again, in retail order."""
    recs, base = simgroup(data)
    hdr = struct.unpack_from("<IIIIIHHHH", data, 0)
    ntypes = u16(data, base + 12)
    t_at, i_at, ni = base + u32(data, base + 8), base + u32(data, base + 16), u32(data, base + 20)
    f_at, nf = base + u32(data, base + 24), u32(data, base + 28)
    types = [struct.unpack_from("<II", data, t_at + 8 * k) for k in range(ntypes)]
    rows = []
    for r in range(nf):
        at = f_at + 12 * r
        fid, desc, flags, vi, v = struct.unpack_from("<IHBBI", data, at)
        if flags in BLOB_SIZES:
            # value 0 points at the row's own dword: no data
            value = data[at + 8 + v:at + 8 + v + BLOB_SIZES[flags]] if v else None
        elif is_text(flags, desc):
            s = at + 8 + v
            value = data[s:data.index(b"\0", s)].decode("latin1")
        else:
            value = v
        rows.append({"field_id": fid, "desc": desc, "flags": flags, "vi": vi, "value": value})
    images = []
    for k in range(ni):
        iid, tix, cnt, vals = struct.unpack_from("<IHHI", data, i_at + 12 * k)
        images.append({"image_id": iid, "type": tix, "rows": [u16(data, base + vals + 2 * j) for j in range(cnt)]})
    records = []
    for r in recs:
        at = r["offset"]
        records.append({"guid": r["guid"], "image_id": r["image_id"], "spawn_flags": r["spawn_flags"],
                        "components": r["component_images"],
                        "matrix": struct.unpack_from("<16f", data, r["transform_offset"]) if r["transform_offset"] else None,
                        "matrix_raw": data[r["transform_offset"]:r["transform_offset"] + 64] if r["transform_offset"] else None,
                        "extra": data[at:at + 8] + data[at + 0x24:at + 0x2C] + data[at + 0x34:at + 0x44]})
    # bytes after the last list block that nothing references (two retail ch01 groups carry 20)
    lists, nl = u32(data, 16), hdr[7]
    end = max([b + 8 + 4 * u32(data, b + 4) for b in (u32(data, lists + 4 * k) for k in range(nl))] or [0])
    tail = data[end:hdr[1]] if end else b""
    return {"identity": u32(data, 0x2C), "word30": u32(data, 0x30), "types": types, "rows": rows, "p1_tail": tail,
            "images": images, "records": records, "nlists_hdr": hdr[7]}


# ---------------------------------------------------------------- write

def write_group(g):
    images, records = g["images"], g["records"]
    index_of = {im["image_id"]: k for k, im in enumerate(images)}
    type_of = {im["image_id"]: g["types"][im["type"]][0] for im in images}

    def list_head(key):
        # sdbm over the little endian type ids of the listed components
        h = 0
        for c in struct.pack("<%dI" % len(key), *(type_of[i] for i in key)):
            h = (c + (h << 6) + (h << 16) - h) & 0xFFFFFFFF
        return h

    n, nrefs = len(records), len(images)
    refs = 0x3C
    inst = refs + 4 * nrefs
    pos = inst + 0x44 * n
    if any(r["matrix"] is not None for r in records):
        pos += -pos % 16  # matrices start 16 aligned
    # matrices and component lists are shared by content, first use first
    xform, xat = {}, {}
    for i, r in enumerate(records):
        if r["matrix"] is not None:
            key = r.get("matrix_raw") or struct.pack("<16f", *r["matrix"])
            if key not in xat:
                xat[key] = pos
                pos += 64
            xform[i] = xat[key]
    lkeys = []
    for r in records:
        if r["components"] and tuple(r["components"]) not in lkeys:
            lkeys.append(tuple(r["components"]))
    lists = pos if lkeys else 0
    pos += 4 * len(lkeys)
    bat = {}
    for key in lkeys:
        bat[key] = pos
        pos += 8 + 4 * len(key)
    pos += len(g.get("p1_tail", b""))
    p1 = bytearray(pos)
    if g.get("p1_tail"):
        p1[pos - len(g["p1_tail"]):pos] = g["p1_tail"]
    struct.pack_into("<IIIIIHHHH", p1, 0, 0, pos, refs, inst, lists, nrefs, n, len(lkeys), 0)
    struct.pack_into("<III", p1, 0x24, SG_MAGIC, SG_VERSION, g["identity"])
    struct.pack_into("<I", p1, 0x30, g.get("word30", 1))
    for k, im in enumerate(images):
        struct.pack_into("<I", p1, refs + 4 * k, im["image_id"])
    for key, at in xat.items():
        p1[at:at + 64] = key
    for k, key in enumerate(lkeys):
        at = bat[key]
        struct.pack_into("<I", p1, lists + 4 * k, at)
        struct.pack_into("<II", p1, at, list_head(key), len(key))
        for j, c in enumerate(key):
            struct.pack_into("<I", p1, at + 8 + 4 * j, refs + 4 * index_of[c])
    for i, r in enumerate(records):
        at = inst + 0x44 * i
        w = zs.guid_words(r["guid"])
        extra = r.get("extra") or bytes(32)
        p1[at:at + 8] = extra[:8]
        p1[at + 0x24:at + 0x2C] = extra[8:16]
        p1[at + 0x34:at + 0x44] = extra[16:32]
        block = bat[tuple(r["components"])] if r["components"] else 0
        struct.pack_into("<I4III", p1, at + 8, refs + 4 * index_of[r["image_id"]], *w, zs.stream_hash(w), block)
        struct.pack_into("<II", p1, at + 0x2C, r["spawn_flags"], xform.get(i, 0))
    p1 += bytes(-len(p1) % 16)

    types, rows = g["types"], g["rows"]
    nvals = sum(len(im["rows"]) for im in images)
    t_off = 0x20
    i_off = t_off + 8 * len(types)
    f_off = i_off + 12 * len(images)
    v_off = f_off + 12 * len(rows)
    pool_at = v_off + 2 * nvals
    pool = bytearray()
    placed = {}

    def place(blob, text=False):
        if blob not in placed:
            # texts and blobs reuse matching bytes already in the pool (retail overlap sharing)
            k = pool.find(blob) if text and SHARE_TEXT_TAILS else -1
            if k < 0:
                k = len(pool)
                pool.extend(blob)
            placed[blob] = pool_at + k
        return placed[blob]

    p2 = bytearray(pool_at)
    struct.pack_into("<IIIHHIIII", p2, 0, PARAM_MAGIC, 0, t_off, len(types), 0, i_off, len(images),
                     f_off if rows else 0, len(rows))
    for k, t in enumerate(types):
        struct.pack_into("<II", p2, t_off + 8 * k, *t)
    vpos = v_off
    for k, im in enumerate(images):
        struct.pack_into("<IHHI", p2, i_off + 12 * k, im["image_id"], im["type"], len(im["rows"]),
                         vpos if im["rows"] else 0)
        for j in im["rows"]:
            struct.pack_into("<H", p2, vpos, j)
            vpos += 2
    for r, f in enumerate(rows):
        at = f_off + 12 * r
        flags, desc, value = f["flags"], f["desc"], f["value"]
        if flags in BLOB_SIZES:
            v = 0 if value is None else place(bytes(value), True) - (at + 8)
        elif is_text(flags, desc):
            v = 0 if value == "" else place(value.encode("latin1") + b"\0", True) - (at + 8)
        else:
            v = value
        struct.pack_into("<IHBBI", p2, at, f["field_id"], desc, flags, f.get("vi", 0xFF), v & 0xFFFFFFFF)
    p2 += pool
    struct.pack_into("<I", p2, 4, len(p2))
    return bytes(p1) + bytes(p2)


def first_diff(a, b):
    for i in range(min(len(a), len(b))):
        if a[i] != b[i]:
            return i
    return None if len(a) == len(b) else min(len(a), len(b))


def cmd_check(args):
    total = exact = 0
    classes = {}
    for p in args.streams:
        _, items = zs.read_assets(p)
        for it in items:
            if it["meta"]["type"] != "SimGroup":
                continue
            total += 1
            data = it["payload"]
            try:
                g = read_group(data)
                again = write_group(g)
            except (ValueError, KeyError, IndexError) as e:
                print("  %s %s: read/write failed: %s" % (Path(p).name, it["meta"]["name"], e))
                continue
            ok = again == data
            exact += ok
            if ok:
                tid = {im["image_id"]: g["types"][im["type"]][0] for im in g["images"]}
                for r in g["records"]:
                    classes[tid[r["image_id"]]] = classes.get(tid[r["image_id"]], 0) + 1
            if not ok:
                d = first_diff(again, data)
                print("  %s %s: differs at 0x%X (len %d vs %d)" % (Path(p).name, it["meta"]["name"], d, len(again), len(data)))
    print("SimGroups: %d, byte exact: %d" % (total, exact))
    names = {sdbm(n): n for n in WATCH}
    print("records in byte exact groups:", ", ".join("%s %d" % (names[t], classes.get(t, 0)) for t in names))
    return 0 if exact == total else 1


# ---------------------------------------------------------------- logic groups from entity specs

def guid_blob(text):
    return struct.pack("<4I", *zs.guid_words(text))


def build_logic_group(identity, entities, enum_types):
    """entities: [{"guid", "image_id", "type": [id, word], "matrix", "spawn_flags",
    "fields": [...], "components": [{"image_id", "type", "fields"}]}]; a field is
    {"field_id", "flags", "value", "enum": [type id, word] or None} with values: text for
    16/17/enums, GUID text for 12, list of floats for 13/14/15, else a dword."""
    types, tindex = [], {}

    def tix(t):
        t = tuple(t)
        if t not in tindex:
            tindex[t] = len(types)
            types.append(t)
        return tindex[t]

    images, rows, records = [], [], []
    seen = set()
    for e in entities:
        for im in [e] + e.get("components", []):
            if im["image_id"] in seen:
                continue  # shared field-less component image
            seen.add(im["image_id"])
            ids = []
            for f in im["fields"]:
                flags, value = f["flags"], f["value"]
                desc = tix(f["enum"]) if f.get("enum") else 0xFFFF
                if flags == 12:
                    value = guid_blob(value)
                elif flags in (13, 14, 15):
                    n = BLOB_SIZES[flags] // 4
                    vals = list(value) + [0.0] * (n - len(value))
                    value = struct.pack("<%df" % n, *vals[:n])
                elif flags == 0 and isinstance(value, float):
                    value = struct.unpack("<I", struct.pack("<f", value))[0]
                ids.append(len(rows))
                rows.append({"field_id": f["field_id"], "desc": desc, "flags": flags, "vi": 0xFF, "value": value})
            images.append({"image_id": im["image_id"], "type": tix(im["type"]), "rows": ids})
        records.append({"guid": e["guid"], "image_id": e["image_id"], "spawn_flags": e.get("spawn_flags", 1),
                        "components": [c["image_id"] for c in e.get("components", [])],
                        "matrix": e.get("matrix"), "extra": None})
    g = {"identity": identity, "word30": 1, "types": types, "rows": rows, "images": images, "records": records}
    data = write_group(g)
    back = read_group(data)
    if write_group(back) != data or len(back["records"]) != len(records):
        raise ValueError("logic group does not read back")
    return data


# ---------------------------------------------------------------- translated DS1 zone -> logic group

# DS1 entity classes that only make sense with their asset; without a DS2 id for it they are left out
ASSET_FIELDS = {
    "DamageableProp": ["CMD_SetModel"], "ScriptableProp": ["CMD_SetModel"], "BreakableContainer": ["CMD_SetModel"],
    "StandardContainer": ["CMD_SetModel"], "DismemberableProp": ["CMD_SetModel"], "StandardDoor": ["CMD_SetModel"],
    "ExecuteVFX": ["CMD_SetVFXFile"], "PlaySound": ["CMD_SetAudioScriptFile", "CMD_SetAudioScript"],
    "PlayAudioStream": ["CMD_SetAudioStream"],
}
SKIP_CLASSES = {"ZoneRender": "the zone stream's root SimGroup already holds the ZoneRender"}
TEXT_KINDS = (16, 17, 10)
ZONERENDER_TYPE = 0x77A210A2


def sdbm_lower(text):
    v = 0
    for ch in text.lower():
        v = (v * 0x1003F + ord(ch)) & 0xFFFFFFFF
    return v


def asset_like(text):
    """DS1 resource ids repeat one word four times; entity GUIDs do not."""
    w = text.split("-")
    return len(w) == 4 and len(set(w)) == 1


def compose_matrix(t, offset):
    out = []
    for row, s in zip(t["rotation_matrix"], t["scale"]):
        out += [row[0] * s, row[1] * s, row[2] * s, 0.0]
    p = [t["position"][k] + offset[k] for k in range(3)]
    return out + p + [1.0]


def logic_entities(zone, classes, retail, offset, keep_assetless=False, min_conf=("high", "medium", "derived"),
                   asset_map=None, prop_notes=None, keep_guids=None):
    """Entity specs for build_logic_group plus a skip report."""
    words, enum_of, flags_of, comp_sets = (retail["type_words"], retail["field_enum"], retail["field_flags"],
                                           retail["component_sets"])
    level_alias = {}
    for name, c in classes.items():
        level_alias[name] = [set(l.get("aliases") or [l["class"]]) for l in c["levels"]]
    alias_class = {}
    for name in classes:
        alias_class[sdbm(name)] = name
    taken = set(retail.get("image_ids", ()))
    report = {"written": [], "skipped": [], "dropped_fields": [], "assets_left_out": [], "assets_mapped": []}
    asset_map, prop_notes = asset_map or {}, prop_notes or {}

    def new_image(guid, k):
        iid = zs.stream_hash(zs.guid_words(guid) + [0x4C4F4743 + k])  # "LOGC"
        while iid in taken:
            iid = (iid * 33 + 1) & 0xFFFFFFFF
        taken.add(iid)
        return iid

    shared = {}
    out = []
    for e in zone["entities"]:
        cls = e["ds2_class"]
        if keep_guids and e["guid"] in keep_guids:
            report["skipped"].append({"guid": e["guid"], "class": e["ds1_class"],
                                      "reason": "already in the root group as %s (kept as it is)" % keep_guids[e["guid"]]})
            continue
        if e["ds1_class"] in SKIP_CLASSES:
            report["skipped"].append({"guid": e["guid"], "class": e["ds1_class"], "reason": SKIP_CLASSES[e["ds1_class"]]})
            continue
        if not cls or cls not in classes:
            report["skipped"].append({"guid": e["guid"], "class": e["ds1_class"], "reason": "no DS2 class"})
            continue
        tid = sdbm(cls)
        if "%08X" % tid not in words:
            report["skipped"].append({"guid": e["guid"], "class": cls, "reason": "no retail type word for the class"})
            continue
        comp_types = [int(x, 16) for x in (comp_sets.get("%08X" % tid) or [[""]])[0][0].split()]
        comp_names = [alias_class.get(t) for t in comp_types]
        own = {"image": [], "comp": {t: [] for t in comp_types}}
        dropped, missing_assets = [], []
        synth = [c for c in e["components"] if c.get("synthesized")]
        for c in e["components"]:
            if synth and not c.get("synthesized") and c["ds2_level"] in ("TriggerBox", "TriggerFilter", "TriggerBase"):
                continue  # replaced by the derived TriggerPhysical fields
            lvl = c["ds2_level"]
            if not lvl or lvl == "(entity transform)":
                continue
            target = None
            if any(lvl in a for a in level_alias[cls]):
                target = own["image"]
            else:
                for t, n in zip(comp_types, comp_names):
                    if n and any(lvl in a for a in level_alias.get(n, [])):
                        target = own["comp"][t]
                        break
            for f in c["fields"]:
                fid = f["field_id"]
                if target is None:
                    dropped.append((f["cmd"], "level %s is not part of DS2 %s or its retail components" % (lvl, cls)))
                    continue
                if f["confidence"] not in min_conf:
                    dropped.append((f["cmd"], "low confidence mapping"))
                    continue
                fl = flags_of.get(fid, f["flags"])
                value = f["value"]
                enum = None
                if fl in (1, 5) and fid in enum_of:
                    t, w = enum_of[fid].split(":")
                    enum = (int(t, 16), int(w))
                    if not isinstance(value, str):
                        dropped.append((f["cmd"], "enum value %r has no DS2 name" % (value,)))
                        continue
                elif fl in (1, 5) and isinstance(value, str):
                    dropped.append((f["cmd"], "enum type unknown (field never seen as enum in retail)"))
                    continue
                if enum:
                    pass
                elif fl == 12:
                    if isinstance(value, str) and value.split("-")[0] in asset_map:
                        new = asset_map[value.split("-")[0]]
                        report["assets_mapped"].append({"guid": e["guid"], "cmd": f["cmd"], "ds1_id": value,
                                                        "ds2_guid": new["guid"], "resource": new["name"]})
                        value = new["guid"]
                    elif not isinstance(value, str) or asset_like(value) or "resource" in f.get("note", ""):
                        missing_assets.append((f["cmd"], value))
                        continue
                elif fl in (13, 14, 15):
                    if not isinstance(value, list):
                        dropped.append((f["cmd"], "no vector data"))
                        continue
                elif fl == 10 and isinstance(value, str):
                    # hashed name (bones): retail stores sdbm of the lower-case text inline
                    value = sdbm_lower(value)
                elif fl == 10 and isinstance(value, int) and f["cmd"].endswith("Text"):
                    # DS1 text ids are the same hash DS2 text fields store (ObjectiveEntry texts)
                    value &= 0xFFFFFFFF
                elif fl in TEXT_KINDS:
                    if fl == 10 or not isinstance(value, str):
                        dropped.append((f["cmd"], "flags %d needs a %s" % (fl, "hash" if fl == 10 else "text")))
                        continue
                elif isinstance(value, (str, list)) or value is None:
                    dropped.append((f["cmd"], "value %r does not fit flags %d" % (value, fl)))
                    continue
                elif fl == 0:
                    value = float(value)
                else:
                    value = int(value) & 0xFFFFFFFF
                target.append({"field_id": int(fid, 16), "flags": fl, "value": value, "enum": enum, "cmd": f["cmd"]})
        need = ASSET_FIELDS.get(e["ds1_class"], [])
        missing_need = [m for m in missing_assets if m[0] in need]
        if missing_need and not keep_assetless:
            report["skipped"].append({"guid": e["guid"], "class": cls,
                                      "reason": "asset not mapped to DS2: %s%s" % (
                                          ", ".join("%s %s" % m for m in missing_need),
                                          " (props converter: %s)" % prop_notes[e["guid"]] if e["guid"] in prop_notes else "")})
            report["assets_left_out"] += [{"guid": e["guid"], "cmd": m[0], "ds1_id": m[1]} for m in missing_assets]
            continue
        report["assets_left_out"] += [{"guid": e["guid"], "cmd": m[0], "ds1_id": m[1]} for m in missing_assets]
        report["dropped_fields"] += [{"guid": e["guid"], "class": cls, "cmd": d[0], "reason": d[1]} for d in dropped]
        comps = []
        for k, t in enumerate(comp_types):
            fields = own["comp"][t]
            tw = words.get("%08X" % t)
            if tw is None:
                continue
            if fields:
                comps.append({"image_id": new_image(e["guid"], k + 1), "type": (t, tw), "fields": fields})
            else:
                if t not in shared:
                    shared[t] = {"image_id": new_image("4C4F4743-00000000-00000000-%08X" % t, 0), "type": (t, tw), "fields": []}
                comps.append(shared[t])
        spec = {"guid": e["guid"], "image_id": new_image(e["guid"], 0), "type": (tid, words["%08X" % tid]),
                "matrix": compose_matrix(e["transform"], offset) if e.get("transform") else None,
                "spawn_flags": 1, "fields": own["image"], "components": comps}
        out.append(spec)
        report["written"].append({"guid": e["guid"], "class": cls, "ds1_class": e["ds1_class"], "name": e.get("name"),
                                  "fields": len(own["image"]) + sum(len(c["fields"]) for c in comps),
                                  "components": len(comps), "cmds": [f["cmd"] for f in own["image"]] +
                                  [f["cmd"] for c in comps for f in c["fields"]]})
    return out, report


def merge_groups(a, b, replace=False):
    """Group a with the images, rows and records of group b appended (identity of a). With replace,
    records of a that b also holds (same GUID) are dropped with the images only they used."""
    if a["identity"] != b["identity"]:
        raise ValueError("identities differ: %08X vs %08X" % (a["identity"], b["identity"]))
    if replace:
        newg = {r["guid"] for r in b["records"]}
        recs = [r for r in a["records"] if r["guid"] not in newg]
        used = {r["image_id"] for r in recs} | {c for r in recs for c in r["components"]}
        imgs = [im for im in a["images"] if im["image_id"] in used]
        keep = sorted({j for im in imgs for j in im["rows"]})
        remap = {j: k for k, j in enumerate(keep)}
        a = dict(a, records=recs, rows=[a["rows"][j] for j in keep],
                 images=[dict(im, rows=[remap[j] for j in im["rows"]]) for im in imgs])
    types = list(a["types"])
    tmap = {}
    for k, t in enumerate(b["types"]):
        if tuple(t) not in [tuple(x) for x in types]:
            types.append(tuple(t))
        tmap[k] = [tuple(x) for x in types].index(tuple(t))
    base = len(a["rows"])
    rows = list(a["rows"]) + [dict(r, desc=tmap[r["desc"]] if r["desc"] != 0xFFFF else 0xFFFF) for r in b["rows"]]
    have = {im["image_id"]: im for im in a["images"]}
    images = list(a["images"])

    def content(rows_, types_, im):
        out = []
        for j in im["rows"]:
            r = rows_[j]
            v = r["value"]
            out.append((r["field_id"], tuple(types_[r["desc"]]) if r["desc"] != 0xFFFF else None, r["flags"],
                        r.get("vi", 0xFF), bytes(v) if isinstance(v, (bytes, bytearray)) else v))
        return tuple(types_[im["type"]]), out

    for im in b["images"]:
        if im["image_id"] in have:
            # the same retail image another writer already put there (shared component images)
            old = have[im["image_id"]]
            if content(a["rows"], a["types"], old) != content(b["rows"], b["types"], im):
                raise ValueError("image id %08X collides with a different image" % im["image_id"])
            continue
        images.append(dict(im, type=tmap[im["type"]], rows=[base + j for j in im["rows"]]))
    g = dict(a, types=types, rows=rows, images=images, records=list(a["records"]) + list(b["records"]), p1_tail=b"")
    data = write_group(g)
    if write_group(read_group(data)) != data:
        raise ValueError("merged group does not read back")
    return data


def cmd_logic(args):
    zone = json.loads(Path(args.translated).read_text(encoding="utf-8"))
    classes = json.loads((Path(args.tables) / "ds2_class_attributes.json").read_text(encoding="utf-8"))
    retail = json.loads(Path(args.retail_types).read_text(encoding="utf-8"))
    retail["image_ids"] = zs.retail_image_ids()
    words = zs.guid_words(args.stream_guid)
    identity = zs.stream_hash(words)
    offset = [float(x) for x in args.offset.split(",")]
    asset_map, prop_notes = {}, {}
    if args.zone_manifest:
        # MetaModels the streaming agent converted: DS2 GUID word 3 keeps the DS1 id (also when renamed)
        man = json.loads(Path(args.zone_manifest).read_text(encoding="utf-8"))
        for r in man["resources"]:
            if r["type"] == "MetaModel" and r.get("guid"):
                w = r["guid"].split("-")
                asset_map[w[3]] = {"guid": r["guid"], "name": r["name"]}
    for path in args.asset_map or []:
        # extra DS1 id -> DS2 GUID maps, e.g. ds1_to_ds2_vfx.py <zone>_vfx_asset_map.json
        for key, v in json.loads(Path(path).read_text(encoding="utf-8")).items():
            asset_map[key.upper()] = {"guid": v["guid"], "name": v["name"]}
    if args.props_report:
        rep_ = json.loads(Path(args.props_report).read_text(encoding="utf-8"))
        for item in rep_.get("skipped", []):
            prop_notes[item["guid"]] = "skipped, %s: %s" % (item["why"], ", ".join(item["resources"]))
        for item in rep_.get("interactive", []):
            prop_notes[item["guid"]] = "interactive, not converted (%s): %s" % (item["why"], ", ".join(item["resources"]))
    keep = {}
    if args.merge_root:
        # records other tools already wrote into the root (doors, slashers) stay; static placements may be replaced
        _, items = zs.read_assets(args.merge_root)
        rg = read_group([it for it in items if it["meta"]["type"] == "SimGroup"][0]["payload"])
        tid = {im["image_id"]: rg["types"][im["type"]][0] for im in rg["images"]}
        keep = {r["guid"]: "%08X" % tid[r["image_id"]] for r in rg["records"] if tid[r["image_id"]] != ZONERENDER_TYPE}
        # record types the caller rewrites on purpose (e.g. EC96DFCB StandardDoor with new stream sets)
        replace = {t.upper() for t in args.replace_type or []}
        keep = {g: t for g, t in keep.items() if t not in replace}
    ents, report = logic_entities(zone, classes, retail, offset, args.keep_assetless,
                                  asset_map=asset_map, prop_notes=prop_notes, keep_guids=keep)
    data = build_logic_group(identity, ents, None)
    out = Path(args.output)
    for g in (Path(r"W:/SteamLibrary/steamapps/common/Dead Space"), zs.GAME_DIR if hasattr(zs, "GAME_DIR") else None):
        if g and str(out.resolve()).lower().startswith(str(g.resolve()).lower()):
            raise SystemExit("refusing to write into a game folder")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data)
    stem = args.stream.split("\\")[-1]
    entry = {"type": "SimGroup", "name": stem + "_logic", "path": args.stream + "\\" + stem + "_logic.simgroup.bin",
             "payload": str(out), "size": len(data), "guid": "00000000-00000000-00000000-00000000",
             "shdr_words": {"w4": "%08X" % zs.TYPES["SimGroup"][0], "align": zs.TYPES["SimGroup"][1],
                            "type_id": "%08X" % zs.TYPES["SimGroup"][2]},
             "identity": "%08X" % identity}
    report["manifest_entry"] = entry
    if args.merge_root:
        # retail zone streams carry a single SimGroup, so also offer the root group with the logic appended
        _, items = zs.read_assets(args.merge_root)
        roots = [it for it in items if it["meta"]["type"] == "SimGroup"]
        if len(roots) != 1:
            raise SystemExit("%s: expected one SimGroup, found %d" % (args.merge_root, len(roots)))
        root = read_group(roots[0]["payload"])
        newg = {e["guid"] for e in ents}
        report["root_records_replaced"] = [r["guid"] for r in root["records"] if r["guid"] in newg]
        merged = merge_groups(root, read_group(data), replace=True)
        mout = Path(args.root_output) if args.root_output else             out.with_name(out.stem.replace("_logic", "") + "_root_with_logic.SimGroup")
        mout.write_bytes(merged)
        report["merged_root"] = {"payload": str(mout), "size": len(merged), "from": str(args.merge_root),
                                 "records": len(read_group(merged)["records"])}
    # GUID fields naming entities this group does not hold (skipped props, DS1 globals)
    written = {e["guid"] for e in ents}
    report["dangling_refs"] = [{"guid": e["guid"], "cmd": f["cmd"], "target": f["value"]}
                               for e in ents for im in [e] + e["components"] for f in im["fields"]
                               if f["flags"] == 12 and f["value"] not in written
                               and f["value"] not in {a["ds2_guid"] for a in report["assets_mapped"]}]
    report["summary"] = {"records": len(ents), "bytes": len(data), "identity": "%08X" % identity,
                         "skipped": len(report["skipped"]), "dropped_fields": len(report["dropped_fields"]),
                         "assets_left_out": len(report["assets_left_out"]),
                         "assets_mapped": len(report["assets_mapped"])}
    Path(args.manifest).write_bytes(json.dumps(report, indent=1).encode("utf-8"))
    print(json.dumps(report["summary"]))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("check")
    p.add_argument("streams", nargs="+")
    p = sub.add_parser("logic")
    p.add_argument("translated", help="ds1_to_ds2_entities.py translate output (run with --trigger-physical)")
    p.add_argument("-o", "--output", required=True)
    p.add_argument("--manifest", required=True, help="report plus the packer manifest entry")
    p.add_argument("--tables", required=True, help="folder with ds2_class_attributes.json")
    p.add_argument("--retail-types", required=True, help="type words, enum types, field flags from retail groups")
    p.add_argument("--stream", required=True, help="zone stream request name")
    p.add_argument("--stream-guid", required=True, help="zone stream GUID (group identity = its hash)")
    p.add_argument("--offset", default="0,0,0", help="added to every position")
    p.add_argument("--keep-assetless", action="store_true", help="also write entities whose asset is unmapped")
    p.add_argument("--merge-root", help="built zone .str whose root SimGroup gets the logic records appended")
    p.add_argument("--root-output", help="where the merged root goes (default next to -o)")
    p.add_argument("--zone-manifest", help="zone manifest with converted MetaModels (DS1 id in GUID word 3)")
    p.add_argument("--props-report", help="streaming props/<zone>/report.json, for skip reasons")
    p.add_argument("--replace-type", action="append", help="root record type id (hex) that may be replaced by GUID")
    p.add_argument("--asset-map", action="append", help="JSON {DS1 id word: {guid, name}} (repeatable)")
    args = ap.parse_args()
    return {"check": cmd_check, "logic": cmd_logic}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
