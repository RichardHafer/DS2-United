"""Spawn parts of DS2 MetaModels and the child records they need.

A MetaModel part of class 8 (word +0x22 of the 0x24 byte entries at header +0x48, count u16 at +0x62)
spawns an entity: lockbox debris, the plasma cutter clip. When a record using the model is created, the
part ctor (0x007BA290) looks up the record whose GUID is the owner's GUID with words 0/1 hashed with the
part counter (0x007B9E80) and reads its transform. Without that record the zone load crashes at
0x007B9F50. Retail keeps these child records (ScriptableProps, spawn flags 0) in the owner's own group;
every ch08 record with N spawn parts has children 0..N-1 there, always before the owner. The loader
creates and registers (0x0201C0A0, keyed by stream hash) the records in group order, so a child listed
after its owner is not registered yet when the owner's part asks for it (crash 9240, 29.11.).

  python -I ds2_spawn_parts.py check LEVEL_DIR_OR_STREAM... [--models STREAM...] [--json OUT]
"""
import argparse
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

SPAWN_PART = 8
SET_MODEL = sw.sdbm("CMD_SetModel")
GLOBAL_ASSETS = Path(r"D:/SteamLibrary/steamapps/common/Dead Space 2/work/ds2dat10/global_assets/global_assets.str")


def gtext(words):
    return "%08X-%08X-%08X-%08X" % tuple(words)


def child_guid(guid, idx):
    """GUID of the record spawn part idx of the owner guid reads (0x007B9E80)."""
    w = zs.guid_words(guid)
    a, c = (w[0] * 0x1003F) & 0xFFFFFFFF, (w[1] * 0x1003F) & 0xFFFFFFFF
    e = idx
    s = e & 0xFF
    a, c = (a + s) & 0xFFFFFFFF, (c + s) & 0xFFFFFFFF
    while e > s:
        a, c = (a * 0x1003F) & 0xFFFFFFFF, (c * 0x1003F) & 0xFFFFFFFF
        e >>= 8
        s = e & 0xFF
        a, c = (a + s) & 0xFFFFFFFF, (c + s) & 0xFFFFFFFF
    # word 0 keeps its top byte
    return gtext([(w[0] & 0xFF000000) | (a & 0xFFFFFF), c, w[2], w[3]])


def _cstr(d, o):
    if not 0 <= o < len(d):
        return ""
    end = d.find(b"\0", o)
    return d[o:end if end >= 0 else len(d)].decode("latin-1")


def spawn_parts(mm):
    """[(entry index, part name, label)] of the class 8 entries of a MetaModel payload."""
    d = bytes(mm)
    if d[:4] != b"ldMM" or len(d) < 0x64:
        return []
    off, n = struct.unpack_from("<I", d, 0x48)[0], struct.unpack_from("<H", d, 0x62)[0]
    out = []
    for i in range(n):
        at = off + 0x24 * i
        if at + 0x24 > len(d):
            break
        if struct.unpack_from("<H", d, at + 0x22)[0] == SPAWN_PART:
            name_at, label_at = struct.unpack_from("<II", d, at + 4)
            out.append((i, _cstr(d, name_at), _cstr(d, label_at)))
    return out


def record_model(g, rec):
    """CMD_SetModel GUID text of a record's main image, or None."""
    im = next(x for x in g["images"] if x["image_id"] == rec["image_id"])
    for j in im["rows"]:
        f = g["rows"][j]
        if f["field_id"] == SET_MODEL and isinstance(f["value"], (bytes, bytearray)) and len(f["value"]) == 16:
            return gtext(struct.unpack("<4I", bytes(f["value"])))
    return None


def children(g, guid, n=64):
    """[(idx, record)] of the spawn children of guid present in group g."""
    by = {r["guid"]: r for r in g["records"]}
    return [(i, by[child_guid(guid, i)]) for i in range(n) if child_guid(guid, i) in by]


def children_first(records, depth=64):
    """Records reordered so every spawn child comes right before its owner (retail order); records that
    already come first stay where they are."""
    by = {r["guid"]: r for r in records}
    kids = {r["guid"]: [child_guid(r["guid"], i) for i in range(depth) if child_guid(r["guid"], i) in by]
            for r in records}
    out, done = [], set()

    def emit(r, stack=()):
        if r["guid"] in done or r["guid"] in stack:
            return
        for c in kids[r["guid"]]:
            emit(by[c], stack + (r["guid"],))
        done.add(r["guid"])
        out.append(r)

    for r in records:
        emit(r)
    return out


