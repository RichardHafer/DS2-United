"""Dead Space 1 zone collision to Dead Space 2 (PC) Havok packfiles (asset type HKX, opt_collision<N>.hka.win).

DS1 ships Havok-5.5.0-r1 packfiles (file version 5), DS2 ships Havok-6.5.0-r1 (file version 6, the same build as
DS3: every class signature and block size of a DS2 zone file matches DS3). The packfile container and the MOPP
byte code are read and written by tools/ds1_havok.py and tools/ds3_havok.py in the DS3 repo root; both rewrite
all retail DS2 collision files byte-identically.

A DS2 zone body is hkpRigidBody (0x220) -> hkpMoppBvTreeShape (code +0x14, child +0x34) -> hkpMoppCode +
hkpStorageExtendedMeshShape (0x100). Triangles live in one mesh subpart storage (0x60, hkVector4 vertices,
32-bit indices four per triangle), convex pieces in one shape subpart (0x40, children +0x14/+0x18) and a shape
subpart storage. Box, convex vertices, convex translate and convex transform shapes have the same field layout
in both versions and are copied as they are; cylinders, capsules and other DS1 shapes become triangles.
Every DS2 zone body seen sits at identity and only differs in +0x190 (an object radius), so bodies copy a DS2
donor body and only get a new shape, material index property (+0x78) and radius.

EAMaterial words are (surface category, flags, material id). Material ids differ between the games, so a DS1
material maps by its category to the most common DS2 material of that category (override with --material);
a DS1 flag word other than the ordinary 0x2DFF8810 is kept.

  python -I tools/ds1_to_ds2_collision.py convert DS1_ZONE.str OUT_DIR [--translate X Y Z] [--separate]
  python -I tools/ds1_to_ds2_collision.py convert-file DS1.hka.WIN OUT.hka.win
  python -I tools/ds1_to_ds2_collision.py patch-metamodel ZONE.MetaModel OUT --hkx-id 97439a9c
  python -I tools/ds1_to_ds2_collision.py selftest [DS2_HKX_DIR]   rebuild retail DS2 files through the writer
  python -I tools/ds1_to_ds2_collision.py validate FILE...          independent packfile checks + MOPP check

The zone's DS1 collision files merge into one opt_collision1.hka.win that keeps the first file's resource id
(a DS2 zone MetaModel has one CollisionHavok4Part, whose dependency entry names that id). The NAV is a stream
asset of its own and needs no MetaModel reference.

Donor files come straight from the extracted DS2 streams under the game's work folder (read only).
Never writes into a game folder.
"""
import argparse
import json
import math
import struct
import sys
from collections import Counter
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
ROOT = REPO.parent
sys.path[:0] = [str(HERE), str(ROOT / "tools"), str(REPO / "dist" / "NecroPlayable_Kit" / "modding_tools")]

import ds1_havok as hk  # noqa: E402
import ds3_havok as d3  # noqa: E402
from ds1_havok import ARRAY_FLAGS, Block, Graph  # noqa: E402

HKX_TYPE = 0x33A16735      # SHDR type word of HKX (engine hash of "HKX")
MM_HKX_TYPE = 0x33A1671E   # how a MetaModel dependency entry names the HKX type (hacking_room.mm)
DS2_WORK = Path(r"D:/SteamLibrary/steamapps/common/Dead Space 2/work")
# (stream, asset path) of the retail donors: one with triangles and convex pieces, one with convex pieces only
DONORS = [
    ("ds2dat8/ch03_chr/ch03_chr/basement/church_basement_z01/church_basement_z01.str",
     "environs\\ch03_chr\\church_basement_z01\\opt\\export\\church_basement_z01\\opt_collision1.hka.win"),
    ("ds2dat7/ch01_hos/ch01_hos/chase_hall/chase_hall_saferoom_z01/chase_hall_saferoom_z01.str",
     "environs\\ch01_hos\\chase_hall_saferoom_z02\\opt\\export\\chase_hall_saferoom_z02\\opt_collision1.hka.win"),
]

# DS2 class signatures (census over 362 retail zone files)
DS2_SIGNATURES = {
    "EAMaterial": 0xC6EE876A, "EAMaterialArray": 0x63E5AE27, "hkRootLevelContainer": 0xF598A34E,
    "hkpBoxShape": 0x3444D2D5, "hkpConvexTransformShape": 0xAE3E5017, "hkpConvexTranslateShape": 0x5BA0A5F7,
    "hkpConvexVerticesShape": 0x44FF20D2, "hkpCylinderShape": 0x3E463C3A, "hkpMoppBvTreeShape": 0x90B29D39,
    "hkpMoppCode": 0x72EE59F8, "hkpPhysicsData": 0xC2A461E4, "hkpPhysicsSystem": 0x1B58F0EF,
    "hkpRigidBody": 0xBFC0C463, "hkpSphereShape": 0x0795D9FA, "hkpStorageExtendedMeshShape": 0x9AB105BC,
    "hkpStorageExtendedMeshShapeMeshSubpartStorage": 0x0E0D8C23,
    "hkpStorageExtendedMeshShapeShapeSubpartStorage": 0x14D4585E,
}
COPY_CONVEX = {"hkpBoxShape", "hkpConvexVerticesShape"}
WRAPPERS = {"hkpConvexTranslateShape", "hkpConvexTransformShape"}

