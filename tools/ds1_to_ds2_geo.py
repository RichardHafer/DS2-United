"""Convert Dead Space 1 (PC) zone render resources to Dead Space 2 (PC) resources.

Covers the static zone Mesh (DS1 "MGAE" 0x21 -> DS2 "MGAE" 50 Mesh + MeshVolatile), its Materials (0x0AA0DEED
version 16 -> 19) and textures (tg4h version 3 -> 4, tg4d unchanged). Collision, navigation, SimGroups and
archive packing are out of scope.

Both games use the same "3slo" stream set container, so archives are read with ds2str.StreamSet.

DS2 static Mesh 50, as read from retail zone meshes (write_v50 rebuilds them byte for byte):
- header: +0x04 50, +0x08 3, +0x0C Mesh + MeshVolatile size, +0x10 sphere, +0x20 strings, +0x34 sub-meshes,
  +0x3C six u16 (2p, p, 2p, p, 0, 0), +0x48/+0x4C fixups, +0x50 sub-meshes (0xC0 each), +0x54 boxes (0x80),
  +0x68 vertex descriptors (two per pool), +0x6C index descriptors, +0x78/+0x7C runtime tables, +0x9C Mesh size;
- sub-mesh: +0x04 (2, 2, 0xFF, family), +0x08 flags, +0x0C material key, +0x10 sphere, +0x20 box,
  +0x24 (0xFF, 0, 12, stride), +0x28 0xFFFE0000 | layer, +0x30 index count, +0x34 first index, +0x38 u16 vertex
  count, +0x3A u16 first vertex, +0x3C u16 primitive, +0x3E u16 index count, +0x40 u16 min/max index,
  +0x60 pool, +0x64/+0x6C descriptor indices, +0x84 positions, +0x88 indices, +0x8C cell grid,
  +0xAC u16 0 and u16 list index count (3 x non-degenerate triangles), +0xB0 four 1.0;
- the attribute stream (descriptor flag 2) lives in the MeshVolatile; its pointer is Mesh size + offset.
  The MeshVolatile resource id is the bitwise NOT of the Mesh id.
Vertex records are byte-identical to DS1; only the family numbers differ (DS1 0/1/2 = DS2 0/2/6).

usage:
  python tools/ds1_to_ds2_geo.py roundtrip DS2_DUMP_DIR ...      retail Mesh/MeshVolatile/Material byte check
  python tools/ds1_to_ds2_geo.py templates TEMPLATE_DIR             one DS2 Material per shader signature
  python tools/ds1_to_ds2_geo.py convert ZONE.str OUT_DIR [--chapter STR ...] [--template-dir DIR]
  python tools/ds1_to_ds2_geo.py batch OUT_ROOT ZONE.str ... [--template-dir DIR]
  python tools/ds1_to_ds2_geo.py check OUT_DIR                   decode the output independently
  python tools/ds1_to_ds2_geo.py refresh OUT_DIR NEW_DIR --template-dir DIR   rebuild Materials, mark overlays
  python tools/ds1_to_ds2_geo.py dump ARCHIVE.str OUT_DIR [--types Mesh,MeshVolatile]
"""
import argparse
import json
import re
import struct
import sys
import zlib
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from ds2_paths import MODDING_TOOLS, WORK  # noqa: E402

sys.path.insert(0, str(MODDING_TOOLS))
import ds2str  # noqa: E402

DS1_TOOLS = HERE.parents[1] / "tools"

MESH, VOLATILE, MATERIAL, TG4H, TG4D, METAMODEL = (0x01961BED, 0xE2BA6D49, 0x59490267, 0x4802E0A7, 0x4802E0A3,
                                                    0xF3F21004)
SHDR_MESH, SHDR_VOLATILE = 0x38B2B8D2, 0x67A6002E
FAMILY_DS1_TO_DS2 = {0: 0, 1: 2, 2: 6}
STRIDE_DS2 = {0: 0x1C, 2: 0x14, 6: 0x10}


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def u16(d, o):
    return struct.unpack_from("<H", d, o)[0]


def cstr(d, o):
    return d[o:d.index(b"\0", o)].decode("latin1")


def align(x, a):
    return (x + a - 1) & ~(a - 1)


def crc_lower(text):
    return zlib.crc32(text.lower().encode("latin1")) & 0xFFFFFFFF


# ---------------------------------------------------------------- archives

def read_archive(path, types=None):
    """Resources of a stream set: dicts with name, path, type, the eight SHDR words and the payload
    (payloads only for the given types when types is set)."""
    s = ds2str.StreamSet(str(path))
    out, cur, chunks = [], None, []

    def flush():
        if cur is not None and (types is None or cur["type"] in types):
            cur["data"] = s.asset_payload(chunks, cur["size"])
            out.append(cur)

    for _, _, body in s.chunks():
        inner = s.tag(body[:4])
        if inner == b"SHDR":
            flush()
            names = body[36:].split(b"\0")
            words = struct.unpack_from(s.end + "8I", body, 4)
            cur = {"name": names[0].decode("latin1"), "path": names[1].decode("latin1"),
                   "type": names[2].decode("latin1"), "words": list(words), "rid": words[3], "size": words[7]}
            chunks = []
        elif inner in (b"Rpak", b"SDAT", b"LZXD"):
            chunks.append(body)
    flush()
    return out


def safe_name(text):
    return re.sub(r"[^A-Za-z0-9_.-]", "_", text)[:80]


# ---------------------------------------------------------------- DS2 Mesh 50

class FormatError(Exception):
    pass


def nondegenerate(idx):
    a, b, c = idx[:-2], idx[1:-1], idx[2:]
    return int(np.count_nonzero((a != b) & (b != c) & (a != c)))


def read_v50(mesh, vol):
    """Static DS2 Mesh + MeshVolatile -> model for write_v50()."""
    d = mesh
    if d[:4] != b"MGAE" or u32(d, 4) != 50:
        raise FormatError("not a DS2 Mesh 50")
    if u32(d, 0x38):
        raise FormatError("skinned mesh")
    msize = u32(d, 0x9C)
    if msize != len(d) or u32(d, 0x0C) != len(d) + len(vol):
        raise FormatError("size fields %#x/%#x vs %#x+%#x" % (u32(d, 0x0C), msize, len(d), len(vol)))
    descs = [struct.unpack_from("<IIHBBI", d, o) for o in range(u32(d, 0x68), u32(d, 0x6C), 0x10)]
    p = len(descs) // 2
    if struct.unpack_from("<6H", d, 0x3C) != (2 * p, p, 2 * p, p, 0, 0):
        raise FormatError("buffer counts %r" % (struct.unpack_from("<6H", d, 0x3C),))
    pools = []
    for k in range(p):
        size, count, stride, fam, kind, off = descs[2 * k]
        asize, acount, astride, afam, akind, aoff = descs[2 * k + 1]
        if (stride, kind, akind, count) != (12, 0, 2, acount) or fam != afam or aoff < msize:
            raise FormatError("pool %d descriptors" % k)
        ib = struct.unpack_from("<IIII", d, u32(d, 0x6C) + 0x10 * k)
        pools.append({"family": fam, "positions": d[off:off + size], "attributes": vol[aoff - msize:aoff - msize + asize],
                      "attr_at": aoff - msize, "count": count, "stride": astride, "ib_word": ib[2],
                      "indices": d[ib[3]:ib[3] + ib[0]]})
    subs = []
    for i in range(u32(d, 0x34)):
        s = u32(d, 0x50) + 0xC0 * i
        n_idx, first = struct.unpack_from("<II", d, s + 0x30)
        vcount, vbase, prim, n16, lo, hi = struct.unpack_from("<6H", d, s + 0x38)
        pool = u32(d, s + 0x60)
        grid = u32(d, s + 0x8C)
        subs.append({"name": cstr(d, u32(d, s)), "head": d[s + 4:s + 8], "flags": u32(d, s + 8),
                     "material": u32(d, s + 0xC), "sphere": d[s + 0x10:s + 0x20],
                     "box": d[u32(d, s + 0x20):u32(d, s + 0x20) + 0x80], "w24": d[s + 0x24:s + 0x28],
                     "w28": u32(d, s + 0x28), "w2c": u32(d, s + 0x2C), "n_idx": n_idx, "first": first, "vcount": vcount, "vbase": vbase,
                     "prim": prim, "n16": n16, "lo": lo, "hi": hi, "pool": pool,
                     "slots": struct.unpack_from("<iiiii", d, s + 0x60), "wac": u32(d, s + 0xAC),
                     "indices": d[u32(d, s + 0x88):u32(d, s + 0x88) + 2 * n_idx],
                     "grid": d[grid:grid + grid_size(d, grid)] if grid else b""})
    return {"name": cstr(d, u32(d, 0x20)), "sphere": d[0x10:0x20], "aabb": d[0xC0:0xE0], "pools": pools,
            "subs": subs, "vol_size": len(vol)}


