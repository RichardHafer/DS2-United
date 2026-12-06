"""Light a converted DS1 zone in DS2 with a zone-level LightTOC.

DS1 retail zones have no baked light: the LightMapSampler of every material names the placeholder texture
lightmap_ycocg and the engine swaps the effect to its _nolightmap partner, so a room is lit by the runtime
lights of the chapter LightTOC times the zone's AO maps. DS2 keeps that material path (same strings and
placeholder in deadspace2.exe) and adds per-zone LightTOCs: most retail zone streams carry one, loaded and
unloaded with the zone by EARS::LightingManager::LoadResource.

This tool picks the DS1 chapter lights that reach the zone, rewrites them in the DS2 record layout and writes a
LightTOC payload plus a copy of the zone's stream manifest with the LightTOC added before the NAV.

LightTOC (both games): header magic 0x000540F2, u32 record offset (0x10), u32 box light offset (0 when none),
u16 light count, u16 box light count; lights follow, box lights (304 bytes, DS2 only) after them.
Light record, DS1 0x90 / DS2 0xA0:
  +0x00 GUID, +0x10 row-major world matrix (row 3 = position), +0x50 u32 0, +0x54 u8 type, +0x56 u16 flags;
  DS2 inserts a u32 at +0x58 (0 in all 21,982 retail records), so every later DS1 field moves by 4:
  colour RGBA bytes DS1 +0x58 / DS2 +0x5C, wrap +0x5C/+0x60, intensity +0x60/+0x64, specular +0x64/+0x68,
  range +0x68/+0x6C, cone +0x6C/+0x70, inner +0x70/+0x74, +0x74/+0x78, +0x78/+0x7C, shadow colour bytes
  +0x7C/+0x80, name DS1 +0x80 (16 bytes) / DS2 +0x84 (28 bytes, retail names are at most 15 characters).
  PC retail: LightingManager::LoadResource loop at 0x007C0DD0 (u16 version 5 at +2, lights [+4] stride 0xA0,
  count u16 +0xC, box lights [+8] count u16 +0xE, GUID lookup 0x007BEC40, an existing GUID is only AddRef'd);
  CreateLight 0x007C0950 skips AddLightToWorld when flags & 0x2000; EARSLight ctor 0x007842E0 reads the
  matrix with movaps (records must stay 16-byte aligned), colour bytes +0x5C..+0x5F scaled by intensity +0x64,
  and +0x58 as an optional resource id (0 = engine default, like every retail light).

usage:
  python tools/ds1_to_ds2_light.py convert GEOMETRY_ZONE_DIR -o OUT_DIR [--chapter DS1_CHAPTER.str]
         [--stream-manifest MANIFEST | --translate X,Y,Z] [--ambient 0.03] [--margin 1] [--keys]
  python tools/ds1_to_ds2_light.py batch GEOMETRY_OUT -o OUT_ROOT --manifests STREAM_ZONES_DIR
  python tools/ds1_to_ds2_light.py check LIGHTTOC [--retail]
  python tools/ds1_to_ds2_light.py retail                      roundtrip every retail DS2 LightTOC
"""
import argparse
import json
import math
import struct
import sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from ds2_paths import MODDING_TOOLS, WORK  # noqa: E402

sys.path.insert(0, str(MODDING_TOOLS))

MAGIC = 0x000540F2
DS1_SIZE, DS2_SIZE, BOX_SIZE = 0x90, 0xA0, 304
DS1_CHAPTER = Path("W:/SteamLibrary/steamapps/common/Dead Space/ch01_flt/ch01_flt.str")
CATALOG = HERE.parent / "analysis" / "catalog" / "assets.jsonl"
TYPE_NAMES = {1: "key", 2: "ambient", 3: "point", 4: "spot", 6: "fixture", 7: "sh_probe", 11: "type11"}
VIEW_CAP = 32  # lights per class per view in DS1 (0x0071E745); DS2 cap not traced
# DS2 retail ambient (type 2): 59 records, all at range 100 with these cone/inner/+0x78 values
DS2_AMBIENT_TAIL = (100.0, 0.785398, 0.1, 0.001745)
# 57 of 59 retail ambients; DS1 ambients use 0x800B, which DS2 never does. 0x2000 = start disabled
# (CreateLight skips AddLightToWorld), set on a handful of retail lights only.
AMBIENT_FLAGS = 0xC00B
SAME_SPOT = 0.05  # metres