# DS2 extended mesh / body offsets (Havok 6.5)
EXT_HALF, EXT_CENTRE = 0x90, 0xA0
EXT_TRI_SUBS, EXT_SHAPE_SUBS, EXT_MESHES, EXT_SHAPES = 0xB4, 0xC0, 0xE0, 0xEC
EXT_EMBEDDED, TRISUB, SHAPESUB = 0x20, 0x60, 0x40
RB_SHAPE, RB_PROPS, RB_RADIUS = 0x10, 0x78, 0x190
TREE_CODE, TREE_CHILD = 0x14, 0x34
TRI_RADIUS = 0.05
SUBPART_BITS = 12

# DS1 offsets (Havok 5.5)
DS1_TREE_CHILD = 0x34

# DS1 surface category -> DS2 (category, flags, id); most common DS2 material of each category in retail zones
DS2_MATERIALS = {
    1: (1, 0x2D778C58, 1), 2: (2, 0x2D778C58, 2), 3: (3, 0x2D778C58, 80), 4: (4, 0x2D778C58, 81),
    5: (5, 0x2D778C58, 5), 6: (6, 0x2D778C58, 43), 7: (7, 0x2D778C58, 82), 8: (8, 0x2D778C58, 42),
    9: (9, 0x2D778C58, 19),
}
# Flag word of ordinary DS1 surfaces; anything else is kept as it is
DS1_COMMON_FLAGS = 0x2DFF8810


def log(msg, *args):
    print("[ds1_to_ds2_collision] " + (msg % args if args else msg), flush=True)


def refuse_game_folder(path):
    p = str(Path(path).resolve()).lower().replace("/", "\\")
    if "\\steamapps\\common\\dead space" in p:
        raise SystemExit("refusing to write into the game folder: %s" % path)


# ---------------------------------------------------------------- streams

def str_assets(path, want=None):
    """(meta, payload) of every asset in a .str (DS1 and DS2 PC use the same container)."""
    import ds2str
    from ds2_assets import assets
    st = ds2str.StreamSet(Path(path))
    for meta, chunks in assets(st):
        if want is None or want(meta):
            yield meta, st.asset_payload(chunks, meta["size"])


def zone_collision_assets(path):
    """DS1 zone collision packfiles of a zone stream (environs\\...\\opt_collision<N>.hka.WIN)."""
    return list(str_assets(path, lambda m: m["type"] == "HKX" and "\\opt\\export\\" in m["path"].lower()
                           and "opt_collision" in m["path"].lower()))


def load_donors(paths=None):
    if paths:
        return [Path(p).read_bytes() for p in paths]
    out = []
    for stream, asset in DONORS:
        hits = [d for m, d in str_assets(DS2_WORK / stream, lambda m: m["path"].lower() == asset.lower())]
        if not hits:
            raise SystemExit("donor %s not found in %s" % (asset, stream))
        out.append(hits[0])
    return out


class Templates:
    """Retail DS2 blocks the writer copies."""

    def __init__(self, donor_bytes):
        self.donor = donor_bytes[0]
        self.tri_ext = self.shape_ext = self.shape_sub = self.shape_store = None
        for data in donor_bytes:
            g = Graph.read(data)
            for rb, tree, code, e in d3.zone_bodies(g):
                nt, ns = e.u32(EXT_TRI_SUBS + 4), e.u32(EXT_SHAPE_SUBS + 4)
                if nt == 1 and self.tri_ext is None:
                    self.tri_ext, self.body, self.tree, self.code = e, rb, tree, code
                    self.store = e.array(EXT_MESHES)[0].ptr(0)
                if nt == 0 and ns == 1 and self.shape_ext is None:
                    self.shape_ext = e
                if ns >= 1 and self.shape_sub is None:
                    self.shape_sub = bytes(e.array(EXT_SHAPE_SUBS)[0].data[:SHAPESUB])
                    self.shape_store = bytes(e.array(EXT_SHAPES)[0].ptr(0).data)
        missing = [n for n in ("tri_ext", "shape_ext", "shape_sub") if getattr(self, n) is None]
        if missing:
            raise SystemExit("donors lack %s" % ", ".join(missing))
        sub = self.tri_ext.array(EXT_TRI_SUBS)[0].data
        if struct.unpack_from("<I", sub, 0x48)[0] != 3 or self.store.u32(0x2C + 4) == 0:
            raise SystemExit("triangle donor does not use 32-bit indices")