def grid_size(d, at):
    """Cell grid (same layout as DS1): three vec4, five u16 (dims, entry count, cell count), entries, cell starts."""
    nx, ny, nz, entries, cells = struct.unpack_from("<5H", d, at + 0x30)
    return 0x3A + 2 * entries + 2 * (cells + 1)


def write_v50(model):
    """(Mesh, MeshVolatile) bytes in the retail DS2 layout."""
    subs, pools = model["subs"], model["pools"]
    n, p = len(subs), len(pools)
    table_a = 0x100
    table_b = table_a + 0x80 * p
    sub_at = align(table_b + 0x40 * p, 0x80)
    box_at = align(sub_at + 0xC0 * n, 0x80)
    desc_at = box_at + 0x80 * n
    ib_desc = desc_at + 0x20 * p
    pos = align(ib_desc + 0x10 * p, 0x80)
    pos_at = []
    for pl in pools:
        pos_at.append(pos)
        pos = align(pos + len(pl["positions"]), 0x80)
    seg_at = []
    for k, pl in enumerate(pools):
        seg_at.append(pos)
        pos = align(pos + len(pl["indices"]), 0x80) if k + 1 < p else pos + len(pl["indices"])
    grid_at = []
    for s in subs:
        pos = align(pos, 0x10)
        grid_at.append(pos if s["grid"] else 0)
        pos += len(s["grid"])
    str_at = align(pos, 0x80)
    # each distinct name is stored once
    strings = bytearray(model["name"].encode("latin1") + b"\0")
    seen = {model["name"]: 0}
    name_at = []
    for s in subs:
        if s["name"] not in seen:
            seen[s["name"]] = len(strings)
            strings += s["name"].encode("latin1") + b"\0"
        name_at.append(str_at + seen[s["name"]])
    fix_at = align(str_at + len(strings), 0x10)
    out = bytearray(fix_at)
    fixups = []

    def ptr(field, target):
        struct.pack_into("<I", out, field, target)
        fixups.append((field, target))

    # attribute streams go to the MeshVolatile
    vol = bytearray()
    attr_at = []
    for pl in pools:
        at = pl.get("attr_at", len(vol))
        vol += bytes(max(0, at - len(vol)))
        attr_at.append(at)
        vol[at:at + len(pl["attributes"])] = pl["attributes"]
    vol += bytes(max(model.get("vol_size", align(len(vol), 0x80)), len(vol)) - len(vol))

    struct.pack_into("<4sII", out, 0, b"MGAE", 50, 3)
    out[0x10:0x20] = model["sphere"]
    out[0xC0:0xE0] = model["aabb"] if "aabb" in model else mesh_aabb(pools)
    ptr(0x20, str_at)
    struct.pack_into("<I", out, 0x24, 0x10)
    struct.pack_into("<I", out, 0x34, n)
    struct.pack_into("<6H", out, 0x3C, 2 * p, p, 2 * p, p, 0, 0)
    ptr(0x4C, fix_at)
    ptr(0x50, sub_at)
    ptr(0x54, box_at)
    ptr(0x68, desc_at)
    ptr(0x6C, ib_desc)
    ptr(0x78, table_a)
    ptr(0x7C, table_b)
    n_fix = 8 + 5 * n + 3 * p
    msize = align(fix_at + 8 * n_fix, 0x80)
    for i, s in enumerate(subs):
        o = sub_at + 0xC0 * i
        k = s["pool"]
        ptr(o, name_at[i])
        out[o + 4:o + 8] = s["head"]
        struct.pack_into("<II", out, o + 8, s["flags"], s["material"])
        out[o + 0x10:o + 0x20] = s["sphere"]
        ptr(o + 0x20, box_at + 0x80 * i)
        out[o + 0x24:o + 0x28] = s["w24"]
        struct.pack_into("<II", out, o + 0x28, s["w28"], s.get("w2c", 0))
        struct.pack_into("<II6H", out, o + 0x30, s["n_idx"], s["first"], s["vcount"], s["vbase"], s["prim"],
                         s["n16"], s["lo"], s["hi"])
        struct.pack_into("<iiiii", out, o + 0x60, *s["slots"])
        ptr(o + 0x84, pos_at[k] + 12 * s["vbase"])
        ptr(o + 0x88, seg_at[k] + 2 * s["first"])
        if s["grid"]:
            ptr(o + 0x8C, grid_at[i])
        struct.pack_into("<I4f", out, o + 0xAC, s["wac"], 1, 1, 1, 1)
        out[box_at + 0x80 * i:box_at + 0x80 * i + 0x80] = s["box"]
        if s["grid"]:
            out[grid_at[i]:grid_at[i] + len(s["grid"])] = s["grid"]
    for k, pl in enumerate(pools):
        d0, d1 = desc_at + 0x20 * k, desc_at + 0x20 * k + 0x10
        struct.pack_into("<IIHBB", out, d0, len(pl["positions"]), pl["count"], 12, pl["family"], 0)
        ptr(d0 + 12, pos_at[k])
        struct.pack_into("<IIHBB", out, d1, len(pl["attributes"]), pl["count"], pl["stride"], pl["family"], 2)
        ptr(d1 + 12, msize + attr_at[k])
        out[pos_at[k]:pos_at[k] + len(pl["positions"])] = pl["positions"]
        struct.pack_into("<III", out, ib_desc + 0x10 * k, len(pl["indices"]), len(pl["indices"]) // 2, pl["ib_word"])
        ptr(ib_desc + 0x10 * k + 12, seg_at[k])
        out[seg_at[k]:seg_at[k] + len(pl["indices"])] = pl["indices"]
    out[str_at:str_at + len(strings)] = strings
    fixups.sort()
    if len(fixups) != n_fix:
        n_fix = len(fixups)
        msize = align(fix_at + 8 * n_fix, 0x80)
        raise FormatError("fixup count %d (sub-meshes without grid are not handled)" % n_fix)
    for field, target in fixups:
        out += struct.pack("<II", field, target)
    out += bytes(msize - len(out))
    struct.pack_into("<I", out, 0x48, n_fix)
    struct.pack_into("<I", out, 0x9C, msize)
    struct.pack_into("<I", out, 0x0C, msize + len(vol))
    return bytes(out), bytes(vol)


def mesh_aabb(pools):
    """Header +0xC0/+0xD0: min and max over all positions (w = 0)."""
    p = np.concatenate([np.frombuffer(pl["positions"], "<f4").reshape(-1, 3) for pl in pools])
    return struct.pack("<4f4f", *p.min(0), 0, *p.max(0), 0)


def decode_v50(mesh, vol):
    """Independent geometry decode: per sub-mesh positions, attribute records and triangles, straight from the
    pointers and descriptors (no use of read_v50)."""
    d = mesh
    msize = u32(d, 0x9C)
    descs = [struct.unpack_from("<IIHBBI", d, o) for o in range(u32(d, 0x68), u32(d, 0x6C), 0x10)]
    out = []
    for i in range(u32(d, 0x34)):
        s = u32(d, 0x50) + 0xC0 * i
        n_idx = u32(d, s + 0x30)
        vcount, vbase, prim = struct.unpack_from("<3H", d, s + 0x38)
        fam = d[s + 7]
        pd, ad = descs[u32(d, s + 0x64)], descs[u32(d, s + 0x6C)]
        if ad[3] != fam or ad[2] != STRIDE_DS2.get(fam) or d[s + 0x27] != ad[2]:
            raise FormatError("sub %d: family %d stride %d" % (i, fam, ad[2]))
        if u32(d, s + 0x84) != pd[5] + 12 * vbase:
            raise FormatError("sub %d: position pointer" % i)
        pos = np.frombuffer(d, "<f4", 3 * vcount, u32(d, s + 0x84)).reshape(-1, 3)
        rec = np.frombuffer(vol, np.uint8, ad[2] * vcount, ad[5] - msize + ad[2] * vbase).reshape(vcount, ad[2])
        idx = np.frombuffer(d, "<u2", n_idx, u32(d, s + 0x88)).astype(np.int64)
        if len(idx) and (idx.min() < vbase or idx.max() >= vbase + vcount):
            raise FormatError("sub %d: index range" % i)
        loc = idx - vbase
        if prim == 5:
            tris = [(loc[k], loc[k + 1], loc[k + 2]) if k % 2 == 0 else (loc[k], loc[k + 2], loc[k + 1])
                    for k in range(len(loc) - 2)]
            tris = np.array([t for t in tris if len(set(t)) == 3], np.int64).reshape(-1, 3)
        elif prim == 4:
            tris = loc[:len(loc) // 3 * 3].reshape(-1, 3)
        else:
            raise FormatError("sub %d: primitive %d" % (i, prim))
        out.append({"material": u32(d, s + 0xC), "family": fam, "positions": pos, "records": rec, "triangles": tris,
                    "flags": u32(d, s + 8), "layer": u32(d, s + 0x28) & 0xFFFF})
    return out


# ---------------------------------------------------------------- DS1 Mesh -> DS2 Mesh

def ds1_static(d):
    """DS1 static Mesh through tools/ds1_level_geo.parse_static()."""
    sys.path.insert(0, str(DS1_TOOLS))
    import ds1_level_geo
    return ds1_level_geo.parse_static(d)


def convert_mesh(d, material_keys=None, overlay_keys=None):
    """DS1 static Mesh bytes -> DS2 (Mesh, MeshVolatile, notes). material_keys maps a DS1 material id to the DS2
    key when they differ (they do not with the converter's materials). overlay_keys: material keys that use
    an overlay shader (see mark_overlays)."""
    m = ds1_static(d)
    notes = []
    pools = []
    for pl in m["pools"]:
        fam = FAMILY_DS1_TO_DS2[pl["family"]]
        if STRIDE_DS2[fam] != pl["stride"]:
            raise FormatError("pool family %d stride %#x" % (pl["family"], pl["stride"]))
        pools.append({"family": fam, "positions": pl["positions"], "attributes": pl["attributes"], "count": pl["count"],
                      "stride": pl["stride"], "ib_word": pl["ib_word"], "indices": None})
    # index segments: DS1 keeps one per pool with each sub-mesh's first index relative to it, same as DS2
    segs = [bytearray() for _ in pools]
    for s in m["subs"]:
        first = u32(s["info"], 4)
        seg = segs[s["pool"]]
        end = 2 * first + len(s["indices"])
        if len(seg) < end:
            seg += bytes(end - len(seg))
        seg[2 * first:end] = s["indices"]
    for pl, seg in zip(pools, segs):
        pl["indices"] = bytes(seg)
    subs = []
    for s in m["subs"]:
        n_idx, first, vstart, vcount, prim, n16 = struct.unpack("<IIHHHH", s["info"])
        idx = np.frombuffer(s["indices"], "<u2").astype(np.int64)
        fam = FAMILY_DS1_TO_DS2[s["family"]]
        if not s["grid"]:
            notes.append("%s: no cell grid" % s["name"])
        key = (material_keys or {}).get(s["material"], s["material"])
        subs.append({"name": s["name"], "head": bytes((2, 2, 0xFF, fam)), "flags": s["flags"], "material": key,
                     "sphere": s["sphere"], "box": s["box"], "w24": bytes((0xFF, 0, 12, pools[s["pool"]]["stride"])),
                     "w28": 0xFFFE0000 | (s["v60"] & 0xFFFF), "n_idx": n_idx, "first": first, "vcount": vcount,
                     "vbase": vstart, "prim": prim, "n16": n16,
                     "lo": int(idx.min()) if len(idx) else vstart, "hi": int(idx.max()) if len(idx) else vstart,
                     "pool": s["pool"], "slots": (s["pool"], 2 * s["pool"], -1, 2 * s["pool"] + 1, -1),
                     "wac": (3 * nondegenerate(idx) & 0xFFFF) << 16, "indices": s["indices"], "grid": s["grid"]})
    model = {"name": m["name"], "sphere": m["sphere"], "pools": pools, "subs": subs}
    mesh, vol = write_v50(model)
    if overlay_keys:
        mesh, fixed = mark_overlays(mesh, overlay_keys)
        if fixed:
            notes.append("%d overlay sub-meshes got flag 0x1000" % len(fixed))
    return mesh, vol, notes


# pixel shaders of the DS1 overlay material (deadspace_overlay), main and second pass
OVERLAY_SHADERS = {0xD231EEA0, 0xA863B878}
OVERLAY_FLAG = 0x1000


def overlay_material_keys(materials):
    """Keys of DS1 (v16) or DS2 (v19) materials whose shaders include an overlay pixel shader."""
    keys = set()
    for d in materials:
        try:
            m = read_v16(d) if u32(d, 4) == 16 else read_v19(d)
        except FormatError:
            continue
        if OVERLAY_SHADERS & {g[0] for g in m["groups"]}:
            keys.add(m["key"])
    return keys


def mark_overlays(mesh, overlay_keys):
    """Give every sub-mesh drawn with an overlay material the overlay flag and an overlay id of at least 1.
    Retail DS2 never draws an overlay shader on a part without 0x1000; DS1 has 139 such decals in ch01
    (debris, labels, stains) that otherwise share depth with the surface below. Sizes do not change."""
    out = bytearray(mesh)
    fixed = []
    for i in range(u32(out, 0x34)):
        s = u32(out, 0x50) + 0xC0 * i
        flags, key = struct.unpack_from("<II", out, s + 8)
        if key in overlay_keys and not flags & OVERLAY_FLAG:
            struct.pack_into("<I", out, s + 8, flags | OVERLAY_FLAG)
            if out[s + 0x28] == 0:
                out[s + 0x28] = 1
            fixed.append(i)
    return bytes(out), fixed


# ---------------------------------------------------------------- Materials

# value bytes per DS1 parameter type: float, vec2, vec3, vec4, texture (dir id, tex id)
DS1_VALUE_SIZE = {0: 4, 1: 8, 2: 12, 3: 16, 5: 8}


def read_v16(d):
    """DS1 Material (version 16)."""
    if struct.unpack_from("<II", d) != (0x0AA0DEED, 16):
        raise FormatError("not a DS1 material")
    block, strings, count = struct.unpack_from("<3I", d, 0x44)
    groups = list(struct.iter_unpack("<IHH", d[0x24:0x44]))
    params = []
    for i in range(count):
        h, kind, name_at, w1, w2, value_at, path_at = struct.unpack_from("<7I", d, 0x50 + 0x1C * i)
        params.append({"hash": h, "type": kind, "name": cstr(d, strings + name_at), "path": cstr(d, strings + path_at),
                       "value": d[block + value_at:block + value_at + DS1_VALUE_SIZE.get(kind, 4)], "w": (w1, w2)})
    name = d.rstrip(b"\0")
    name = name[name.rfind(b"\0") + 1:].decode("latin1")
    return {"key": u32(d, 8), "base": u32(d, 0xC), "shader": u32(d, 0x1C), "groups": groups, "params": params,
            "name": name, "head": d[0x10:0x24]}


def read_v19(d):
    """DS2 Material (version 19): +0x08 key (sub-mesh reference), +0x0C hash, +0x1C shader, +0x24 six groups
    (hash, u8 first, u8 count, two zero bytes), +0x56 u16 parameter count, +0x58 u16 (offset, size) of the
    parameter table, value block and strings. Parameters are 12 bytes: hash, u16 type, u16 value offset,
    u16 name, u16 path. The strings start with the material name."""
    if struct.unpack_from("<II", d) != (0x0AA0DEED, 19):
        raise FormatError("not a DS2 material")
    count = u16(d, 0x56)
    pt, ps, vb, vs, sb, ss = struct.unpack_from("<6H", d, 0x58)
    groups = list(struct.iter_unpack("<IBBH", d[0x24:0x54]))
    params = []
    for i in range(count):
        h, kind, va, na, pa = struct.unpack_from("<IHHHH", d, pt + 12 * i)
        params.append({"hash": h, "type": kind, "name": cstr(d, sb + na), "path": cstr(d, sb + pa),
                       "value_at": va})
    for i, p in enumerate(params):
        nxt = min([q["value_at"] for q in params if q["value_at"] > p["value_at"]] + [vs])
        p["value"] = d[vb + p["value_at"]:vb + nxt]
    return {"key": u32(d, 8), "base": u32(d, 0xC), "head": d[0x10:0x24], "groups": groups, "params": params,
            "name": cstr(d, sb), "tables": (pt, ps, vb, vs, sb, ss), "tail": d[0x64:0x70], "size": len(d)}


def write_v19(m):
    """DS2 Material bytes. Strings: the name, "(null)", then each parameter's path and name in parameter order,
    each string once. Values: one block per parameter, in order."""
    params = m["params"]
    strings = bytearray()
    at = {}

    def add(text):
        if text not in at:
            at[text] = len(strings)
            strings.extend(text.encode("latin1") + b"\0")
        return at[text]

    add(m["name"])
    add("(null)")
    refs = []
    for p in params:
        refs.append((add(p["path"]), add(p["name"])))
    values = bytearray()
    voff = []
    for p in params:
        voff.append(len(values))
        values += p["value"]
    pt = 0x70
    ps = 12 * len(params)
    vb = align(pt + ps, 0x10)
    vs = len(values)
    sb = vb + vs
    ss = len(strings)
    out = bytearray(sb + ss)
    struct.pack_into("<IIII", out, 0, 0x0AA0DEED, 19, m["key"], m["base"])
    out[0x10:0x24] = m["head"]
    for g, (h, first, cnt, z) in enumerate(m["groups"]):
        struct.pack_into("<IBBH", out, 0x24 + 8 * g, h, first, cnt, z)
    struct.pack_into("<HH6H", out, 0x54, 0, len(params), pt, ps, vb, vs, sb, ss)
    for i, p in enumerate(params):
        struct.pack_into("<IHHHH", out, pt + 12 * i, p["hash"], p["type"], voff[i], refs[i][1], refs[i][0])
    out[vb:vb + vs] = values
    out[sb:sb + ss] = strings
    return bytes(out)


def shader_signature(groups):
    return tuple(h for h, *_ in groups)


class TemplateBank:
    """Retail DS2 materials by shader group hashes; a DS1 material takes the parameter list of a DS2 material
    that uses the same shaders."""

    def __init__(self):
        self.by_sig = {}

    def add(self, data):
        try:
            m = read_v19(data)
        except FormatError:
            return
        sig = shader_signature(m["groups"])
        self.by_sig.setdefault(sig, m)

    def find(self, ds1):
        """(template, exact). DS1 has two shader pairs, DS2 three, the third repeating the first. Without an
        exact match, a template whose first and third pair equal DS1's first pair is used (the second DS1 pass
        is then replaced by the template's)."""
        g = [h for h, _, _ in ds1["groups"]]
        if len(g) != 4:
            return None, False
        hit = self.by_sig.get(tuple(g + g[:2]))
        if hit:
            return hit, True
        for sig, m in sorted(self.by_sig.items()):
            if sig[:2] == tuple(g[:2]) and sig[4:6] == tuple(g[:2]):
                return m, False
        return None, False


def convert_material(d1, bank):
    """DS1 Material bytes -> (DS2 Material bytes, notes). Texture values keep the texture id only."""
    m1 = read_v16(d1)
    tpl, exact = bank.find(m1)
    if tpl is None:
        raise FormatError("no DS2 template for shaders %s" % " ".join("%08x" % h for h, _, _ in m1["groups"]))
    notes = [] if exact else ["second pass %08x/%08x replaced by %08x/%08x" % (
        m1["groups"][2][0], m1["groups"][3][0], tpl["groups"][2][0], tpl["groups"][3][0])]
    # DS1 parameters per group, by name
    ds1_groups = []
    for h, first, cnt in m1["groups"]:
        ds1_groups.append({p["name"]: p for p in m1["params"][first:first + cnt]})
    ds1_groups += ds1_groups[:2]
    any_ds1 = {p["name"]: p for p in m1["params"]}
    # The template's group table is kept as is, so the parameter list must keep the template's order and
    # value sizes: groups may share one range (shared pairs) and some parameters (kAlphaTextureSampler)
    # sit outside every range. Dropping or repeating entries shifts every range onto the wrong parameters.
    owner = {}
    for gi, (h, first, cnt, _) in enumerate(tpl["groups"][:4]):
        for k in range(first, first + cnt):
            owner.setdefault(k, gi)
    params = []
    for k, tp in enumerate(tpl["params"]):
        gi = owner.get(k)
        src = (ds1_groups[gi].get(tp["name"]) if gi is not None else None) or any_ds1.get(tp["name"])
        if src is None:
            # DS2 only (surface_type_tag): keep the template value, zero for numbers
            value = bytes(len(tp["value"])) if tp["type"] != 5 else tp["value"]
            params.append(dict(tp, value=value, path=tp["path"]))
            notes.append("%s from template" % tp["name"])
            continue
        if src["type"] != tp["type"]:
            raise FormatError("%s: type %d vs template %d" % (tp["name"], src["type"], tp["type"]))
        data = src["value"][4:8] if src["type"] == 5 else src["value"]
        n = min(len(data), len(tp["value"]))
        # template padding after the value stays, so every value offset matches the template
        value = data[:n] + tp["value"][n:]
        params.append({"hash": tp["hash"], "type": tp["type"], "name": tp["name"], "path": src["path"],
                       "value": value})
    kept = {p["name"] for p in params}
    notes += ["%s dropped (not in the DS2 shader)" % p["name"] for p in m1["params"] if p["name"] not in kept]
    groups = [(h, first, cnt, z) for h, first, cnt, z in tpl["groups"]]
    m2 = {"key": m1["key"], "base": m1["base"], "head": tpl["head"], "groups": groups, "params": params,
          "name": m1["name"]}
    return write_v19(m2), m1, notes


# ---------------------------------------------------------------- textures

def convert_tg4h(h):
    if u16(h, 4) != 3:
        raise FormatError("tg4h version %d" % u16(h, 4))
    out = bytearray(h)
    struct.pack_into("<H", out, 4, 4)
    return bytes(out)


# ---------------------------------------------------------------- MetaModel

MM_TEMPLATE = ("ds2dat7/ch01_hos/ch01_hos/emergency/hacking_room_z01/hacking_room_z01.str", "hacking_room.meta.xml")
MM_HKX_TYPE, MM_NAV_TYPE = 0x33A1671E, 0x2E27AF5E


def mm_assets(d):
    """ldMM version 14 (both games): asset references at +0x34, count u16 at +0x58, 0x20 bytes each:
    name hash, id, type, id, id, id, SHDR word 6 of the target, 0."""
    if d[:4] != b"ldMM" or u32(d, 4) != 14:
        raise FormatError("not a version 14 MetaModel")
    at = u32(d, 0x34)
    return [(at + 0x20 * i, struct.unpack_from("<8I", d, at + 0x20 * i)) for i in range(u16(d, 0x58))]


def retarget_metamodel(template, ds1_mm, mesh_rid, mesh_word6):
    """A DS2 zone MetaModel (ModelPart, CollisionHavok4Part, NavPart) built from a retail DS2 one: its identity
    (+0x10..+0x2B) is the DS1 zone MetaModel's, its Mesh reference the converted Mesh, its collision reference
    the DS1 zone's first collision file. The nav reference is left pointing at the template's (not ours)."""
    out = bytearray(template)
    out[0x10:0x2C] = ds1_mm[0x10:0x2C]
    ds1_refs = [w for _, w in mm_assets(ds1_mm)]
    hkx = [w for w in ds1_refs if w[2] == MM_HKX_TYPE]
    notes = []
    for at, w in mm_assets(template):
        if w[2] == MESH:
            struct.pack_into("<8I", out, at, w[0], mesh_rid, MESH, mesh_rid, mesh_rid, mesh_rid, mesh_word6, 0)
        elif w[2] == MM_HKX_TYPE and hkx:
            struct.pack_into("<8I", out, at, *hkx[0])
            if len(hkx) > 1:
                notes.append("only the first of %d collision files is referenced" % len(hkx))
        else:
            notes.append("reference %08x type %08x kept from the template" % (w[1], w[2]))
    dropped = [w for w in ds1_refs if w[2] not in (MESH, MM_HKX_TYPE)]
    if dropped:
        notes.append("DS1 references not carried: %s" % ", ".join("%08x/%08x" % (w[1], w[2]) for w in dropped))
    return bytes(out), notes


# ---------------------------------------------------------------- commands

def cmd_dump(args):
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    types = set(args.types.split(",")) if args.types else None
    rows = []
    for i, a in enumerate(read_archive(args.archive)):
        if types and a["type"] not in types:
            continue
        fn = "%04d_%s_%08x.%s" % (i, safe_name(a["name"]), a["rid"], a["type"])
        (out / fn).write_bytes(a.pop("data"))
        a["file"] = fn
        rows.append(a)
    (out / "index.json").write_bytes(json.dumps(rows, indent=1).encode())
    print(len(rows), "resources")


def roundtrip_dir(folder):
    folder = Path(folder)
    meshes = ok = skipped = 0
    fails = []
    for mf in sorted(folder.glob("*.Mesh")):
        rid = int(mf.stem.rsplit("_", 1)[1].split(".")[0], 16)
        vf = list(folder.glob("*_%08x.MeshVolatile" % (~rid & 0xFFFFFFFF)))
        d = mf.read_bytes()
        if not vf or u32(d, 0x38):
            skipped += 1
            continue
        v = vf[0].read_bytes()
        meshes += 1
        try:
            m2, v2 = write_v50(read_v50(d, v))
        except FormatError as e:
            fails.append((mf.name, str(e)))
            continue
        if m2 == d and v2 == v:
            ok += 1
        else:
            at = next((k for k in range(min(len(d), len(m2))) if d[k] != m2[k]), min(len(d), len(m2)))
            fails.append((mf.name, "mesh %s at %#x (%d/%d), vol %s" % (m2 == d, at, len(m2), len(d), v2 == v)))
    mats = mok = 0
    mfails = []
    for f in sorted(folder.glob("*.Material")):
        d = f.read_bytes()
        if u32(d, 4) != 19:
            continue
        mats += 1
        try:
            w = write_v19(read_v19(d))
        except FormatError as e:
            mfails.append((f.name, str(e)))
            continue
        if w == d:
            mok += 1
        else:
            at = next((k for k in range(min(len(d), len(w))) if d[k] != w[k]), min(len(d), len(w)))
            mfails.append((f.name, "at %#x (%d/%d)" % (at, len(w), len(d))))
    return {"meshes": meshes, "mesh_ok": ok, "skipped": skipped, "mesh_fails": fails, "materials": mats,
            "material_ok": mok, "material_fails": mfails}


def cmd_roundtrip(args):
    total = {}
    for folder in args.dirs:
        r = roundtrip_dir(folder)
        for k in ("meshes", "mesh_ok", "skipped", "materials", "material_ok"):
            total[k] = total.get(k, 0) + r[k]
        for f in r["mesh_fails"][:3] + r["material_fails"][:3]:
            print(" ", Path(folder).name, f)
    print(json.dumps(total))


def texture_index(archives):
    """tg4h/tg4d pairs by texture id (SHDR word 6), first archive wins."""
    heads, datas = {}, {}
    for src, res in archives:
        for a in res:
            key = (a["words"][5], a["words"][6])
            if a["type"] == "tg4h":
                heads.setdefault(key, (src, a))
            elif a["type"] == "tg4d":
                datas.setdefault(key, (src, a))
    return heads, datas


CATALOG = HERE.parent / "analysis" / "catalog" / "assets.jsonl"


def read_catalog_payload(fh, offset, size):
    """One resource's payload, read from its SHDR chunk offset (PC stream sets only)."""
    fh.seek(offset)
    window = fh.read(max(0x10000, 2 * size + 0x1000))
    pos, out, first = 0, bytearray(), True
    while pos + 8 <= len(window):
        tag = window[pos:pos + 4][::-1]
        csize = struct.unpack_from("<I", window, pos + 4)[0]
        if csize < 8 or pos + csize > len(window):
            break
        body = window[pos + 8:pos + csize]
        inner = body[:4][::-1]
        if inner == b"SHDR":
            if not first:
                break
            first = False
        elif inner == b"SDAT":
            out += body[4:]
        elif inner == b"Rpak":
            n = struct.unpack_from("<I", body, 4)[0]
            out += ds2str.refpack_decompress(body[8:8 + n])
        elif inner == b"LZXD":
            n = struct.unpack_from("<I", body, 4)[0]
            out += ds2str.lzx_decompress(body[8:8 + n])
        pos += csize
        if len(out) >= size:
            break
    return bytes(out[:size])


def cmd_templates(args):
    """One retail DS2 Material per shader signature, taken from the asset catalog."""
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    rows = [json.loads(line) for line in CATALOG.open(encoding="utf-8")]
    rows = [r for r in rows if r["type"] == "Material"]
    by_arch = {}
    for r in rows:
        by_arch.setdefault(r["archive"], []).append(r)
    seen = {}
    read = bad = 0
    for arch, items in sorted(by_arch.items()):
        path = WORK / arch.replace("\\", "/")
        if not path.is_file():
            continue
        with path.open("rb") as fh:
            for r in items:
                try:
                    d = read_catalog_payload(fh, r["chunk_offset"], r["size"])
                    m = read_v19(d)
                except Exception:
                    bad += 1
                    continue
                read += 1
                sig = shader_signature(m["groups"])
                key = "_".join("%08x" % h for h in sig)
                if key not in seen:
                    seen[key] = {"name": r["name"], "archive": arch, "count": 0}
                    (out / (key + ".Material")).write_bytes(d)
                seen[key]["count"] += 1
    (out / "index.json").write_bytes(json.dumps(seen, indent=1).encode())
    print(json.dumps({"read": read, "failed": bad, "signatures": len(seen)}))


def catalog_ids():
    """Every DS2 resource id in the asset catalog (empty when the catalog is missing)."""
    if not CATALOG.is_file():
        return set()
    return {json.loads(line)["resource_id"] for line in CATALOG.open(encoding="utf-8")}


def fresh_id(text, taken):
    rid = crc_lower(text)
    while rid in taken or rid == 0:
        rid = (rid * 0x01000193 + 1) & 0xFFFFFFFF
    taken.add(rid)
    return rid


def ds2_template_archives():
    """Default template sources: DS2 chapter 1 zone archives (materials only)."""
    base = WORK / "ds2dat7" / "ch01_hos" / "ch01_hos"
    return sorted(base.rglob("*.str"))[:40]


def cmd_convert(args):
    zone = Path(args.zone)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    res = read_archive(zone)
    chapters = [Path(p) for p in args.chapter] if args.chapter else default_chapters(zone)
    archives = [(zone.name, res)] + [(p.name, read_archive(p)) for p in chapters]
    report = {"zone": str(zone), "chapters": [str(p) for p in chapters], "files": [], "problems": []}

    bank = TemplateBank()
    if args.template_dir:
        tsrc = sorted(Path(args.template_dir).glob("*.Material"))
        for p in tsrc:
            bank.add(p.read_bytes())
    else:
        tsrc = [Path(p) for p in args.templates] if args.templates else ds2_template_archives()
        for p in tsrc:
            for a in read_archive(p, {"Material"}):
                bank.add(a["data"])
    report["template_sources"] = len(tsrc)
    report["template_signatures"] = len(bank.by_sig)

    def emit(kind, name, rid, words, data, extra=None):
        words = list(words)
        words[7] = len(data)
        # textures have id 0; their file name uses the texture id (word 6)
        fn = "%s_%08x.%s" % (safe_name(name), rid or words[6], kind)
        (out / fn).write_bytes(data)
        row = {"file": fn, "type": kind, "type_id": "%08x" % words[2], "name": name, "rid": "%08x" % rid,
               "size": len(data), "shdr_words": ["%08x" % w for w in words]}
        row.update(extra or {})
        report["files"].append(row)

    zone_meshes = [a for a in res if a["type"] == "Mesh" and "\\opt\\export\\" in a["path"].lower()]
    if not zone_meshes:
        raise SystemExit("no zone Mesh in %s" % zone)
    # materials: zone archive first, then chapter archives
    mats = {}
    for src, rs in archives:
        for a in rs:
            if a["type"] == "Material" and len(a["data"]) > 8:
                mats.setdefault(u32(a["data"], 8), (src, a))
    overlay_keys = overlay_material_keys(a["data"] for _, a in mats.values())
    heads, datas = texture_index(archives)
    tex_by_id = {}
    for key, v in heads.items():
        tex_by_id.setdefault(key[1], key)

    ds2_ids = catalog_ids()
    used_mats = set()
    mesh_words = []
    for a in zone_meshes:
        try:
            mesh, vol, notes = convert_mesh(a["data"], overlay_keys=overlay_keys)
        except Exception as e:  # report and go on with the next mesh
            report["problems"].append("mesh %s: %s" % (a["path"], e))
            continue
        rid = a["rid"]
        # SHDR word 0 is a per-type constant that differs for Mesh between the games
        mwords = list(a["words"])
        mwords[0], mwords[2] = SHDR_MESH, MESH
        emit("Mesh", a["name"], rid, mwords, mesh, {"path": a["path"], "notes": notes[:20]})
        vwords = [SHDR_VOLATILE, mwords[1], VOLATILE] + [~rid & 0xFFFFFFFF] * 3 + [~mwords[6] & 0xFFFFFFFF, len(vol)]
        emit("MeshVolatile", a["name"] + ".volatile", ~rid & 0xFFFFFFFF, vwords, vol, {"path": a["path"]})
        for s in decode_v50(mesh, vol):
            used_mats.add(s["material"])
        mesh_words.append((rid, mwords[6]))

    # zone MetaModels: a retail DS2 one retargeted to each converted Mesh
    words6 = dict(mesh_words)
    zone_mms = [a for a in res if a["type"] == "MetaModel" and len(a["data"]) > 0x60 and
                any(w[1] in words6 for _, w in mm_assets(a["data"]))]
    tpl = None
    for src in zone_mms:
        hits = sorted({w[1] for _, w in mm_assets(src["data"]) if w[1] in words6})
        if len(hits) != 1:
            report["problems"].append("MetaModel %s references %d converted meshes" % (src["name"], len(hits)))
            continue
        try:
            if tpl is None:
                tpl = next(a for a in read_archive(WORK / MM_TEMPLATE[0], {"MetaModel"})
                           if a["name"] == MM_TEMPLATE[1])
            data, notes = retarget_metamodel(tpl["data"], src["data"], hits[0], words6[hits[0]])
            emit("MetaModel", src["name"], src["rid"], src["words"], data,
                 {"path": src["path"], "template": MM_TEMPLATE[1], "notes": notes, "experimental": True})
        except (StopIteration, FormatError, OSError) as e:
            report["problems"].append("MetaModel %s: %s" % (src["name"], e))
    if not zone_mms:
        report["problems"].append("no zone MetaModel references the converted meshes")

    used_tex = set()
    for key in sorted(used_mats):
        hit = mats.get(key)
        if hit is None:
            report["problems"].append("material %08x not found" % key)
            continue
        src, a = hit
        try:
            data, m1, notes = convert_material(a["data"], bank)
        except FormatError as e:
            report["problems"].append("material %s: %s" % (a["name"], e))
            continue
        words = list(a["words"])
        rid = a["rid"]
        extra = {"source": src, "path": a["path"], "key": "%08x" % key, "notes": sorted(set(notes))}
        if rid in ds2_ids:
            # a DS2 material of the same name has this id; ours must not replace or be replaced by it
            rid = fresh_id("ds1:" + a["name"], ds2_ids)
            words[3:7] = [rid] * 4
            extra["ds1_rid"] = "%08x" % a["rid"]
        emit("Material", a["name"], rid, words, data, extra)
        for p in m1["params"]:
            if p["type"] == 5:
                used_tex.add(struct.unpack("<II", p["value"]))

    missing = []
    for dir_id, tex_id in sorted(used_tex):
        key = (dir_id, tex_id) if (dir_id, tex_id) in heads else tex_by_id.get(tex_id)
        if key is None or key not in datas:
            missing.append("%08x/%08x" % (dir_id, tex_id))
            continue
        hsrc, h = heads[key]
        dsrc, t = datas[key]
        emit("tg4h", h["name"], h["rid"], h["words"], convert_tg4h(h["data"]), {"source": hsrc, "path": h["path"]})
        emit("tg4d", t["name"], t["rid"], t["words"], t["data"], {"source": dsrc, "path": t["path"]})
    if missing:
        report["missing_textures"] = missing
    # retail DS2 zone archives list textures, then Materials, then Mesh/MeshVolatile pairs, ..., MetaModels;
    # DS1 binds materials when a Mesh is created, so this order matters there and likely here too
    rank = {"tg4h": 0, "tg4d": 0, "Material": 1, "Mesh": 2, "MeshVolatile": 2, "MetaModel": 8}
    report["files"].sort(key=lambda f: rank[f["type"]])
    for i, f in enumerate(report["files"]):
        f["order"] = i
    counts = {}
    for f in report["files"]:
        counts[f["type"]] = counts.get(f["type"], 0) + 1
    report["counts"] = counts
    (out / "manifest.json").write_bytes(json.dumps(report, indent=1).encode())
    print(json.dumps({"counts": counts, "problems": len(report["problems"]), "missing_textures": len(missing)}))


def default_chapters(zone):
    zone = Path(zone).resolve()
    for parent in zone.parents:
        cand = parent.parent / (parent.name + ".str")
        if cand.is_file():
            return [cand] + [x for x in [parent.parent / (parent.name + "_global.str")] if x.is_file()]
    return []


def cmd_check(args):
    """Decode every converted Mesh independently and compare it with the DS1 source geometry."""
    out = Path(args.out)
    man = json.loads((out / "manifest.json").read_bytes())
    zone = read_archive(man["zone"])
    by_rid = {a["rid"]: a for a in zone if a["type"] == "Mesh"}
    files = {f["file"]: f for f in man["files"]}
    mats = {int(f["key"], 16) for f in man["files"] if f["type"] == "Material"}
    texids = {int(f["shdr_words"][6], 16) for f in man["files"] if f["type"] == "tg4h"}
    sys.path.insert(0, str(DS1_TOOLS))
    import ds1_level_geo
    import mesh_materials
    result = {}
    for f in man["files"]:
        if f["type"] != "Mesh":
            continue
        mesh = (out / f["file"]).read_bytes()
        vf = next(x for x in man["files"] if x["type"] == "MeshVolatile" and int(x["rid"], 16) == ~int(f["rid"], 16) & 0xFFFFFFFF)
        vol = (out / vf["file"]).read_bytes()
        subs = decode_v50(mesh, vol)
        geo = ds1_level_geo.read_geo(by_rid[int(f["rid"], 16)]["data"])
        bad = []
        for k, (a, b) in enumerate(zip(subs, geo["subs"])):
            if not np.array_equal(a["positions"], np.asarray(b["positions"], np.float32)):
                bad.append((k, "positions"))
            if not np.array_equal(np.sort(np.sort(a["triangles"], 1), 0), np.sort(np.sort(b["triangles"], 1), 0)):
                bad.append((k, "triangles"))
            if a["material"] != b["material"]:
                bad.append((k, "material"))
        refs = set(mesh_materials.mesh_material_hashes(mesh))
        model = read_v50(mesh, vol)
        rebuilt = write_v50(model) == (mesh, vol)
        result[f["file"]] = {"sub_meshes": len(subs), "ds1_sub_meshes": len(geo["subs"]), "mismatches": bad[:10],
                             "triangles": int(sum(len(s["triangles"]) for s in subs)),
                             "materials_referenced": len(refs), "materials_present": len(refs & mats),
                             "reader_writer_stable": rebuilt}
    tex_refs = set()
    for f in man["files"]:
        if f["type"] == "Material":
            m = read_v19((out / f["file"]).read_bytes())
            for p in m["params"]:
                if p["type"] == 5:
                    tex_refs.add(u32(p["value"], 0))
    result["texture_refs"] = len(tex_refs)
    result["texture_refs_present"] = len(tex_refs & texids)
    result["texture_refs_missing"] = ["%08x" % t for t in sorted(tex_refs - texids)]
    (out / "check.json").write_bytes(json.dumps(result, indent=1).encode())
    print(json.dumps({k: v for k, v in result.items() if k != "texture_refs_missing"}, indent=1)[:3000])


def cmd_refresh(args):
    """Rebuild the Materials of a converted zone from their DS1 sources and mark overlay sub-meshes in its
    Meshes, writing a full copy of the zone folder. Needs only the DS1 archives and a template folder."""
    src, out = Path(args.src), Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    man = json.loads((src / "manifest.json").read_bytes())
    bank = TemplateBank()
    for p in sorted(Path(args.template_dir).glob("*.Material")):
        bank.add(p.read_bytes())
    mats = {}
    for path in [man["zone"]] + man["chapters"]:
        for a in read_archive(path, {"Material"}):
            if a["type"] == "Material" and len(a["data"]) > 8:
                mats.setdefault(u32(a["data"], 8), a)
    overlay_keys = overlay_material_keys(a["data"] for a in mats.values())
    stats = {"materials": 0, "materials_changed": 0, "meshes": 0, "overlays_marked": 0, "problems": []}
    for f in man["files"]:
        data = (src / f["file"]).read_bytes()
        if f["type"] == "Material":
            a = mats.get(int(f["key"], 16))
            if a is None:
                stats["problems"].append("%s: DS1 source not found" % f["file"])
            else:
                new, _, notes = convert_material(a["data"], bank)
                stats["materials"] += 1
                stats["materials_changed"] += new != data
                data = new
                f["notes"] = sorted(set(notes))
        elif f["type"] == "Mesh":
            data, fixed = mark_overlays(data, overlay_keys)
            stats["meshes"] += 1
            stats["overlays_marked"] += len(fixed)
            if fixed:
                f["notes"] = f.get("notes", []) + ["%d overlay sub-meshes got flag 0x1000" % len(fixed)]
        (out / f["file"]).write_bytes(data)
        f["size"] = len(data)
        f["shdr_words"][7] = "%08x" % len(data)
    man["refresh"] = stats
    (out / "manifest.json").write_bytes(json.dumps(man, indent=1).encode())
    print(json.dumps(dict(stats, problems=len(stats["problems"]))))
    return stats


def zone_mesh_pairs(folder):
    """(Mesh path, Mesh bytes, MeshVolatile bytes) for every converted Mesh in a zone folder."""
    out = []
    for m in sorted(Path(folder).glob("*.Mesh")):
        rid = int(m.stem.rsplit("_", 1)[1], 16)
        vols = list(Path(folder).glob("*_%08x.MeshVolatile" % (~rid & 0xFFFFFFFF)))
        if vols:
            out.append((m, m.read_bytes(), vols[0].read_bytes()))
    return out


def zone_triangles(folder):
    """Triangles of a zone: corners (n, 3, 3) and (mesh index, sub-mesh, local vertex ids) per triangle."""
    tris, refs = [], []
    for mi, (_, mesh, vol) in enumerate(zone_mesh_pairs(folder)):
        for si, sub in enumerate(decode_v50(mesh, vol)):
            if len(sub["triangles"]):
                tris.append(sub["positions"][sub["triangles"]].astype(np.float64))
                refs += [(mi, si, tuple(t)) for t in sub["triangles"]]
    return (np.concatenate(tris) if tris else np.zeros((0, 3, 3))), refs


def seam_duplicates(a, b, tol=0.005):
    """Indices of triangles in a that lie on a triangle of b with the same facing (copies of the same
    surface baked into two zones). Matches by centroid, so it finds copies with the same tessellation."""
    from scipy.spatial import cKDTree

    def frame(t):
        n = np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0])
        ln = np.linalg.norm(n, axis=1)
        ok = ln > 1e-9
        n[ok] /= ln[ok, None]
        return n, ok, t.mean(1)

    na, oka, ca = frame(a)
    nb, okb, cb = frame(b)
    if not len(a) or not len(b):
        return np.zeros(0, np.int64)
    dist, j = cKDTree(cb).query(ca, distance_upper_bound=2 * tol)
    hit = np.isfinite(dist) & oka
    jj = np.where(hit, j, 0)
    hit &= okb[jj] & ((na * nb[jj]).sum(1) > 0.999)
    hit &= np.abs(((ca - b[jj, 0]) * nb[jj]).sum(1)) < tol
    return np.nonzero(hit)[0]