def refuse_game(path):
    p = str(Path(path).resolve()).replace("\\", "/").lower()
    for root in ("steamapps/common/dead space",):
        if root in p:
            raise SystemExit("refusing to write below a game folder: %s" % path)


# --- LightTOC ----------------------------------------------------------------

DS1_BOX_SIZE = 288   # ch02_med: 743 lights end at 0x1A200, its one box light fills the last 0x120 bytes


def read_toc(data, size):
    magic, first, boxes_at, counts = struct.unpack_from("<4I", data, 0)
    if magic != MAGIC:
        raise ValueError("not a LightTOC (magic %08X)" % magic)
    n, nbox = counts & 0xFFFF, counts >> 16
    first = first or 0x10
    if size == DS1_SIZE and not boxes_at and (len(data) - first) % size == 0:
        # DS1 ch04_brg has an odd count word; the file size holds there
        n = (len(data) - first) // size
    end = first + n * size
    if boxes_at and boxes_at != end:
        raise ValueError("box light offset %X, lights end at %X" % (boxes_at, end))
    box = DS1_BOX_SIZE if size == DS1_SIZE else BOX_SIZE
    if len(data) != end + nbox * box:
        raise ValueError("size %d, expected %d" % (len(data), end + nbox * box))
    lights = [data[first + k * size:first + (k + 1) * size] for k in range(n)]
    boxes = [data[end + k * box:end + (k + 1) * box] for k in range(nbox)]
    return data[:0x10], lights, boxes


def write_toc(lights, boxes=(), header=None):
    if len(lights) > 0xFFFF or len(boxes) > 0xFFFF:
        raise ValueError("too many lights")
    first = 0x10
    if header is not None:
        first = struct.unpack_from("<I", header, 4)[0]
    end = 0x10 + len(lights) * DS2_SIZE
    head = struct.pack("<4I", MAGIC, first, end if boxes else 0, len(lights) | (len(boxes) << 16))
    return head + b"".join(lights) + b"".join(boxes)


def ds1_to_ds2(rec):
    if len(rec) != DS1_SIZE:
        raise ValueError("DS1 light record must be 0x90 bytes")
    name = rec[0x80:0x90]
    return rec[:0x58] + bytes(4) + rec[0x58:0x80] + name + bytes(12)


def ds2_to_ds1(rec):
    if len(rec) != DS2_SIZE:
        raise ValueError("DS2 light record must be 0xA0 bytes")
    return rec[:0x58] + rec[0x5C:0x84] + rec[0x84:0x94]


def light_info(rec, ds2=True):
    o = 4 if ds2 else 0
    name_at = 0x84 if ds2 else 0x80
    f = struct.unpack_from("<7f", rec, 0x5C + o)
    return {"guid": "-".join("%08X" % w for w in struct.unpack_from("<4I", rec, 0)),
            "name": rec[name_at:name_at + 16].split(b"\0")[0].decode("latin1"),
            "type": rec[0x54], "flags": "%04X" % struct.unpack_from("<H", rec, 0x56)[0],
            "pos": [round(v, 3) for v in struct.unpack_from("<3f", rec, 0x40)],
            "colour": rec[0x58 + o:0x5C + o].hex(), "wrap": round(f[0], 4), "intensity": round(f[1], 4),
            "specular": round(f[2], 4), "range": round(f[3], 4), "cone": round(f[4], 4), "inner": round(f[5], 4),
            "shadow": rec[0x7C + o:0x80 + o].hex()}


# --- archives ----------------------------------------------------------------

def stream_resources(path, want):
    import ds2str
    from ds2_assets import assets
    st = ds2str.StreamSet(str(path))
    for meta, pieces in assets(st):
        if meta["type"] in want:
            yield meta, st.asset_payload(pieces, meta["size"])