def retail_parent(g, model, n):
    """A record of group g using model whose children 0..n-1 are all there, or None."""
    for r in g["records"]:
        if record_model(g, r) == model and [i for i, _ in children(g, r["guid"], n)] == list(range(n)):
            return r
    return None


def relative(child_m, parent_m, our_m):
    """Child placed relative to our owner as it was to the retail owner (row vectors). An unplaced
    retail owner (spawn prototype) counts as identity."""
    import numpy as np
    a = np.array(child_m, dtype=np.float64).reshape(4, 4)
    b = np.eye(4) if parent_m is None else np.array(parent_m, dtype=np.float64).reshape(4, 4)
    c = np.eye(4) if our_m is None else np.array(our_m, dtype=np.float64).reshape(4, 4)
    return [float(x) for x in (a @ np.linalg.inv(b) @ c).reshape(16)]


def new_group(identity):
    return {"identity": identity, "word30": 1, "types": [], "rows": [], "images": [], "records": [], "p1_tail": b""}


def clone_children(src_g, parent, new_guid, our_m, into, skip_images=()):
    """Append the retail children of parent, re-keyed to new_guid, to the group dict into. Images keep
    their retail ids (unchanged copies); ids in into or skip_images are not copied again. Returns
    the GUID texts the copied images name, for the caller's asset closure."""
    ims = {x["image_id"]: x for x in src_g["images"]}
    types, rows, images = into["types"], into["rows"], into["images"]
    have = {im["image_id"] for im in images} | set(skip_images)
    refs = []

    def tix(t):
        t = tuple(t)
        if t not in types:
            types.append(t)
        return types.index(t)

    def copy(iid):
        if iid in have:
            return iid
        have.add(iid)
        im = ims[iid]
        base = len(rows)
        for j in im["rows"]:
            f = dict(src_g["rows"][j])
            if f["desc"] != 0xFFFF:
                f["desc"] = tix(src_g["types"][f["desc"]])
            if f["flags"] == 12 and isinstance(f["value"], (bytes, bytearray)) and len(f["value"]) == 16:
                refs.append(gtext(struct.unpack("<4I", bytes(f["value"]))))
            rows.append(f)
        images.append({"image_id": iid, "type": tix(src_g["types"][im["type"]]),
                       "rows": list(range(base, base + len(im["rows"])))})
        return iid

    for idx, ch in children(src_g, parent["guid"]):
        m = None if ch["matrix"] is None else relative(ch["matrix"], parent["matrix"], our_m)
        mid = copy(ch["image_id"])
        comps = [copy(c) for c in ch["components"]]
        into["records"].append({"guid": child_guid(new_guid, idx), "image_id": mid, "spawn_flags": ch["spawn_flags"],
                                "components": comps, "matrix": m, "matrix_raw": None, "extra": ch.get("extra")})
    return refs


class RetailOwners:
    """Retail records that use a model together with all its spawn children, found through the
    entity catalog (CMD_SetModel) and read from their zone stream."""

    def __init__(self, work=Path(r"D:/SteamLibrary/steamapps/common/Dead Space 2/work"),
                 catalog=HERE.parent / "analysis/catalog/entities.jsonl"):
        self.work, self.catalog = Path(work), Path(catalog)
        self.users = None
        self.groups = {}
        self.found = {}

    def _index(self):
        self.users = {}
        key = '"name": "CMD_SetModel", "guid_candidate": "'
        with open(self.catalog, encoding="utf-8") as fh:
            for line in fh:
                k = line.find(key)
                if k < 0:
                    continue
                model = line[k + len(key):k + len(key) + 35]
                a = line.find('"archive": "')
                arc = line[a + 12:line.index('"', a + 12)].replace("\\\\", "/")
                self.users.setdefault(model, [])
                if arc not in self.users[model]:
                    self.users[model].append(arc)

    def group(self, arc):
        if arc not in self.groups:
            g = None
            p = self.work / arc
            if p.exists():
                _, items = zs.read_assets(str(p))
                sg = [it for it in items if it["meta"]["type"] == "SimGroup"]
                g = sw.read_group(bytes(sg[0]["payload"])) if sg else None
            if len(self.groups) > 12:
                self.groups.pop(next(iter(self.groups)))
            self.groups[arc] = g
        return self.groups[arc]

    def find(self, model, n, prefer=()):
        """(archive, group, owner record) or None."""
        if model in self.found:
            return self.found[model]
        if self.users is None:
            self._index()
        arcs = sorted(self.users.get(model, []), key=lambda a: (0 if any(x in a for x in prefer) else 1, len(a), a))
        hit = None
        for arc in arcs:
            g = self.group(arc)
            if g is None:
                continue
            r = retail_parent(g, model, n)
            if r is not None:
                hit = (arc, g, r)
                break
        self.found[model] = hit
        return hit