def push_back(folder, out_folder, tri_ids, refs, offset):
    """Move the vertices of the given triangles by offset along minus their face normal, so the copy in the
    other zone wins the depth test. Positions only; Mesh sizes stay the same."""
    pairs = zone_mesh_pairs(folder)
    meshes = [bytearray(m) for _, m, _ in pairs]
    moves = {}
    for t in tri_ids:
        mi, si, loc = refs[t]
        moves.setdefault((mi, si), []).append(loc)
    moved = 0
    for (mi, si), locs in moves.items():
        d = meshes[mi]
        rec = u32(d, 0x50) + 0xC0 * si
        vcount = struct.unpack_from("<H", d, rec + 0x38)[0]
        at = u32(d, rec + 0x84)
        pos = np.frombuffer(bytes(d[at:at + 12 * vcount]), "<f4").reshape(-1, 3).astype(np.float64)
        acc = np.zeros_like(pos)
        for i0, i1, i2 in locs:
            n = np.cross(pos[i1] - pos[i0], pos[i2] - pos[i0])
            n /= max(np.linalg.norm(n), 1e-12)
            for k in (i0, i1, i2):
                acc[k] += n
        sel = np.nonzero(np.linalg.norm(acc, axis=1) > 0)[0]
        acc[sel] /= np.linalg.norm(acc[sel], axis=1)[:, None]
        pos[sel] -= offset * acc[sel]
        d[at:at + 12 * vcount] = pos.astype("<f4").tobytes()
        moved += len(sel)
    Path(out_folder).mkdir(parents=True, exist_ok=True)
    for (path, _, _), d in zip(pairs, meshes):
        (Path(out_folder) / path.name).write_bytes(bytes(d))
    return moved