# ---------------------------------------------------------------- DS1 side

def copy_shape(b, memo):
    """Deep copy of a convex shape tree (objects stay objects, local blocks stay local)."""
    if id(b) in memo:
        return memo[id(b)]
    c = Block(b.cls, bytes(b.data))
    memo[id(b)] = c
    for o, (kind, t) in b.ptrs.items():
        c.ptrs[o] = (kind, copy_shape(t, memo) if kind == "g" else Block(None, bytes(t.data)))
    return c


def copyable(b, depth=0):
    if b.cls in COPY_CONVEX:
        return True
    return b.cls in WRAPPERS and depth < 4 and b.ptr(0x18) is not None and copyable(b.ptr(0x18), depth + 1)


def sphere_mesh(r, rings=6, sides=12):
    v = [(0.0, r, 0.0)]
    for i in range(1, rings):
        a = math.pi * i / rings
        v += [(r * math.sin(a) * math.cos(2 * math.pi * k / sides), r * math.cos(a),
               r * math.sin(a) * math.sin(2 * math.pi * k / sides)) for k in range(sides)]
    v.append((0.0, -r, 0.0))
    t = [(0, 1 + (k + 1) % sides, 1 + k) for k in range(sides)]
    for i in range(rings - 2):
        a, b = 1 + i * sides, 1 + (i + 1) * sides
        for k in range(sides):
            k2 = (k + 1) % sides
            t += [(a + k, a + k2, b + k), (a + k2, b + k2, b + k)]
    last = len(v) - 1
    base = 1 + (rings - 2) * sides
    t += [(last, base + k, base + (k + 1) % sides) for k in range(sides)]
    return np.array(v), np.array(t)


def ds1_body_pieces(rb):
    """Triangles and convex blocks of one DS1 body in world space, plus a list of shapes we could not take."""
    tri_v, tri_t, convex, lost = [], [], [], []
    rot, move = hk.body_transform(rb)
    identity = np.allclose(rot, np.eye(3), atol=1e-6) and np.allclose(move, 0, atol=1e-6)
    shape = rb.ptr(0x10)
    if shape is not None and shape.cls == "hkpMoppBvTreeShape":
        shape = shape.ptr(DS1_TREE_CHILD)

    def add_tris(v, t):
        v = np.asarray(v, np.float64).reshape(-1, 3)
        t = np.asarray(t, np.int64).reshape(-1, 3)
        if len(t):
            base = sum(len(x) for x in tri_v)
            tri_v.append(v @ rot.T + move)
            tri_t.append(t + base)

    def add_convex(s):
        if copyable(s):
            c = copy_shape(s, {})
            convex.append(c if identity else hk.wrap(c, rot, move))
            return
        m = hk.shape_mesh(s)
        if m is None and s.cls == "hkpSphereShape":
            m = sphere_mesh(s.f32(0x10))
        if m is not None:
            add_tris(*m)
        else:
            lost.append(s.cls)

    if shape is None:
        lost.append("no shape")
    elif shape.cls == "hkpStorageExtendedMeshShape":
        v, t, shapes = hk.ext_mesh_children(shape)
        add_tris(v, t)
        for s in shapes:
            add_convex(s)
    elif shape.cls in ("hkpSimpleMeshShape", "EAStorageMeshShape"):
        vb, nv = shape.array(0x18)
        tb, nt = shape.array(0x24)
        v = np.frombuffer(bytes(vb.data[:16 * nv]), "<f4").astype(np.float64).reshape(nv, 4)[:, :3]
        t = np.frombuffer(bytes(tb.data[:16 * nt]), "<u4").astype(np.int64).reshape(nt, 4)[:, :3]
        add_tris(v, t)
    elif shape.cls == "hkpListShape":
        cb, nc = shape.array(0x18)
        for k in range(nc):
            add_convex(cb.ptr(16 * k))
    else:
        add_convex(shape)
    v = np.vstack(tri_v) if tri_v else np.zeros((0, 3))
    t = np.vstack(tri_t) if tri_t else np.zeros((0, 3), np.int64)
    return v, t, convex, lost


def ds1_material(g, index):
    arr = g.objects("EAMaterialArray")
    if not arr:
        return None
    mb, n = arr[0].array(0x00)
    if index >= n or mb.ptr(4 * index) is None:
        return None
    return struct.unpack_from("<8I", mb.ptr(4 * index).data)