def retail_tocs():
    """Every retail DS2 LightTOC, (archive, payload)."""
    seen = set()
    for line in CATALOG.open(encoding="utf-8"):
        d = json.loads(line)
        if d["type"] != "LightTOC" or d["archive"] in seen:
            continue
        seen.add(d["archive"])
        for meta, payload in stream_resources(WORK / d["archive"].replace("\\", "/"), {"LightTOC"}):
            yield d["archive"], payload


# --- zone geometry -----------------------------------------------------------

def zone_box(zone_dir):
    """Union of the DS2 v50 Mesh AABBs (+0xC0 min, +0xD0 max) in a geometry out folder."""
    lo, hi = [math.inf] * 3, [-math.inf] * 3
    meshes = sorted(Path(zone_dir).glob("*.Mesh"))
    if not meshes:
        raise SystemExit("no Mesh in %s" % zone_dir)
    for m in meshes:
        data = m.read_bytes()
        a, b = struct.unpack_from("<3f", data, 0xC0), struct.unpack_from("<3f", data, 0xD0)
        lo = [min(x, y) for x, y in zip(lo, a)]
        hi = [max(x, y) for x, y in zip(hi, b)]
    return lo, hi


def zone_spheres(zone_dir):
    """Bounding spheres of every sub-mesh (count +0x34, records +0x50, 0xC0 each, sphere at +0x10)."""
    out = []
    for m in sorted(Path(zone_dir).glob("*.Mesh")):
        data = m.read_bytes()
        n, at = struct.unpack_from("<I", data, 0x34)[0], struct.unpack_from("<I", data, 0x50)[0]
        if at + n * 0xC0 > len(data):
            raise SystemExit("%s: sub-mesh table out of range" % m.name)
        out += [struct.unpack_from("<4f", data, at + k * 0xC0 + 0x10) for k in range(n)]
    return out


def reaches_parts(p, r, spheres, margin):
    return any(math.dist(p, s[:3]) <= r + s[3] + margin for s in spheres)


def sphere_hits_box(p, r, lo, hi):
    d2 = sum(max(lo[i] - p[i], 0, p[i] - hi[i]) ** 2 for i in range(3))
    return d2 <= r * r


def name_prefix(name):
    return name.split("_")[0].lower() + "_" if "_" in name else ""


# --- commands ----------------------------------------------------------------

def ds1_chapter_lights(chapter):
    tocs = list(stream_resources(chapter, {"LightTOC"}))
    if len(tocs) != 1:
        raise SystemExit("expected one LightTOC in %s, found %d" % (chapter, len(tocs)))
    meta, payload = tocs[0]
    _, lights, boxes = read_toc(payload, DS1_SIZE)
    if boxes:
        # DS1 box lights are not converted yet (layout differs from DS2's 0x130 record); the point and spot lights are
        print("warning: %d DS1 box light(s) in %s left out" % (len(boxes), chapter))
    return meta, lights