def cmd_seams(args):
    """Surfaces baked into two zones that load together z-fight in DS2. For every such pair the copy in
    the zone whose box centre lies farther from the surface is pushed back by --offset."""
    import itertools
    root = Path(args.root)
    sets = json.loads(Path(args.sets).read_bytes())["sets"]
    together = {}
    for st in sets:
        for a, b in itertools.combinations(sorted(set(st["members"])), 2):
            together[(a, b)] = together.get((a, b), 0) + 1
    zones = {p.name for p in root.iterdir() if p.is_dir() and list(p.glob("*.Mesh"))}
    cache, rows, pushes = {}, [], {}

    def tri(z):
        if z not in cache:
            cache[z] = zone_triangles(root / z)
        return cache[z]

    for (a, b), n in sorted(together.items()):
        if a not in zones or b not in zones:
            continue
        ta, ra = tri(a)
        tb, rb = tri(b)
        if not len(ta) or not len(tb) or np.array_equal(ta, tb):
            continue  # same Mesh resource in both (kellion and its cutscene zone): DS2 loads it once
        lo = np.maximum(ta.reshape(-1, 3).min(0), tb.reshape(-1, 3).min(0)) - 0.1
        hi = np.minimum(ta.reshape(-1, 3).max(0), tb.reshape(-1, 3).max(0)) + 0.1
        if (lo > hi).any():
            continue
        ia = seam_duplicates(ta, tb, args.tol)
        if not len(ia):
            continue
        ib = seam_duplicates(tb, ta, args.tol)
        centre = ta[ia].reshape(-1, 3).mean(0)
        da = np.linalg.norm(centre - (ta.reshape(-1, 3).min(0) + ta.reshape(-1, 3).max(0)) / 2)
        db = np.linalg.norm(centre - (tb.reshape(-1, 3).min(0) + tb.reshape(-1, 3).max(0)) / 2)
        loser, ids = (a, ia) if da > db else (b, ib)
        pushes.setdefault(loser, set()).update(int(i) for i in ids)
        rows.append({"zones": [a, b], "sets": n, "triangles": [len(ia), len(ib)], "pushed": loser,
                     "centre": [round(float(v), 2) for v in centre]})
        print(rows[-1], flush=True)
    out = Path(args.out)
    for z, ids in sorted(pushes.items()):
        moved = push_back(root / z, out / z, sorted(ids), tri(z)[1], args.offset)
        rows.append({"zone": z, "triangles_pushed": len(ids), "vertices_moved": moved})
    (out / "seams_report.json").write_bytes(json.dumps(rows, indent=1).encode())
    print("%d zone pairs, %d zones changed" % (len([r for r in rows if "zones" in r]), len(pushes)))