def ds1_bodies(data):
    """[{triangles, convex, material, lost}] of a DS1 zone collision packfile, world space."""
    g = Graph.read(data)
    out = []
    for rb in g.objects("hkpRigidBody"):
        v, t, convex, lost = ds1_body_pieces(rb)
        pb, npr = rb.array(0x74)
        index = None
        for k in range(npr):
            key, _, value = struct.unpack_from("<IIq", pb.data, 16 * k)
            if key == hk.EA_MATERIAL_PROPERTY:
                index = value - 1
        mat = ds1_material(g, index) if index is not None else None
        out.append({"verts": v, "tris": t, "convex": convex, "material": mat, "lost": lost})
    return out


# ---------------------------------------------------------------- DS2 side

def ds2_material(ds1_words, overrides):
    if ds1_words is None:
        return None
    cat = ds1_words[0]
    if cat in overrides:
        return overrides[cat]
    m = DS2_MATERIALS.get(cat, DS2_MATERIALS[1])
    if ds1_words[1] != DS1_COMMON_FLAGS:
        # a special DS1 surface (glass, see-through, no camera...): keep its flag word
        m = (m[0], ds1_words[1], m[2])
    return m


def make_ext(tpl, verts, tris, convex):
    """New DS2 storage extended mesh from retail templates."""
    donor = tpl.tri_ext if len(tris) else tpl.shape_ext
    e = Block("hkpStorageExtendedMeshShape", bytes(donor.data))
    for o in (EXT_TRI_SUBS, EXT_SHAPE_SUBS):
        e.set("II", o, 0, 0)
    for o in (EXT_MESHES, EXT_SHAPES):
        e.set("III", o, 0, 0, ARRAY_FLAGS)
    e.set("I", 0xB0, SUBPART_BITS)
    if len(tris):
        sub = bytearray(tpl.tri_ext.array(EXT_TRI_SUBS)[0].data[:TRISUB])
        struct.pack_into("<I", sub, 0x14, len(tris))
        struct.pack_into("<I", sub, 0x20, len(verts))
        e.set_array(EXT_TRI_SUBS, Block(None, bytes(sub)), 1, capacity=False)
        e.data[EXT_EMBEDDED:EXT_EMBEDDED + TRISUB] = sub
        st = Block("hkpStorageExtendedMeshShapeMeshSubpartStorage", bytes(tpl.store.data))
        for o in (0x08, 0x14, 0x20, 0x2C, 0x38, 0x44, 0x50):
            st.set("III", o, 0, 0, ARRAY_FLAGS)
        v4 = np.zeros((len(verts), 4), "<f4")
        v4[:, :3] = verts
        st.set_array(0x08, Block(None, v4.tobytes()), len(verts))
        i4 = np.zeros((len(tris), 4), "<u4")
        i4[:, :3] = tris
        st.set_array(0x2C, Block(None, i4.tobytes()), 4 * len(tris))
        ms = Block(None, bytes(4))
        ms.ptrs[0] = ("g", st)
        e.set_array(EXT_MESHES, ms, 1)
    if convex:
        sub = Block(None, tpl.shape_sub)
        kids = Block(None, bytes(4 * len(convex)))
        for k, c in enumerate(convex):
            kids.ptrs[4 * k] = ("g", c)
        sub.ptrs[0x14] = ("l", kids)
        sub.set("II", 0x14, 0, len(convex))
        e.set_array(EXT_SHAPE_SUBS, sub, 1, capacity=False)
        ss = Block("hkpStorageExtendedMeshShapeShapeSubpartStorage", tpl.shape_store)
        for o in (0x08, 0x14, 0x20, 0x2C):
            ss.ptrs.pop(o, None)
            ss.set("III", o, 0, 0, ARRAY_FLAGS)
        arr = Block(None, bytes(4 * len(convex)))
        for k, c in enumerate(convex):
            arr.ptrs[4 * k] = ("g", c)
        ss.set_array(0x08, arr, len(convex))
        sp = Block(None, bytes(4))
        sp.ptrs[0] = ("g", ss)
        e.set_array(EXT_SHAPES, sp, 1)
    kids = d3.children(e)
    if not kids:
        raise ValueError("no child the MOPP can bound (convex classes without a mesh form)")
    lo = np.min([m[0].min(0) for m in kids.values()], axis=0)
    hi = np.max([m[0].max(0) for m in kids.values()], axis=0)
    r = TRI_RADIUS if len(tris) else 0.0
    e.set("4f", EXT_HALF, *((hi - lo) / 2 + r), r)
    e.set("4f", EXT_CENTRE, *((hi + lo) / 2), 0.0)
    return e, lo - r, hi + r


def ext_mopp(e, has_tris):
    kids = d3.children(e)
    keys = sorted(kids)
    pad = 1e-4
    boxes = []
    for k in keys:
        r = TRI_RADIUS if (has_tris and not k & 0x80000000) else 0.0
        boxes.append([kids[k][0].min(0) - r - pad, kids[k][0].max(0) + r + pad])
    boxes = np.array(boxes)
    info = hk.mopp_info_for(boxes[:, 0].min(0), boxes[:, 1].max(0))
    return hk.mopp_encode(boxes, keys, info), info, kids