def select(lights, lo, hi, margin, keys, spheres=()):
    """Lights whose range reaches the zone box, plus the area ambient named like the zone's lights."""
    blo, bhi = [v - margin for v in lo], [v + margin for v in hi]
    picked, ambients = [], []
    for rec in lights:
        L = light_info(rec, ds2=False)
        t = L["type"]
        if t == 2:
            ambients.append(rec)
            continue
        if L["intensity"] <= 0:
            continue
        if t == 1:
            if keys:
                picked.append((rec, "key light, global"))
            continue
        if t == 7:
            # SH probes: DS1 places them at the origin with range 100; only take one that sits in the zone
            if sphere_hits_box(L["pos"], 0.0, blo, bhi):
                picked.append((rec, "sh probe inside zone"))
            continue
        if sphere_hits_box(L["pos"], max(L["range"], 0.0), blo, bhi) and (
                not spheres or reaches_parts(L["pos"], max(L["range"], 0.0), spheres, margin)):
            inside = sphere_hits_box(L["pos"], 0.0, blo, bhi)
            picked.append((rec, "centre inside zone" if inside else "range reaches zone"))
    # DS1 keeps alternative sets (ws_* and ws_bkt_*) at the same spots and switches them by AnimateLight;
    # without that logic only the first light of each spot stays
    kept, spots, dropped = [], [], []
    for rec, why in picked:
        L = light_info(rec, ds2=False)
        twin = next((S for S in spots if S["type"] == L["type"]
                     and math.dist(S["pos"], L["pos"]) < SAME_SPOT), None)
        if twin:
            dropped.append((L["name"], twin["name"]))
            continue
        spots.append(L)
        kept.append((rec, why))
    picked = kept
    prefixes = Counter(name_prefix(light_info(r, False)["name"]) for r, why in picked
                       if sphere_hits_box(light_info(r, False)["pos"], 0.0, blo, bhi))
    prefixes.pop("", None)
    amb = None
    if prefixes:
        top = prefixes.most_common(1)[0][0]
        named = [r for r in ambients if light_info(r, False)["name"].lower() == top + "ambient"]
        named = named or [r for r in ambients if light_info(r, False)["name"].lower().startswith(top)]
        if named:
            amb = max(named, key=lambda r: light_info(r, False)["intensity"])
    return picked, amb, prefixes, dropped


def make_ambient(src_ds2, centre, floor, zone):
    """DS2 ambients all use range 100 around their position; keep the DS1 colour, centre it on the zone.
    Each zone gets its own GUID: lights are shared by GUID, so a second zone would reuse the first one's centre."""
    import zlib
    rec = bytearray(src_ds2)
    w1 = struct.unpack_from("<I", rec, 4)[0] ^ zlib.crc32(zone.encode("latin1"))
    struct.pack_into("<I", rec, 4, w1)
    struct.pack_into("<3f", rec, 0x40, *centre)
    inten = struct.unpack_from("<f", rec, 0x64)[0]
    struct.pack_into("<f", rec, 0x64, max(inten, floor))
    struct.pack_into("<4f", rec, 0x6C, *DS2_AMBIENT_TAIL)
    struct.pack_into("<H", rec, 0x56, AMBIENT_FLAGS)
    return bytes(rec), inten


def synth_ambient(centre, floor, zone):
    """A plain white ambient for zones without a named DS1 ambient. GUID built from the zone name."""
    import zlib
    h = zlib.crc32(zone.encode("latin1"))
    rec = bytearray(DS2_SIZE)
    struct.pack_into("<4I", rec, 0, 0x4C443141, h, 0x544E4241, 0x30315344)  # 'A1DL', 'ABNT', 'DS10'
    struct.pack_into("<16f", rec, 0x10, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, centre[0], centre[1], centre[2], 1)
    rec[0x54], rec[0x56:0x58] = 2, struct.pack("<H", AMBIENT_FLAGS)
    rec[0x5C:0x60] = bytes((0xFF, 0xFF, 0xFF, 0xFF))
    struct.pack_into("<3f", rec, 0x60, 0.0, floor, 1.0)
    struct.pack_into("<4f", rec, 0x6C, *DS2_AMBIENT_TAIL)
    struct.pack_into("<f", rec, 0x7C, 1.0)
    rec[0x80:0x84] = bytes((0, 0, 0, 0xB2))
    name = (zone[:11] + "_amb").encode("latin1")[:15]
    rec[0x84:0x84 + len(name)] = name
    return bytes(rec)


def translate(rec, offset):
    rec = bytearray(rec)
    p = struct.unpack_from("<3f", rec, 0x40)
    struct.pack_into("<3f", rec, 0x40, *(p[i] + offset[i] for i in range(3)))
    return bytes(rec)


# One ambient for the whole level. DS2 draws every loaded ambient light as its own additive pass and ignores
# its range (retail chapter ambients sit at the origin with range 100 while most of the chapter lies farther
# away), so one ambient per zone added up: seven of them were live at once in the 28.11. test dump.
# A shared GUID makes every zone TOC reference the same light, which the loader only ref-counts.
GLOBAL_AMBIENT_GUID = (0x4C443141, 0x424F4C47, 0x544E4241, 0x30315344)  # 'A1DL' 'GLOB' 'ABNT' 'DS10'
GLOBAL_AMBIENT_COLOUR = (0xD1, 0xE6, 0xCE)  # DS1 ch01 hb/ws/fl/hallB ambient colour