# ---------------------------------------------------------------- check

def stream_parts(path):
    """(MetaModels {guid: (name, spawn parts)}, SimGroup or None) of a stream."""
    _, items = zs.read_assets(str(path))
    mm, g = {}, None
    for it in items:
        t = it["meta"]["type"]
        if t == "MetaModel":
            mm[gtext(struct.unpack_from("<4I", bytes(it["shdr"]), 16))] = (it["meta"]["name"], spawn_parts(it["payload"]))
        elif t == "SimGroup" and g is None:
            g = sw.read_group(bytes(it["payload"]))
    return mm, g


def check(paths, model_streams=()):
    """Every record whose model has spawn parts must have children 0..n-1 in its own group."""
    files = []
    for p in map(Path, paths):
        files += sorted(p.rglob("*.str")) if p.is_dir() else [p]
    models, groups = {}, {}
    for f in list(files) + [Path(x) for x in model_streams]:
        mm, g = stream_parts(f)
        for k, v in mm.items():
            models.setdefault(k, v)
        if f in files and g is not None:
            groups[f] = g
    out = {"streams": len(groups), "records": 0, "owners": 0, "children_ok": 0, "unresolved_models": 0,
           "missing": [], "child_after_owner": [], "child_models_unresolved": []}
    for f, g in groups.items():
        by = {r["guid"]: r for r in g["records"]}
        pos = {r["guid"]: k for k, r in enumerate(g["records"])}
        for r in g["records"]:
            out["records"] += 1
            m = record_model(g, r)
            if m is None:
                continue
            if m not in models:
                out["unresolved_models"] += 1
                continue
            name, parts = models[m]
            if not parts:
                continue
            out["owners"] += 1
            for idx, (entry, pname, label) in enumerate(parts):
                cg = child_guid(r["guid"], idx)
                if cg not in by:
                    out["missing"].append({"stream": f.name, "owner": r["guid"], "model": name, "part": idx,
                                           "label": label, "child": cg})
                    continue
                if pos[cg] > pos[r["guid"]]:
                    out["child_after_owner"].append({"stream": f.name, "owner": r["guid"], "owner_index": pos[r["guid"]],
                                                     "child": cg, "child_index": pos[cg]})
                    continue
                out["children_ok"] += 1
                cm = record_model(g, by[cg])
                if cm is not None and cm not in models:
                    out["child_models_unresolved"].append({"stream": f.name, "child": cg, "model": cm})
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("check")
    p.add_argument("paths", nargs="+", help="level folder(s) or streams; all of them form the load set")
    p.add_argument("--models", nargs="*", default=[str(GLOBAL_ASSETS)], help="extra streams that only supply MetaModels")
    p.add_argument("--json")
    a = ap.parse_args()
    r = check(a.paths, a.models)
    if a.json:
        Path(a.json).write_bytes(json.dumps(r, indent=1).encode("utf-8"))
    for x in r["missing"][:40]:
        print("MISSING %(stream)s owner %(owner)s (%(model)s) part %(part)d %(label)s -> %(child)s" % x)
    for x in r["child_after_owner"][:40]:
        print("CHILD AFTER OWNER %(stream)s owner %(owner)s #%(owner_index)d child %(child)s #%(child_index)d" % x)
    for x in r["child_models_unresolved"][:20]:
        print("CHILD MODEL NOT LOADED %(stream)s %(child)s model %(model)s" % x)
    print("spawn parts: %d streams, %d records, %d owners, %d children ok, %d missing, %d after their owner, "
          "%d child models unresolved, "
          "%d records with a model outside the load set" % (r["streams"], r["records"], r["owners"], r["children_ok"],
                                                             len(r["missing"]), len(r["child_after_owner"]), len(r["child_models_unresolved"]),
                                                             r["unresolved_models"]))
    return 1 if r["missing"] or r["child_after_owner"] or r["child_models_unresolved"] else 0


if __name__ == "__main__":
    sys.exit(main())