def build_ds2(bodies, tpl):
    """DS2 zone collision Graph from [{verts, tris, convex, material(8 words or None)}]."""
    g = Graph.read(tpl.donor)
    system = g.objects("hkpPhysicsSystem")[0]
    ea = g.objects("EAMaterialArray")[0]
    names = [n for s, n in g.classnames]
    rbs, mats, report = [], [], []
    for i, b in enumerate(bodies):
        verts, tris, dropped = b["verts"], b["tris"], 0
        if len(tris):
            verts, tris, dropped = hk.weld(verts, tris)
        if not len(tris) and not b["convex"]:
            report.append({"body": i, "skipped": "empty"})
            continue
        e, lo, hi = make_ext(tpl, verts, tris, b["convex"])
        code, info, kids = ext_mopp(e, len(tris) > 0)
        cb = Block("hkpMoppCode", bytes(tpl.code.data[:0x30]))
        hk.set_mopp(cb, code, info)
        tree = Block("hkpMoppBvTreeShape", bytes(tpl.tree.data))
        tree.ptrs[TREE_CODE] = ("g", cb)
        tree.ptrs[TREE_CHILD] = ("g", e)
        rb = Block("hkpRigidBody", bytes(tpl.body.data))
        rb.ptrs[RB_SHAPE] = ("g", tree)
        rb.set_array(RB_PROPS, Block(None, struct.pack("<IIq", hk.EA_MATERIAL_PROPERTY, 0, len(rbs) + 1)), 1)
        c, h = (lo + hi) / 2, (hi - lo) / 2
        rb.set("f", RB_RADIUS, float(np.linalg.norm(c) + np.linalg.norm(h)))
        rbs.append(rb)
        m = b.get("material")
        mats.append(Block("EAMaterial", struct.pack("<8I", *m, *([0] * (8 - len(m))))) if m else None)
        chk = d3.verdict(hk.mopp_check(code, info, kids, samples=True))
        report.append({"body": i, "triangles": int(len(tris)), "vertices": int(len(verts)), "dropped": int(dropped),
                       "convex": len(b["convex"]), "material": list(m[:3]) if m else None,
                       "mopp_bytes": len(code), "mopp": chk, "lost": b.get("lost", [])})
    arr = Block(None, bytes(4 * len(rbs)))
    for k, rb in enumerate(rbs):
        arr.ptrs[4 * k] = ("g", rb)
    system.set_array(0x08, arr, len(rbs))
    marr = Block(None, bytes(4 * len(mats)))
    for k, m in enumerate(mats):
        if m is not None:
            marr.ptrs[4 * k] = ("g", m)
    ea.set_array(0x00, marr, len(mats))
    for blk in g.order():
        if blk.cls and blk.cls not in names:
            g.classnames.append((DS2_SIGNATURES[blk.cls], blk.cls))
            names.append(blk.cls)
    return g, report


def translate_bodies(bodies, move):
    move = np.asarray(move, np.float64)
    for b in bodies:
        b["verts"] = b["verts"] + move
        b["convex"] = [hk.wrap(c, None, move) for c in b["convex"]]


# ---------------------------------------------------------------- validation

def validate_packfile(data):
    """Container checks written without ds1_havok: header, sections, fixups inside the data, objects named."""
    problems = []
    m1, m2, tag, ver = struct.unpack_from("<4I", data, 0)
    if (m1, m2) != (0x57E0E057, 0x10C0C010):
        return ["bad magic"]
    if ver != 6 or data[4 * 4:4 * 4 + 4] != b"\x04\x01\x00\x01":
        problems.append("version %d / layout %s" % (ver, data[16:20].hex()))
    if not data[0x28:0x38].startswith(b"Havok-6.5.0-r1"):
        problems.append("version string %r" % data[0x28:0x38])
    nsec = struct.unpack_from("<I", data, 0x14)[0]
    secs = {}
    for i in range(nsec):
        h = 0x40 + 0x30 * i
        name = data[h:h + 19].split(b"\0")[0].decode()
        start, *rel = struct.unpack_from("<7I", data, h + 20)
        secs[name] = (start, rel)
        if start + rel[-1] > len(data):
            problems.append("%s runs past the file" % name)
    start, (loc, glob, virt, exp, imp, end) = secs["__data__"]
    cstart, crel = secs["__classnames__"]
    classes = {}
    p = cstart
    while p + 5 < cstart + crel[0] and data[p] != 0xFF:
        sig = struct.unpack_from("<I", data, p)[0]
        e = data.index(b"\0", p + 5)
        classes[p + 5 - cstart] = (sig, data[p + 5:e].decode())
        p = e + 1
    objects = {}
    for o in range(start + virt, start + exp - 11, 12):
        src, sec, off = struct.unpack_from("<3I", data, o)
        if src == 0xFFFFFFFF:
            continue
        if off not in classes:
            problems.append("object %#x names no class" % src)
        else:
            objects[src] = classes[off][1]
            want = DS2_SIGNATURES.get(classes[off][1])
            if want is not None and want != classes[off][0]:
                problems.append("class %s signature %08X" % (classes[off][1], classes[off][0]))
    for o in range(start + loc, start + glob - 7, 8):
        src, dst = struct.unpack_from("<2I", data, o)
        if src != 0xFFFFFFFF and (src >= loc or dst >= loc or src % 4):
            problems.append("local fixup %#x -> %#x outside the data" % (src, dst))
    for o in range(start + glob, start + virt - 11, 12):
        src, sec, dst = struct.unpack_from("<3I", data, o)
        if src != 0xFFFFFFFF and (sec != 2 or dst not in objects or src >= loc):
            problems.append("global fixup %#x -> %d:%#x is not an object" % (src, sec, dst))
    counts = Counter(objects.values())
    return problems, dict(counts)