def global_ambient(intensity, colour=GLOBAL_AMBIENT_COLOUR):
    rec = bytearray(synth_ambient((0.0, 0.0, 0.0), intensity, "level"))
    struct.pack_into("<4I", rec, 0, *GLOBAL_AMBIENT_GUID)
    rec[0x5C:0x60] = bytes(colour) + bytes((0xFF,))
    name = b"ds1_global_amb"
    rec[0x84:0xA0] = name + bytes(0x1C - len(name))
    return bytes(rec)


_HOME = {}


def zone_geometry_trees(root):
    """KD-tree of triangle corners and centres per converted zone below root (DS1 coordinates)."""
    root = str(Path(root).resolve())
    if root not in _HOME:
        import numpy as np
        from scipy.spatial import cKDTree
        import ds1_to_ds2_geo as geo
        trees = {}
        for zdir in sorted(Path(root).iterdir()):
            pts = []
            for m in sorted(zdir.glob("*.Mesh")) if zdir.is_dir() else []:
                d = m.read_bytes()
                rid = int(m.stem.rsplit("_", 1)[1], 16)
                vols = list(zdir.glob("*_%08x.MeshVolatile" % (~rid & 0xFFFFFFFF)))
                if not vols:
                    continue
                for sub in geo.decode_v50(d, vols[0].read_bytes()):
                    tri = sub["positions"][sub["triangles"]].astype(float)
                    if len(tri):
                        pts += [tri.reshape(-1, 3), tri.mean(1)]
            if pts:
                trees[zdir.name] = cKDTree(np.concatenate(pts))
        _HOME[root] = trees
    return _HOME[root]


def home_zones(pos, trees, slack=1.0):
    """Zones whose geometry is nearest to a light (within slack metres of the nearest one)."""
    dist = {z: float(t.query(pos)[0]) for z, t in trees.items()}
    best = min(dist.values())
    return {z for z, d in dist.items() if d <= best + slack}, best