def cmd_batch(args):
    """convert + check for several zone archives; one summary row per archive."""
    rows = []
    for zone in args.zones:
        zone = Path(zone)
        out = Path(args.out) / zone.stem
        row = {"zone": zone.stem, "archive": str(zone)}
        try:
            ns = argparse.Namespace(zone=str(zone), out=str(out), chapter=None, templates=None,
                                    template_dir=args.template_dir)
            cmd_convert(ns)
            cmd_check(argparse.Namespace(out=str(out)))
            man = json.loads((out / "manifest.json").read_bytes())
            chk = json.loads((out / "check.json").read_bytes())
            meshes = {k: v for k, v in chk.items() if k.endswith(".Mesh")}
            row.update({"counts": man["counts"], "problems": man["problems"],
                        "missing_textures": man.get("missing_textures", []),
                        "meshes": {k: {x: v[x] for x in ("sub_meshes", "triangles", "mismatches",
                                                         "materials_referenced", "materials_present",
                                                         "reader_writer_stable")} for k, v in meshes.items()},
                        "texture_refs": chk["texture_refs"], "texture_refs_present": chk["texture_refs_present"],
                        "template_notes": sorted({n for f in man["files"] if f["type"] == "Material"
                                                  for n in f.get("notes", []) if "replaced" in n})})
        except SystemExit as e:
            row["error"] = str(e)
        except Exception as e:  # keep going, the summary says what failed
            row["error"] = "%s: %s" % (type(e).__name__, e)
        rows.append(row)
        print(zone.stem, "error" if "error" in row else row["counts"], flush=True)
    Path(args.out, "batch_summary.json").write_bytes(json.dumps(rows, indent=1).encode())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("dump")
    p.add_argument("archive")
    p.add_argument("out")
    p.add_argument("--types")
    p.set_defaults(fn=cmd_dump)
    p = sub.add_parser("roundtrip")
    p.add_argument("dirs", nargs="+")
    p.set_defaults(fn=cmd_roundtrip)
    p = sub.add_parser("convert")
    p.add_argument("zone")
    p.add_argument("out")
    p.add_argument("--chapter", nargs="*")
    p.add_argument("--templates", nargs="*", help="DS2 archives to take Materials from")
    p.add_argument("--template-dir", help="output of the templates command")
    p.set_defaults(fn=cmd_convert)
    p = sub.add_parser("templates")
    p.add_argument("out")
    p.set_defaults(fn=cmd_templates)
    p = sub.add_parser("batch")
    p.add_argument("out")
    p.add_argument("zones", nargs="+")
    p.add_argument("--template-dir")
    p.set_defaults(fn=cmd_batch)
    p = sub.add_parser("check")
    p.add_argument("out")
    p.set_defaults(fn=cmd_check)
    p = sub.add_parser("seams")
    p.add_argument("root", help="folder of converted zones")
    p.add_argument("out", help="changed Meshes go to OUT/<zone>/")
    p.add_argument("--sets", required=True, help="stream sets json (sets[].members)")
    p.add_argument("--offset", type=float, default=0.004)
    p.add_argument("--tol", type=float, default=0.005)
    p.set_defaults(fn=cmd_seams)
    p = sub.add_parser("refresh")
    p.add_argument("src", help="converted zone folder (with manifest.json)")
    p.add_argument("out")
    p.add_argument("--template-dir", required=True)
    p.set_defaults(fn=cmd_refresh)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