def validate_file(data):
    problems, counts = validate_packfile(data)
    g = Graph.read(data)
    if g.write() != data:
        problems.append("rewrite differs")
    bodies = []
    for i, (rb, tree, cb, e) in enumerate(d3.zone_bodies(g)):
        kids = d3.children(e)
        code, info = d3.code_of(cb)
        v = d3.verdict(hk.mopp_check(code, info, kids, samples=True))
        if not v["ok"]:
            problems.append("body %d MOPP misses children" % i)
        bodies.append({"children": len(kids), "mopp": v})
    if len(bodies) != counts.get("hkpRigidBody", 0):
        problems.append("%d rigid bodies, %d zone bodies" % (counts.get("hkpRigidBody", 0), len(bodies)))
    return {"problems": problems, "objects": counts, "bodies": bodies}


def pieces_world(bodies_list):
    """Sorted AABBs (mm) of every triangle and convex piece, to compare DS1 input and DS2 output."""
    out = []
    for v, t, shapes in bodies_list:
        for tri in t:
            p = v[tri]
            out.append(("t",) + tuple(np.round(np.r_[p.min(0), p.max(0)] * 1000).astype(int)))
        for s in shapes:
            m = hk.shape_mesh(s)
            if m is not None:
                out.append(("c",) + tuple(np.round(np.r_[m[0].min(0), m[0].max(0)] * 1000).astype(int)))
    return Counter(out)


def ds2_pieces(data):
    g = Graph.read(data)
    out = []
    for rb, tree, cb, e in d3.zone_bodies(g):
        v, t = d3.mesh_of(e)
        shapes, ns = e.array(EXT_SHAPES)
        convex = []
        for k in range(ns):
            ab, na = shapes.ptr(4 * k).array(0x08)
            convex += [ab.ptr(4 * c) for c in range(na)]
        out.append((v, t, convex))
    return out


def compare_geometry(ds1_bodies_, ds2_data, tol_mm=1):
    """Every DS1 piece (triangles welded, degenerate ones dropped) must reappear in the DS2 file."""
    src = []
    for b in ds1_bodies_:
        v, t = b["verts"], b["tris"]
        if len(t):
            v, t, _ = hk.weld(v, t)
        src.append((v, t, b["convex"]))
    a, b = pieces_world(src), pieces_world(ds2_pieces(ds2_data))
    missing = a - b
    extra = b - a
    return {"pieces_in": sum(a.values()), "pieces_out": sum(b.values()), "missing": sum(missing.values()),
            "extra": sum(extra.values())}


# ---------------------------------------------------------------- commands

def parse_material_overrides(items):
    out = {}
    for s in items or ():
        cat, rest = s.split("=")
        out[int(cat)] = tuple(int(x, 0) for x in rest.split(","))
    return out


def convert_data(data, tpl, overrides, move=None):
    """One DS2 packfile from one DS1 packfile, or from a list of them (bodies concatenated)."""
    bodies = [b for d in ([data] if isinstance(data, (bytes, bytearray)) else data) for b in ds1_bodies(d)]
    for b in bodies:
        b["ds1_material"] = b["material"]
        b["material"] = ds2_material(b["material"], overrides)
    if move is not None:
        translate_bodies(bodies, move)
    g, report = build_ds2(bodies, tpl)
    out = g.write()
    val = validate_file(out)
    val["geometry"] = compare_geometry(bodies, out)
    for r, b in zip(report, bodies):
        r["ds1_material"] = list(b["ds1_material"][:3]) if b["ds1_material"] else None
    return out, report, val