def cmd_convert(args):
    zone_dir = Path(args.zone_dir)
    out = Path(args.out)
    refuse_game(out)
    zone = zone_dir.name
    manifest = None
    offset = [0.0, 0.0, 0.0]
    if args.stream_manifest:
        manifest = json.loads(Path(args.stream_manifest).read_text(encoding="utf-8"))
        t = (manifest.get("zone") or {}).get("translate")
        if t:
            offset = [float(v) for v in t]
    if args.translate:
        offset = [float(v) for v in args.translate.split(",")]
    lo, hi = zone_box(zone_dir)
    meta, lights = ds1_chapter_lights(Path(args.chapter))
    picked, amb, prefixes, dropped = select(lights, lo, hi, args.margin, args.keys, zone_spheres(zone_dir))
    centre = [(lo[i] + hi[i]) / 2 for i in range(3)]
    not_home = []
    if getattr(args, "home_only", False):
        # DS1 switched every area's lights on and off by AnimateLight; DS2 keeps a TOC's lights on while
        # the zone is loaded, so a light only goes into the zone it sits in, not every zone it reaches
        trees = zone_geometry_trees(zone_dir.parent)
        kept = []
        for rec, why in picked:
            L = light_info(rec, False)
            home, dist = home_zones(L["pos"], trees)
            if zone in home:
                kept.append((rec, why + ", home zone"))
            else:
                not_home.append((L["name"], sorted(home), round(dist, 2)))
        picked = kept

    rows, recs = [], []
    for rec, why in picked:
        new = translate(ds1_to_ds2(rec), offset)
        recs.append(new)
        rows.append(dict(light_info(new), reason=why, ds1_pos=light_info(rec, False)["pos"]))
    if getattr(args, "ambient_mode", "zone") == "global":
        if args.ambient > 0:
            new = global_ambient(args.ambient)
            recs.append(new)
            rows.append(dict(light_info(new), reason="level ambient, shared GUID", ds1_pos=None))
    elif amb is not None:
        new, old = make_ambient(ds1_to_ds2(amb), centre, args.ambient, zone)
        new = translate(new, offset)
        recs.append(new)
        rows.append(dict(light_info(new), reason="area ambient (DS1 intensity %.3g, floor %.3g)" % (old, args.ambient),
                         ds1_pos=light_info(amb, False)["pos"]))
    elif args.ambient > 0:
        new = translate(synth_ambient(centre, args.ambient, zone), offset)
        recs.append(new)
        rows.append(dict(light_info(new), reason="synthetic ambient, no DS1 area ambient found", ds1_pos=None))

    guids = [r[:16] for r in recs]
    if len(set(guids)) != len(guids):
        raise SystemExit("duplicate light GUIDs in the selection")
    payload = write_toc(recs)
    out.mkdir(parents=True, exist_ok=True)
    toc_name = "%s.lights.toc" % zone
    (out / toc_name).write_bytes(payload)

    entry = {"type": "LightTOC", "name": "LightTOC", "payload": str((out / toc_name).resolve()),
             "size": len(payload), "guid": "00000000-00000000-00000000-00000000"}
    if manifest is not None:
        folder = manifest["stream"]
        entry["path"] = folder + "\\" + zone + ".lights.toc"
        res = [r for r in manifest["resources"] if r["type"] != "LightTOC"]
        at = next((i for i, r in enumerate(res) if r["type"] in ("NAV", "BNK", "MetaModel", "SimGroup")), len(res))
        res.insert(at, entry)
        patched = dict(manifest, resources=res)
        (out / "stream_manifest.json").write_bytes(json.dumps(patched, indent=1).encode())
    else:
        entry["path"] = "randomizer\\%s\\%s.lights.toc" % (zone, zone)
    (out / "lighttoc_resource.json").write_bytes(json.dumps(entry, indent=1).encode())

    by_type = Counter(TYPE_NAMES.get(r["type"], str(r["type"])) for r in rows)
    report = {"zone": zone, "chapter": str(args.chapter), "chapter_lights": len(lights),
              "zone_box": [lo, hi], "translate": offset, "margin": args.margin,
              "name_prefixes": dict(prefixes), "dropped_same_spot": dropped, "not_home": not_home,
              "ambient_mode": getattr(args, "ambient_mode", "zone"), "lights": rows, "by_type": dict(by_type),
              "payload": toc_name, "size": len(payload)}
    if len(rows) > VIEW_CAP:
        report["warning"] = "%d lights, DS1 drew at most %d per class per view" % (len(rows), VIEW_CAP)
    (out / "lighting_report.json").write_bytes(json.dumps(report, indent=1).encode())
    print("%s: %d of %d chapter lights, %s, translate %s -> %s (%d bytes)"
          % (zone, len(rows), len(lights), dict(by_type), offset, out / toc_name, len(payload)))
    for name, kept in dropped:
        print("  dropped %s (same spot as %s)" % (name, kept))
    for r in rows:
        print("  %-16s %-8s i=%-6g range=%-7g %s" % (r["name"], TYPE_NAMES.get(r["type"], r["type"]),
                                                    r["intensity"], r["range"], r["reason"]))
    if manifest is None:
        print("no --stream-manifest: add lighttoc_resource.json to the zone manifest before its NAV")


def cmd_batch(args):
    """convert for every zone folder that has a stream manifest; reads the DS1 chapter once per zone."""
    root, out_root = Path(args.geometry_out), Path(args.out)
    refuse_game(out_root)
    summary, failed = [], []
    for zone_dir in sorted(p for p in root.iterdir() if p.is_dir() and list(p.glob("*.Mesh"))):
        man = Path(args.manifests) / zone_dir.name / "manifest.json"
        if not man.is_file():
            print("skip %s: no stream manifest" % zone_dir.name)
            continue
        sub_args = argparse.Namespace(zone_dir=str(zone_dir), out=str(out_root / zone_dir.name),
                                      chapter=args.chapter, stream_manifest=str(man), translate=None,
                                      ambient=args.ambient, margin=args.margin, keys=False,
                                      home_only=args.home_only, ambient_mode=args.ambient_mode)
        try:
            cmd_convert(sub_args)
        except (SystemExit, ValueError) as e:
            failed.append((zone_dir.name, str(e)))
            continue
        data = (out_root / zone_dir.name / ("%s.lights.toc" % zone_dir.name)).read_bytes()
        lights, problems, _ = check_payload(data)
        rep = json.loads((out_root / zone_dir.name / "lighting_report.json").read_text(encoding="utf-8"))
        summary.append({"zone": zone_dir.name, "lights": len(lights), "by_type": rep["by_type"],
                        "problems": problems, "warning": rep.get("warning")})
    if args.chapter_json:
        # same chapter, zones swapped for the lit manifests (others keep their absolute original path)
        src = Path(args.chapter_json)
        chap = json.loads(src.read_text(encoding="utf-8"))
        lit = {z["zone"] for z in summary}
        zones = []
        for z in chap["zones"]:
            name = Path(z).parent.name
            zones.append("%s/stream_manifest.json" % name if name in lit else str((src.parent / z).resolve()))
        if isinstance(chap.get("root"), str):
            chap["root"] = str((src.parent / chap["root"]).resolve())
        (out_root / "chapter_lit.json").write_bytes(json.dumps(dict(chap, zones=zones), indent=1).encode())
        print("chapter with lit zones -> %s" % (out_root / "chapter_lit.json"))
    (out_root / "batch_summary.json").write_bytes(json.dumps({"zones": summary, "failed": failed}, indent=1).encode())
    print("%d zones, %d failed -> %s" % (len(summary), len(failed), out_root / "batch_summary.json"))
    return 1 if failed or any(z["problems"] for z in summary) else 0


def retail_stats():
    """Per type min/max of the float fields over every retail record, and all retail GUIDs."""
    stats, guids, total = {}, set(), 0
    for arc, payload in retail_tocs():
        _, lights, _ = read_toc(payload, DS2_SIZE)
        for rec in lights:
            total += 1
            guids.add(rec[:16])
            f = struct.unpack_from("<7f", rec, 0x60)
            s = stats.setdefault(rec[0x54], [[v, v] for v in f])
            for i, v in enumerate(f):
                s[i][0], s[i][1] = min(s[i][0], v), max(s[i][1], v)
    return stats, guids, total


def check_payload(data, retail=None):
    """Structural problems, plus warnings for values outside the retail range of their light type."""
    problems, warnings = [], []
    head, lights, boxes = read_toc(data, DS2_SIZE)
    if struct.unpack_from("<I", head, 4)[0] != 0x10:
        problems.append("record offset is not 0x10")
    if write_toc(lights, boxes) != data:
        problems.append("rewrite differs")
    seen = set()
    fields = ("wrap", "intensity", "specular", "range", "cone", "inner", "+0x78")
    for k, rec in enumerate(lights):
        L = light_info(rec)
        tag = "%d %s" % (k, L["name"])
        if rec[:16] in seen:
            problems.append("%s: duplicate GUID" % tag)
        seen.add(rec[:16])
        if rec[0x50:0x54] != bytes(4) or rec[0x58:0x5C] != bytes(4):
            problems.append("%s: +0x50/+0x58 not zero" % tag)
        if struct.unpack_from("<f", rec, 0x4C)[0] != 1.0:
            problems.append("%s: matrix +0x4C is not 1" % tag)
        if rec[0x94:0xA0] != bytes(12) or not 0 < len(L["name"]) <= 15:
            problems.append("%s: name field" % tag)
        f = struct.unpack_from("<7f", rec, 0x60)
        if not all(math.isfinite(v) for v in f + struct.unpack_from("<16f", rec, 0x10)):
            problems.append("%s: non-finite float" % tag)
        if retail is not None:
            stats, guids = retail
            if rec[:16] in guids:
                problems.append("%s: GUID used by a retail DS2 light" % tag)
            s = stats.get(rec[0x54])
            if s is None:
                problems.append("%s: type %d never used in retail DS2" % (tag, rec[0x54]))
            else:
                for i, v in enumerate(f):
                    if not s[i][0] - 1e-6 <= v <= s[i][1] + 1e-6:
                        warnings.append("%s: %s %.4g outside retail %.4g..%.4g (type %d)"
                                        % (tag, fields[i], v, s[i][0], s[i][1], rec[0x54]))
    return lights, problems, warnings