def ds2_asset_path(level, zone, name):
    return "environs\\%s\\%s\\opt\\export\\%s\\%s" % (level, zone, zone, name.replace(".WIN", ".win"))


def shdr_words(type_hash, resource_id, size, tag=None):
    """SHDR body words +4..+0x20 as DS2 writes them for a small resource. Retail +0x1C holds an unknown per-asset
    hash that a MetaModel dependency repeats at +0x18; the resource id stands in, as the geometry side does."""
    return ["%08x" % w for w in (0x5393AC01, 0x00010010, type_hash, resource_id, resource_id, resource_id,
                                 resource_id if tag is None else tag, size)]


def engine_hash(text):
    h = 0
    for ch in text.lower():
        h = (h * 0x1003F + ord(ch)) & 0xFFFFFFFF
    return h


def convert_zone(stream, out_dir, tpl, overrides=None, move=None, separate=False):
    """Zone collision files of a DS1 stream as DS2 HKX. By default all DS1 files merge into one
    opt_collision1.hka.win under the first file's resource id, because a DS2 zone MetaModel has a single
    CollisionHavok4Part. Returns (ok, manifest rows)."""
    assets = zone_collision_assets(stream)
    groups = [[a] for a in assets] if separate else ([assets] if assets else [])
    rows, ok = [], bool(groups)
    for group in groups:
        meta = group[0][0]
        name = meta["path"].rsplit("\\", 1)[-1].replace(".WIN", ".win")
        out, report, val = convert_data([d for m, d in group], tpl, overrides or {}, move)
        (Path(out_dir) / name).write_bytes(out)
        good = not val["problems"] and val["geometry"]["missing"] == 0 and all(
            r.get("mopp", {"ok": True})["ok"] for r in report)
        ok &= good
        rows.append({
            "file": name, "bytes": len(out), "ok": good, "ds1_assets": [m["path"] for m, d in group],
            "ds1_resource_ids": ["%08x" % m["resource_id"] for m, d in group],
            "ds2_shdr": {"type": "HKX", "type_id": "%08x" % HKX_TYPE, "rid": "%08x" % meta["resource_id"],
                         "name": name.rsplit(".", 1)[0], "path": meta["path"].replace(".WIN", ".win"),
                         "shdr_words": shdr_words(HKX_TYPE, meta["resource_id"], len(out))},
            "bodies": report, "validation": val})
        log("%s: %d bodies from %d DS1 file(s), %s, geometry %s, problems %s", name, len(report), len(group),
            "ok" if good else "FAILED", val["geometry"], val["problems"] or "none")
    return ok, rows


def cmd_convert(a):
    refuse_game_folder(a.out)
    out_dir = Path(a.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    tpl = Templates(load_donors(a.donor))
    ok, rows = convert_zone(a.stream, out_dir, tpl, parse_material_overrides(a.material), a.translate, a.separate)
    if not rows:
        log("%s holds no zone collision", a.stream)
    manifest = {"zone": Path(a.stream).stem, "source": str(a.stream), "files": rows}
    (out_dir / "collision_manifest.json").write_text(json.dumps(manifest, indent=1), encoding="utf-8")
    return 0 if ok else 1


# ---------------------------------------------------------------- MetaModel

MM_MAGIC = b"ldMM"


def metamodel_dependencies(mm):
    """(offset, type hash, resource id) of each 0x20-byte dependency entry: +0 hash, +4 id, +8 type, +0xC..+0x14
    id again, +0x18 the target's SHDR +0x1C word. The table runs from header +0x34 to +0x38."""
    if mm[:4] != MM_MAGIC:
        raise ValueError("not a DS2 MetaModel")
    start, end = struct.unpack_from("<II", mm, 0x34)
    return [(o, struct.unpack_from("<I", mm, o + 8)[0], struct.unpack_from("<I", mm, o + 4)[0])
            for o in range(start, end, 0x20)]


def patch_metamodel(mm, hkx_id, hkx_tag=None, old_id=None):
    """Point a zone MetaModel's collision dependency (type HKX) at our packfile. The NAV needs no MetaModel
    reference: NavManager loads it as its own stream asset. Returns (bytes, number of entries changed)."""
    out = bytearray(mm)
    changed = 0
    for o, t, rid in metamodel_dependencies(mm):
        if t != MM_HKX_TYPE or (old_id is not None and rid != old_id):
            continue
        for k in (4, 0xC, 0x10, 0x14):
            struct.pack_into("<I", out, o + k, hkx_id)
        struct.pack_into("<I", out, o + 0x18, hkx_id if hkx_tag is None else hkx_tag)
        changed += 1
    return bytes(out), changed


def cmd_patch_metamodel(a):
    refuse_game_folder(a.out)
    mm = Path(a.metamodel).read_bytes()
    rid = int(a.hkx_id, 16)
    out, n = patch_metamodel(mm, rid, int(a.tag, 16) if a.tag else None, int(a.old_id, 16) if a.old_id else None)
    if n != 1:
        log("expected one HKX dependency, changed %d", n)
    Path(a.out).write_bytes(out)
    for o, t, r in metamodel_dependencies(out):
        log("dependency +0x%X type %08x id %08x", o, t, r)
    return 0 if n == 1 else 1


def cmd_convert_file(a):
    refuse_game_folder(a.out)
    tpl = Templates(load_donors(a.donor))
    out, report, val = convert_data(Path(a.file).read_bytes(), tpl, parse_material_overrides(a.material),
                                    a.translate)
    Path(a.out).write_bytes(out)
    print(json.dumps({"bodies": report, "validation": val}, indent=1))
    return 0 if not val["problems"] and not val["geometry"]["missing"] else 1


def cmd_selftest(a):
    """Rebuild retail DS2 zone files through build_ds2 from their own geometry. Same classes, same body count,
    same geometry; only MOPP bytes and the +0x190 radius may differ."""
    tpl = Templates(load_donors(a.donor))
    files = []
    for x in a.paths or [str(DS2_WORK)]:
        x = Path(x)
        files += sorted(f for f in x.rglob("*opt_collision*") if f.is_file()) if x.is_dir() else [x]
    totals = Counter()
    for f in files:
        data = f.read_bytes()
        g = Graph.read(data)
        totals["roundtrip_ok" if g.write() == data else "roundtrip_bad"] += 1
        bodies, mats = [], {}
        ea = g.objects("EAMaterialArray")
        mb, nm = ea[0].array(0) if ea else (None, 0)
        for i, (rb, tree, cb, e) in enumerate(d3.zone_bodies(g)):
            v, t = d3.mesh_of(e)
            shapes, ns = e.array(EXT_SHAPES)
            convex = []
            for k in range(ns):
                ab, na = shapes.ptr(4 * k).array(0x08)
                convex += [copy_shape(ab.ptr(4 * c), {}) for c in range(na)]
            m = mb.ptr(4 * i) if mb is not None and i < nm else None
            bodies.append({"verts": v, "tris": t, "convex": convex,
                           "material": struct.unpack_from("<8I", m.data) if m is not None else None})
        try:
            new, report = build_ds2(bodies, tpl)
        except ValueError as ex:
            totals["rebuild_skipped"] += 1
            log("%s: skipped, %s", f.name, ex)
            continue
        out = new.write()
        val = validate_file(out)
        geo = compare_geometry(bodies, out)
        same_mats = [struct.unpack_from("<8I", x.data) for x in Graph.read(out).objects("EAMaterial")] == \
                    [struct.unpack_from("<8I", x.data) for x in g.objects("EAMaterial")]
        good = not val["problems"] and geo["missing"] == 0 and geo["extra"] == 0 and same_mats
        totals["rebuild_ok" if good else "rebuild_bad"] += 1
        if not good:
            log("%s: %s %s materials %s", f.name, val["problems"], geo, same_mats)
    log("selftest over %d files: %s", len(files), dict(totals))
    return 0 if not totals["roundtrip_bad"] and not totals["rebuild_bad"] else 1


def cmd_validate(a):
    bad = 0
    for p in a.files:
        r = validate_file(Path(p).read_bytes())
        bad += bool(r["problems"])
        print(json.dumps({"file": p, **r}))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("convert", "convert-file"):
        p = sub.add_parser(name)
        p.add_argument("stream" if name == "convert" else "file")
        p.add_argument("out")
        p.add_argument("--translate", type=float, nargs=3)
        p.add_argument("--donor", nargs="*", help="DS2 retail zone .hka files instead of the default donors")
        p.add_argument("--material", nargs="*", help="DS1 category=cat,flags,id e.g. 6=6,0x2D778C58,43")
        if name == "convert":
            p.add_argument("--separate", action="store_true", help="one DS2 file per DS1 file instead of one merged")
    p = sub.add_parser("patch-metamodel")
    p.add_argument("metamodel")
    p.add_argument("out")
    p.add_argument("--hkx-id", required=True, help="resource id of our HKX (hex), e.g. the DS1 opt_collision1 id")
    p.add_argument("--tag", help="SHDR +0x1C word of that HKX if it is not the id (hex)")
    p.add_argument("--old-id", help="only replace this dependency id (hex)")
    p = sub.add_parser("selftest")
    p.add_argument("paths", nargs="*")
    p.add_argument("--donor", nargs="*")
    p = sub.add_parser("validate")
    p.add_argument("files", nargs="+")
    a = ap.parse_args()
    return {"convert": cmd_convert, "convert-file": cmd_convert_file, "selftest": cmd_selftest,
            "validate": cmd_validate, "patch-metamodel": cmd_patch_metamodel}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