def cmd_check(args):
    data = Path(args.toc).read_bytes()
    retail = None
    if args.retail:
        stats, guids, total = retail_stats()
        retail = (stats, guids)
        print("retail: %d records, %d GUIDs" % (total, len(guids)))
    lights, problems, warnings = check_payload(data, retail)
    for rec in lights:
        L = light_info(rec)
        print("  %-16s type %-2d flags %s pos %s colour %s i=%g range=%g" % (
            L["name"], L["type"], L["flags"], L["pos"], L["colour"], L["intensity"], L["range"]))
    print("%d lights, %d problems, %d warnings" % (len(lights), len(problems), len(warnings)))
    for p in problems:
        print("  problem: " + p)
    for w in warnings:
        print("  warning: " + w)
    return 1 if problems else 0


def cmd_retail(args):
    """Every retail record must survive DS2 -> DS1 -> DS2 and every file a rewrite."""
    files = recs = bad = 0
    nonzero = Counter()
    for arc, payload in retail_tocs():
        files += 1
        head, lights, boxes = read_toc(payload, DS2_SIZE)
        rebuilt = write_toc(lights, boxes, head)
        if rebuilt != payload:
            bad += 1
            print("rewrite differs:", arc)
        for rec in lights:
            recs += 1
            if rec[0x58:0x5C] != bytes(4):
                nonzero["+0x58"] += 1
            if rec[0x94:0xA0] != bytes(12):
                nonzero["name tail"] += 1
            if ds1_to_ds2(ds2_to_ds1(rec)) != rec:
                bad += 1
    print("%d files, %d records, %d mismatches, non-zero fields %s" % (files, recs, bad, dict(nonzero)))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("convert")
    p.add_argument("zone_dir")
    p.add_argument("-o", "--out", required=True)
    p.add_argument("--chapter", default=str(DS1_CHAPTER))
    p.add_argument("--stream-manifest")
    p.add_argument("--translate", help="x,y,z added to every light; default: the manifest's zone translate")
    p.add_argument("--ambient", type=float, default=0.04,
                   help="global mode: level ambient intensity; zone mode: minimum per zone; 0 = none")
    p.add_argument("--ambient-mode", choices=("global", "zone"), default="global")
    p.add_argument("--all-reaching", dest="home_only", action="store_false",
                   help="old selection: every light whose range reaches the zone")
    p.add_argument("--margin", type=float, default=1.0)
    p.add_argument("--keys", action="store_true", help="also take type 1 key lights (global)")
    p.set_defaults(fn=cmd_convert, home_only=True)
    p = sub.add_parser("batch")
    p.add_argument("geometry_out")
    p.add_argument("-o", "--out", required=True)
    p.add_argument("--manifests", required=True, help="folder with <zone>/manifest.json stream manifests")
    p.add_argument("--chapter-json", help="chapter.json of ds2_build_zone_stream build-chapter to copy")
    p.add_argument("--chapter", default=str(DS1_CHAPTER))
    p.add_argument("--ambient", type=float, default=0.04)
    p.add_argument("--ambient-mode", choices=("global", "zone"), default="global")
    p.add_argument("--all-reaching", dest="home_only", action="store_false")
    p.add_argument("--margin", type=float, default=1.0)
    p.set_defaults(fn=cmd_batch, home_only=True)
    p = sub.add_parser("check")
    p.add_argument("toc")
    p.add_argument("--retail", action="store_true")
    p.set_defaults(fn=cmd_check)
    p = sub.add_parser("retail")
    p.set_defaults(fn=cmd_retail)
    args = ap.parse_args()
    sys.exit(args.fn(args) or 0)


if __name__ == "__main__":
    main()
