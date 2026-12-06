"""Build a DS2 PC stream (.str + .toc) from a list of typed resources.

Commands:
  build MANIFEST -o DIR        write <base>.str and <base>.toc from a JSON manifest
  extract STR -o DIR [--raw]   dump a stream into a manifest plus payload files
  roundtrip STR [--toc TOC]    extract and rebuild, exact and plain, and compare
  verify STR [--toc TOC]       framing, asset decode, SimGroups, TOC content size
  zone-simgroup ...            write a one-record ZoneRender SimGroup payload
  check-zonerenders            rebuild every retail ZoneRender-only SimGroup

Manifest (paths relative to the manifest):
  {
    "stream": "randomizer\\ds1_zone_test",          request name = TOC root name
    "stream_guid": "XXXXXXXX-XXXXXXXX-XXXXXXXX-XXXXXXXX",
    "identity": "auto",                              guid hash, a hex string, or 0
    "leading": "global",                             or [[hash, name], ...]
    "resources": [
      {"type": "Mesh", "name": "opt_model1.dae", "path": "...\\opt_model1.geo",
       "payload": "mesh.bin", "guid": "id-id-id-w"},
      ...
    ]
  }
A resource may give "resource_id" + "guid_w" instead of "guid", or "shdr" (hex
of the whole SHDR body) to keep a retail header as it was, or "raw" (a piece
file from extract --raw) to keep retail chunk bodies, compression included.

Layout rules, all checked against retail: the file starts with the 12 byte
3slo header, chunks never cross a 128 KiB block, a FILL chunk pads to the next
block, the file ends on a block. SHDR bodies and payloads are padded to four
bytes. Payloads are written uncompressed (SDAT), like every loose stream the
plugin loads today. TOC content_size is the sum of the declared payload sizes.
"""
import argparse
import hashlib
import json
import os
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from ds2_paths import MODDING_TOOLS, WORK  # noqa: E402
sys.path.insert(0, str(MODDING_TOOLS))
from ds2_assets import assets, simgroup, loose_images  # noqa: E402

BLOCK = 131072
HEADER = b"3slo\x0c\x00\x00\x00\x02\x00\x03\x01"
TOC_MAGIC, TOC_VERSION = 0x9CBA7B28, 10

# SHDR words +4, +8 (u16 alignment, u16 1) and +12 (type id), constant per type
# across every retail stream sampled (mp_detonate, ch01_ch02_trans, ch01 security).
TYPES = {
    "BNK": (0x3D074740, 16, 0x30B00ADF),
    "Graph": (0x5393AC01, 16, 0x3C572A4E),
    "HKX": (0x5393AC01, 16, 0x33A16735),
    "ISM": (0x5393AC01, 16, 0x342778A3),
    "LUA": (0x5393AC01, 16, 0x35A3A798),
    "LightTOC": (0x5393AC01, 16, 0x759940F2),
    "Material": (0x67456B5C, 16, 0x59490267),
    "Mesh": (0x38B2B8D2, 128, 0x01961BED),
    "MeshVolatile": (0x67A6002E, 128, 0xE2BA6D49),
    "MetaModel": (0x5393AC01, 16, 0xF3F21004),
    "NAV": (0x5393AC01, 16, 0x368BC1C3),
    "RCB": (0x5393AC01, 16, 0x38860031),
    "SBK": (0x7A10372B, 4096, 0x39030F7C),
    "SMB": (0x5393AC01, 16, 0x390E1228),
    "SimGroup": (0x5393AC01, 16, 0xCCB51828),
    "VFX": (0x5393AC01, 32, 0x3A813F08),
    "VariableDictionary": (0x5393AC01, 16, 0x23FB1032),
    "tg4d": (0x5393AC01, 16, 0x4802E0A3),
    "tg4h": (0x5393AC01, 16, 0x4802E0A7),
}
# Retail order inside a zone stream.
TYPE_ORDER = ["SBK", "tg4h", "tg4d", "Material", "Mesh", "MeshVolatile", "HKX", "VFX", "RCB", "LightTOC", "NAV",
              "BNK", "MetaModel", "SimGroup"]

# The three streams every loose stream of the plugin names as leading references.
GLOBAL_LEADING = [(0x01A2021D, "global_assets\\global_assets"),
                  (0x00000000, "global_assets\\global_assets_global"),
                  (0x00000000, "text_assets\\text_assets_global")]


def guid_words(text):
    words = [int(w, 16) for w in text.split("-")]
    if len(words) != 4:
        raise ValueError("GUID needs four words: %s" % text)
    return words


def guid_text(words):
    return "-".join("%08X" % w for w in words)


def stream_hash(words):
    """TOC identity of a stream GUID (and SimGroup instance +0x1C of a record GUID)."""
    h = 0
    for w in words:
        h = (h * 33 + w) & 0xFFFFFFFF
    return h


def uuid_name(words):
    """A stream root SimGroup is named after the stream GUID in UUID byte order."""
    b2, b3 = struct.pack("<I", words[2]), struct.pack("<I", words[3])
    return "{%08X-%04X-%04X-%s-%s%s}" % (words[0], words[1] & 0xFFFF, words[1] >> 16, b2[:2].hex().upper(),
                                         b2[2:].hex().upper(), b3.hex().upper())


def pad4(data):
    return data + bytes(-len(data) % 4)


# --- reading -------------------------------------------------------------

def open_stream(path):
    import ds2str
    return ds2str.StreamSet(str(path))


def read_assets(path):
    """Assets with SHDR body, decoded payload and raw piece bodies."""
    stream = open_stream(path)
    bodies = {off: body for off, tag, body in stream.chunks()}
    out = []
    for meta, pieces in assets(stream):
        shdr = bodies[meta["chunk_offset"]]
        out.append({"meta": meta, "shdr": shdr, "pieces": pieces,
                    "payload": stream.asset_payload(pieces, meta["size"])})
    return stream, out


# --- writing -------------------------------------------------------------

class Writer:
    def __init__(self):
        self.out = bytearray(HEADER)
        self.fills = 0

    def remaining(self):
        return BLOCK - len(self.out) % BLOCK

    def fill(self):
        rem = self.remaining()
        if rem == BLOCK:
            return
        if rem < 8:
            raise ValueError("no room for a FILL chunk at %#x" % len(self.out))
        self.out += struct.pack("<4sI", b"LLIF", rem) + bytes(rem - 8)
        self.fills += 1

    def chunk(self, body):
        size = len(body) + 8
        if size > BLOCK:
            raise ValueError("chunk of %d bytes exceeds a block" % size)
        rem = self.remaining()
        if size > rem or 0 < rem - size < 8:
            self.fill()
        self.out += struct.pack("<4sI", b"COHS", size) + body

    def sdat(self, payload):
        """Uncompressed payload, split at block ends like retail and frame_stream."""
        pos = 0
        while pos < len(payload):
            rem = self.remaining()
            if rem <= 12:
                self.fill()
                rem = BLOCK
            count = min(len(payload) - pos, rem - 12)
            tail = rem - 12 - count
            if 0 < tail < 8:
                if count <= 8 - tail:
                    self.fill()
                    continue
                count -= 8 - tail
            self.chunk(b"TADS" + payload[pos:pos + count])
            pos += count

    def finish(self):
        self.fill()
        return bytes(self.out)


def shdr_body(res):
    if res.get("shdr"):
        return bytes.fromhex(res["shdr"])
    t = res["type"]
    if t not in TYPES:
        raise ValueError("unknown resource type %s (give 'shdr' to copy a retail header)" % t)
    w4, align, type_id = TYPES[t]
    if "guid" in res:
        g = guid_words(res["guid"])
    elif "resource_id" in res:
        rid = int(str(res["resource_id"]), 16)
        g = [rid, rid, rid, int(str(res.get("guid_w", "0")), 16)]
    else:
        g = [0, 0, 0, 0]
    head = struct.pack("<4sIHHI4II", b"RDHS", w4, align, 1, type_id, *g, res["size"])
    names = (res["name"] + "\0" + res["path"] + "\0" + t + "\0").encode("latin1")
    return pad4(head + names)


def write_stream(resources):
    """resources: dicts with type/name/path/payload bytes, optional shdr/raw."""
    w = Writer()
    for res in resources:
        w.chunk(shdr_body(res))
        if res.get("raw") is not None:
            for body in res["raw"]:
                w.chunk(body)
        elif res["payload"]:
            w.sdat(pad4(res["payload"]))
    return w.finish(), w.fills


def build_toc(name, identity, content_size, leading, dependencies=()):
    """One-descriptor TOC like the plugin's loose streams."""
    idents = [(identity, name)] + list(leading) + list(dependencies)
    if len({n.lower() for _, n in idents}) != len(idents):
        raise ValueError("duplicate stream names in the TOC")
    ref_start = 16 + 20 + 8 * len(idents)
    data = bytearray(ref_start + 4 * (len(idents) - 1))
    struct.pack_into("<IIHHHH", data, 0, TOC_MAGIC, TOC_VERSION, 1, len(idents), len(idents) - 1, 0)
    struct.pack_into("<II4BII", data, 16, 36, content_size, len(leading), len(dependencies), 0, 0, 0, ref_start)
    for i, (value, text) in enumerate(idents):
        if not text or any(ord(c) < 32 or ord(c) > 126 for c in text):
            raise ValueError("invalid stream name %r" % text)
        struct.pack_into("<II", data, 36 + i * 8, value, len(data))
        data += text.encode("ascii") + b"\0"
        if i:
            struct.pack_into("<I", data, ref_start + (i - 1) * 4, 36 + i * 8)
    data += bytes(-len(data) % 2048)
    from read_stock_toc import parse
    entry = parse(bytes(data))["entries"][0]
    if (entry["content_size"] != content_size or int(entry["identity"]["hash"], 16) != identity
            or entry["identity"]["name"] != name or len(entry["leading_references"]) != len(leading)):
        raise ValueError("TOC round-trip mismatch")
    return bytes(data)


def stock_identities():
    path = HERE.parent / "analysis/stock_toc_dependencies.json"
    if not path.exists():
        return {}
    found = {}
    for toc in json.loads(path.read_text())["tocs"]:
        for entry in toc["entries"]:
            found.setdefault(int(entry["identity"]["hash"], 16), entry["identity"]["name"])
    return found


class Toc:
    """A whole TOC, several descriptors. Same layout as DS1 (tools/ds1_level_zone.py):
    descriptors (20 bytes, sorted by identity), identity pairs (hash, name), reference
    slots shared by descriptors with the same leading list, then the names."""

    def __init__(self):
        self.entries = []   # name, key, size, a (leading), b (dependent), c (dlc), slot
        self.extra = []     # (key, name) of streams that are only referenced
        self.slots = []     # referenced names
        self.size = 0
        self.lead = b""

    @staticmethod
    def read(data):
        magic, version, n, npairs, nslots = struct.unpack_from("<IIHHH", data, 0)
        if magic != TOC_MAGIC or version != TOC_VERSION:
            raise ValueError("not a version 10 TOC")
        pairs = 0x10 + 0x14 * n
        slots = pairs + 8 * npairs

        def name_at(offset):
            return data[offset:data.index(b"\0", offset)].decode("latin1")

        pair_at = {}
        for k in range(npairs):
            key, name = struct.unpack_from("<II", data, pairs + 8 * k)
            pair_at[pairs + 8 * k] = (key, name_at(name))
        toc = Toc()
        toc.size = len(data)
        toc.slots = [pair_at[struct.unpack_from("<I", data, slots + 4 * k)[0]][1] for k in range(nslots)]
        used = set()
        for i in range(n):
            pair, size, a, b, c, deps = struct.unpack_from("<IIHHII", data, 0x10 + 0x14 * i)
            key, name = pair_at[pair]
            used.add(pair)
            toc.entries.append({"name": name, "key": key, "size": size, "a": a, "b": b, "c": c,
                                "slot": (deps - slots) // 4 if deps else None})
        toc.extra = [pair_at[pairs + 8 * k] for k in range(npairs) if pairs + 8 * k not in used]
        first = min(struct.unpack_from("<I", data, pairs + 8 * k + 4)[0] for k in range(npairs))
        toc.lead = data[slots + 4 * nslots:first]
        return toc

    def write(self):
        entries = sorted(self.entries, key=lambda e: e["key"])
        names = [(e["key"], e["name"]) for e in entries] + list(self.extra)
        n, npairs, nslots = len(entries), len(names), len(self.slots)
        pairs = 0x10 + 0x14 * n
        slots = pairs + 8 * npairs
        strings = slots + 4 * nslots
        blob = bytearray(self.lead)
        offset = {}
        for _, name in names:
            offset[name] = strings + len(blob)
            blob += name.encode("latin1") + b"\0"
        pair_of = {name: pairs + 8 * k for k, (_, name) in enumerate(names)}
        out = bytearray(struct.pack("<IIHHHH", TOC_MAGIC, TOC_VERSION, n, npairs, nslots, 0))
        for e in entries:
            out += struct.pack("<IIHHII", pair_of[e["name"]], e["size"], e["a"], e["b"], e["c"],
                               slots + 4 * e["slot"] if e["slot"] is not None else 0)
        for key, name in names:
            out += struct.pack("<II", key, offset[name])
        for name in self.slots:
            out += struct.pack("<I", pair_of[name])
        out += blob
        size = max(self.size, (len(out) + 2047) // 2048 * 2048)
        return bytes(out) + bytes(size - len(out))


def build_chapter_toc(streams, external):
    """streams: [(identity, name, content_size, [leading names])]; external: {name: identity}
    for leading names that are not streams of this TOC. Descriptors with the same leading
    list share one slot run, like retail level TOCs."""
    toc = Toc()
    own = {name for _, name, _, _ in streams}
    runs = {}
    for identity, name, size, leading in streams:
        key = tuple(leading)
        if key and key not in runs:
            runs[key] = len(toc.slots)
            toc.slots.extend(leading)
        toc.entries.append({"name": name, "key": identity, "size": size, "a": len(leading) & 0xFF, "b": 0, "c": 0,
                            "slot": runs[key] if key else None})
    seen = set()
    for _, _, _, leading in streams:
        for name in leading:
            if name not in own and name not in seen:
                toc.extra.append((external[name], name))
                seen.add(name)
    keys = [e["key"] for e in toc.entries]
    if len(set(keys)) != len(keys):
        raise ValueError("two streams share an identity")
    data = toc.write()
    from read_stock_toc import parse
    parsed = parse(data)
    got = {e["identity"]["name"]: (int(e["identity"]["hash"], 16), e["content_size"],
                                   [r["name"] for r in e["leading_references"]]) for e in parsed["entries"]}
    for identity, name, size, leading in streams:
        if got.get(name) != (identity, size, list(leading)):
            raise ValueError("chapter TOC does not read back for %s" % name)
    return data


def cmd_toc_roundtrip(args):
    paths = [Path(p) for p in args.paths] if args.paths else sorted(WORK.rglob("*.toc"))
    same = differ = 0
    for p in paths:
        data = p.read_bytes()
        if data[:4] != struct.pack("<I", TOC_MAGIC):
            continue
        if Toc.read(data).write() == data:
            same += 1
        else:
            differ += 1
            print("differs:", p)
    print("%d TOCs rewritten byte identical, %d differ" % (same, differ))
    return 1 if differ else 0


# --- verification --------------------------------------------------------

def validate_layout(data):
    if data[:12] != HEADER:
        raise ValueError("bad 3slo header")
    if len(data) % BLOCK:
        raise ValueError("file is not a whole number of 128 KiB blocks")
    pos = 12
    while pos < len(data):
        tag, size = struct.unpack_from("<4sI", data, pos)
        if tag not in (b"COHS", b"LLIF") or size < 8 or pos + size > len(data):
            raise ValueError("bad chunk at %#x" % pos)
        if pos // BLOCK != (pos + size - 1) // BLOCK:
            raise ValueError("chunk crosses a block at %#x" % pos)
        if size % 4:
            raise ValueError("chunk size not a multiple of 4 at %#x" % pos)
        pos += size


def verify(path, toc_path=None, quiet=False):
    data = Path(path).read_bytes()
    report = {"file": str(path), "bytes": len(data), "errors": []}
    try:
        validate_layout(data)
    except ValueError as e:
        report["errors"].append("layout: %s" % e)
    stream, items = read_assets(path)
    report["assets"] = len(items)
    report["content_size"] = sum(it["meta"]["size"] for it in items)
    kinds = {}
    for it in items:
        m = it["meta"]
        kinds[m["type"]] = kinds.get(m["type"], 0) + 1
        if len(it["payload"]) != m["size"]:
            report["errors"].append("%s %s: payload %d of %d bytes" % (m["type"], m["name"], len(it["payload"]), m["size"]))
        if m["type"] == "SimGroup":
            try:
                recs, base = simgroup(it["payload"])
                loose_images(it["payload"], base)
                report.setdefault("simgroups", []).append({"name": m["name"], "records": len(recs),
                                                           "identity": "%08X" % struct.unpack_from("<I", it["payload"], 0x2C)[0]})
            except ValueError as e:
                report["errors"].append("SimGroup %s: %s" % (m["name"], e))
    report["types"] = kinds
    if toc_path:
        from read_stock_toc import parse
        root = Path(path).stem.lower()
        entries = parse(Path(toc_path).read_bytes())["entries"]
        match = [e for e in entries if e["identity"]["name"].lower().split("\\")[-1] == root]
        if len(match) > 1:
            parent = Path(path).parent.name.lower()
            match = [e for e in match if e["identity"]["name"].lower().endswith("\\%s\\%s" % (parent, root))]
        if len(match) != 1:
            report["errors"].append("TOC: %d entries end in %s" % (len(match), root))
        else:
            e = match[0]
            report["toc"] = {"identity": e["identity"]["hash"], "name": e["identity"]["name"],
                             "content_size": e["content_size"]}
            if e["content_size"] != report["content_size"]:
                report["errors"].append("TOC content_size %d, payload sum %d" % (e["content_size"], report["content_size"]))
            for sg in report.get("simgroups", []):
                if sg["identity"] != e["identity"]["hash"] and sg["identity"] != "00000000":
                    report["errors"].append("SimGroup %s +0x2C %s differs from TOC identity %s" % (sg["name"], sg["identity"], e["identity"]["hash"]))
    if not quiet:
        print(json.dumps(report, indent=1))
    return report


# --- commands ------------------------------------------------------------

def load_manifest(path):
    path = Path(path)
    man = json.loads(path.read_text(encoding="utf-8"))
    res = []
    for r in man["resources"]:
        r = dict(r)
        r["payload"] = (path.parent / r["payload"]).read_bytes() if r.get("payload") else b""
        if r.get("raw"):
            blob = (path.parent / r["raw"]).read_bytes()
            pieces, pos = [], 0
            while pos < len(blob):
                n = struct.unpack_from("<I", blob, pos)[0]
                pieces.append(blob[pos + 4:pos + 4 + n])
                pos += 4 + n
            r["raw"] = pieces
        r.setdefault("size", len(r["payload"]))
        if r.get("raw") is None and r["size"] != len(r["payload"]):
            raise ValueError("%s: size %d but payload has %d bytes" % (r["name"], r["size"], len(r["payload"])))
        res.append(r)
    return man, res


def prepare_stream(manifest_path, sort=False):
    """Read a stream manifest and lay out its .str. Returns the pieces a TOC needs."""
    man, res = load_manifest(manifest_path)
    if sort:
        # tg4h/tg4d share a rank: retail keeps each texture's pair together; Mesh/MeshVolatile likewise
        order = {t: i for i, t in enumerate(TYPE_ORDER)}
        order["tg4d"], order["MeshVolatile"] = order["tg4h"], order["Mesh"]
        res.sort(key=lambda r: order.get(r["type"], len(order)))
    name = man["stream"]
    words = guid_words(man["stream_guid"]) if man.get("stream_guid") else None
    ident = man.get("identity", "auto")
    if ident == "auto":
        if not words:
            raise ValueError("identity auto needs stream_guid")
        identity = stream_hash(words)
    else:
        identity = int(str(ident), 16)
    zone = man.get("zone")
    if zone and zone.get("metamodel"):
        mm = zone["metamodel"]
        payload = retarget_metamodel(metamodel_template(mm["template"]), mm["guid"], mm["parts"])
        base = name.split("\\")[-1]
        res = [r for r in res if not (r["type"] == "MetaModel" and r["name"] == base + ".meta.xml")]
        res.append({"type": "MetaModel", "name": base + ".meta.xml", "path": mm.get("path", name + "\\" + base + ".mm"),
                    "payload": payload, "size": len(payload), "guid": mm["guid"]})
        zone = dict(zone, model_guid=mm["guid"])
    if zone:
        # the root SimGroup: one ZoneRender naming the MetaModel, like a retail zonerender stream
        if not words:
            raise ValueError("a zone needs stream_guid")
        record = list(words)
        record[1] = (record[1] + 1) & 0xFFFFFFFF
        t = zone.get("translate")
        matrix = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, t[0], t[1], t[2], 1) if t else None
        if zone.get("matrix"):
            # a zone placed by its DS1 ZoneRender (rotation and position, the offset included)
            if len(zone["matrix"]) != 16:
                raise ValueError("zone matrix needs 16 values")
            matrix = tuple(float(v) for v in zone["matrix"])
        image_id = int(zone["image_id"], 16) if zone.get("image_id") else stream_hash(record + [0x5A4E5244])
        if image_id in retail_image_ids():
            raise ValueError("image id %08X is a retail image id; parameter images are shared by id" % image_id)
        payload = zone_simgroup(identity, guid_text(record), image_id, zone["model_guid"], matrix=matrix)
        if zone.get("props"):
            # placed props: one ZoneRender each with its own world matrix (retail ZoneRenders carry matrices)
            recs, _ = decode_group(payload)
            taken = retail_image_ids() | {r["image_id"] for r in recs}
            for prop in zone["props"]:
                g = guid_words(prop["guid"])
                iid = stream_hash(g + [0x50524F50])
                while iid in taken:
                    iid = (iid * 33 + 1) & 0xFFFFFFFF
                taken.add(iid)
                recs.append(dict(recs[0], guid=guid_text(g), image_id=iid, matrix=struct.unpack("<16f", struct.pack("<16f", *prop["matrix"])),
                                 fields=[(CMD_SET_MODEL, 12, prop["model_guid"], None)]))
            payload = build_group(identity, recs)
        if zone.get("extra_models"):
            # more MetaModels (a zone with two meshes): one more ZoneRender each, word 1 counting on
            recs, _ = decode_group(payload)
            taken = retail_image_ids() | {image_id}
            for k, model in enumerate(zone["extra_models"]):
                g = list(record)
                g[1] = (g[1] + 1 + k) & 0xFFFFFFFF
                iid = stream_hash(g + [0x5A4E5244])
                while iid in taken:
                    iid = (iid * 33 + 1) & 0xFFFFFFFF
                taken.add(iid)
                recs.append(dict(recs[0], guid=guid_text(g), image_id=iid,
                                 fields=[(CMD_SET_MODEL, 12, model, None)]))
            payload = build_group(identity, recs)
        folder = name if name.lower().startswith("randomizer\\") else "randomizer\\" + name
        res = [r for r in res if r["type"] != "SimGroup"]
        res.append({"type": "SimGroup", "name": uuid_name(words), "path": folder + "\\" + name.split("\\")[-1] + ".simgroup.bin",
                    "payload": payload, "size": len(payload), "guid": "00000000-00000000-00000000-00000000"})
        print("zone %s: record %s image %08X model %s matrix %s" % (name, guid_text(record), image_id, zone["model_guid"], matrix))
    stock = stock_identities()
    if identity and identity in stock:
        raise ValueError("identity %08X is taken by retail stream %s" % (identity, stock[identity]))
    for r in res:
        if r["type"] == "SimGroup" and r["payload"] and identity:
            sg = struct.unpack_from("<I", r["payload"], 0x2C)[0]
            if sg != identity:
                print("warning: SimGroup %s +0x2C is %08X, TOC identity %08X" % (r["name"], sg, identity))
    data, fills = write_stream(res)
    return {"man": man, "name": name, "identity": identity, "data": data, "fills": fills, "assets": len(res),
            "content": sum(r["size"] for r in res)}


def write_built(out, s, rel_folder):
    """Write one .str below out, at its path relative to the game folder when rel_folder."""
    path = out / (s["name"].replace("\\", "/") + ".str") if rel_folder else out / (s["name"].split("\\")[-1] + ".str")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(s["data"])
    return path


def cmd_build(args):
    s = prepare_stream(args.manifest, args.sort)
    man = s["man"]
    leading = GLOBAL_LEADING if man.get("leading", "global") == "global" else [(int(h, 16), n) for h, n in man["leading"]]
    deps = [(int(h, 16), n) for h, n in man.get("dependencies", [])]
    toc = build_toc(s["name"], s["identity"], s["content"], leading, deps)
    out = Path(args.out)
    path = write_built(out, s, False)
    toc_path = path.with_suffix(".toc")
    toc_path.write_bytes(toc)
    rep = verify(path, toc_path, quiet=True)
    summary = {"stream": s["name"], "identity": "%08X" % s["identity"], "str": str(path), "bytes": len(s["data"]),
               "fills": s["fills"], "assets": s["assets"], "content_size": s["content"],
               "sha256": hashlib.sha256(s["data"]).hexdigest(), "verify_errors": rep["errors"]}
    path.with_suffix(".build.json").write_bytes(json.dumps(summary, indent=1).encode())
    print(json.dumps(summary, indent=1))
    return 0 if not rep["errors"] else 1


def cmd_build_chapter(args):
    """A chapter: one root stream (chapter SimGroup with StreamSets, checkpoints, doors'
    sets) plus zone streams, all in ONE TOC (one of the 32 slots). Zones name the root as
    their leading stream, the root names the three global streams, like retail levels.
      {"root": "root/manifest.json", "zones": ["zones/a/manifest.json", ...]}"""
    path = Path(args.manifest)
    chap = json.loads(path.read_text(encoding="utf-8"))
    zones = [prepare_stream(path.parent / z, args.sort) for z in chap["zones"]]
    zone_guids = {z["name"].split("\\")[-1]: z["man"]["stream_guid"] for z in zones}
    if isinstance(chap["root"], str):
        root = prepare_stream(path.parent / chap["root"], args.sort)
    else:
        # generated root: one SimGroup with the chapter's StreamSets, StreamScripters, Checkpoints
        rman = chap["root"]
        words = guid_words(rman["stream_guid"])
        identity = stream_hash(words)
        group, set_guids = chapter_group(identity, chap, zone_guids, retail_image_ids())
        folder = rman["stream"]
        res = [{"type": "SimGroup", "name": uuid_name(words), "path": folder + "\\" + folder.split("\\")[-1] + ".simgroup.bin",
                "payload": group, "size": len(group), "guid": "00000000-00000000-00000000-00000000"}]
        data, fills = write_stream(res)
        root = {"man": rman, "name": rman["stream"], "identity": identity, "data": data, "fills": fills,
                "assets": 1, "content": len(group), "sets": set_guids}
    streams = [(root["identity"], root["name"], root["content"], [n for _, n in GLOBAL_LEADING])]
    streams += [(z["identity"], z["name"], z["content"], [root["name"]]) for z in zones]
    external = {n: h for h, n in GLOBAL_LEADING}
    toc = build_chapter_toc(streams, external)
    out = Path(args.out)
    written = [write_built(out, s, True) for s in [root] + zones]
    toc_path = out / (root["name"].replace("\\", "/") + ".toc")
    toc_path.write_bytes(toc)
    errors = []
    for p in written:
        errors += verify(p, toc_path, quiet=True)["errors"]
    summary = {"toc": str(toc_path), "sets": root.get("sets", {}), "zone_guids": zone_guids,
               "streams": [{"name": s["name"], "identity": "%08X" % s["identity"],
                                                  "bytes": len(s["data"]), "content_size": s["content"]}
                                                 for s in [root] + zones], "verify_errors": errors}
    print(json.dumps(summary, indent=1))
    return 0 if not errors else 1


def cmd_extract(args):
    stream, items = read_assets(args.str)
    out = Path(args.out)
    (out / "payload").mkdir(parents=True, exist_ok=True)
    res = []
    for i, it in enumerate(items):
        m = it["meta"]
        fn = "payload/%04d_%s.bin" % (i, m["type"])
        (out / fn).write_bytes(it["payload"])
        g = struct.unpack_from("<4I", it["shdr"], 16)
        entry = {"type": m["type"], "name": m["name"], "path": m["path"], "payload": fn,
                 "size": m["size"], "guid": guid_text(g)}
        if args.raw:
            entry["shdr"] = it["shdr"].hex()
            rn = "payload/%04d_%s.raw" % (i, m["type"])
            (out / rn).write_bytes(b"".join(struct.pack("<I", len(b)) + b for b in it["pieces"]))
            entry["raw"] = rn
        res.append(entry)
    name = Path(args.str).stem
    man = {"stream": args.name or name, "identity": args.identity or "0", "leading": "global", "resources": res}
    (out / "manifest.json").write_bytes(json.dumps(man, indent=1).encode())
    print("%d assets -> %s" % (len(res), out / "manifest.json"))


def diff_at(a, b):
    n = min(len(a), len(b))
    for i in range(n):
        if a[i] != b[i]:
            return i
    return None if len(a) == len(b) else n


def roundtrip(path, toc=None):
    """Rebuild a retail stream two ways: exact (retail chunk bodies kept) must be
    byte identical; plain (all payloads uncompressed, headers regenerated) must
    decode to the same assets."""
    data = Path(path).read_bytes()
    stream, items = read_assets(path)
    result = {"file": str(path), "bytes": len(data), "assets": len(items)}
    exact = [{"type": it["meta"]["type"], "shdr": it["shdr"].hex(), "raw": it["pieces"], "payload": b"",
              "size": it["meta"]["size"]} for it in items]
    out, _ = write_stream(exact)
    d = diff_at(out, data)
    result["exact_equal"] = d is None
    if d is not None:
        result["exact_first_diff"] = d
        result["exact_sizes"] = (len(out), len(data))
    plain = []
    header_mismatch = 0
    for it in items:
        m = it["meta"]
        g = struct.unpack_from("<4I", it["shdr"], 16)
        r = {"type": m["type"], "name": m["name"], "path": m["path"], "payload": it["payload"],
             "size": m["size"], "guid": guid_text(g)}
        if shdr_body(r) != it["shdr"]:
            header_mismatch += 1
        plain.append(r)
    pout, _ = write_stream(plain)
    validate_layout(pout)
    tmp = Path(os.environ.get("TEMP", ".")) / "ds2_zone_roundtrip.str"
    scratch = Path(args_scratch) if args_scratch else None
    target = (scratch / (Path(path).stem + ".plain.str")) if scratch else tmp
    target.write_bytes(pout)
    _, again = read_assets(target)
    same = len(again) == len(items) and all(
        a["meta"]["name"] == b["meta"]["name"] and a["meta"]["path"] == b["meta"]["path"] and a["meta"]["type"] == b["meta"]["type"]
        and a["meta"]["size"] == b["meta"]["size"] and a["payload"] == b["payload"] and a["shdr"][:36] == b["shdr"][:36]
        for a, b in zip(items, again))
    result["plain_bytes"] = len(pout)
    result["plain_assets_equal"] = same
    result["regenerated_shdr_differs"] = header_mismatch
    if toc:
        rep = verify(target, None, quiet=True)
        retail = verify(path, toc, quiet=True)
        result["toc"] = retail.get("toc")
        result["toc_errors"] = retail["errors"]
        result["plain_content_size"] = rep["content_size"]
    return result


args_scratch = None


def cmd_roundtrip(args):
    global args_scratch
    args_scratch = args.scratch
    if args.scratch:
        Path(args.scratch).mkdir(parents=True, exist_ok=True)
    ok = True
    for p in args.str:
        r = roundtrip(p, args.toc)
        ok &= r["exact_equal"] and r["plain_assets_equal"] and not r.get("toc_errors")
        print(json.dumps(r))
    return 0 if ok else 1


def cmd_verify(args):
    rep = verify(args.str, args.toc)
    return 0 if not rep["errors"] else 1


# --- ZoneRender SimGroup ---------------------------------------------------

# Class constants from the retail ZoneRender-only groups (115 of 115 share them).
ZONE_RENDER_TYPE = (0x77A210A2, 2)
ZONE_COMPONENTS = [(0x2C45AD80, 1), (0x7B681066, 1), (0xC2013B1A, 1)]   # Stasis, TK, LuaScript
CMD_SET_MODEL = 0x72E5C2EC
LIST_HEAD = 0xCEEFEB33
SG_MAGIC, SG_VERSION, PARAM_MAGIC = 0xCCB51828, 0x00010003, 0x91C8773C


def zone_simgroup(identity, record_guid, image_id, model_guid, components=None, matrix=None,
                  spawn_flags=1, head_type=ZONE_RENDER_TYPE):
    """One ZoneRender record. components: [(image_id, type_id, word)], default the
    shared field-less images (image id = type id) the retail groups mostly use."""
    if components is None:
        components = [(t, t, w) for t, w in ZONE_COMPONENTS]
    rec = guid_words(record_guid)
    images = [(image_id, head_type[0], head_type[1])] + list(components)
    nrefs = len(images)
    refs = 0x3C
    inst = refs + 4 * nrefs
    xform = inst + 0x44 if matrix is not None else 0
    lists = inst + 0x44 + (64 if matrix is not None else 0)
    block = lists + 4
    size = block + 8 + 4 * (nrefs - 1)
    p1 = bytearray(size)
    struct.pack_into("<IIIIIHHHH", p1, 0, 0, size, refs, inst, lists, nrefs, 1, 1, 0)
    struct.pack_into("<III", p1, 0x24, SG_MAGIC, SG_VERSION, identity)
    struct.pack_into("<I", p1, 0x30, 1)
    for i, img in enumerate(images):
        struct.pack_into("<I", p1, refs + 4 * i, img[0])
    struct.pack_into("<I4III", p1, inst + 8, refs, *rec, stream_hash(rec), block)
    struct.pack_into("<II", p1, inst + 0x2C, spawn_flags, xform)
    if matrix is not None:
        struct.pack_into("<16f", p1, xform, *matrix)
    struct.pack_into("<I", p1, lists, block)
    struct.pack_into("<II", p1, block, LIST_HEAD, nrefs - 1)
    for i in range(1, nrefs):
        struct.pack_into("<I", p1, block + 4 + 4 * i, refs + 4 * i)
    p1 += bytes(-len(p1) % 16)

    types = sorted({(t, w) for _, t, w in images})
    tindex = {t: i for i, t in enumerate(types)}
    nf = 1 if model_guid else 0
    t_off = 0x20
    i_off = t_off + 8 * len(types)
    f_off = i_off + 12 * len(images)
    v_off = f_off + 12 * nf
    g_off = v_off + 2 * nf
    psize = g_off + 16 * nf
    p2 = bytearray(psize)
    struct.pack_into("<IIIHHIIII", p2, 0, PARAM_MAGIC, psize, t_off, len(types), 0, i_off, len(images), f_off if nf else 0, nf)
    for i, t in enumerate(types):
        struct.pack_into("<II", p2, t_off + 8 * i, *t)
    for i, (iid, t, w) in enumerate(images):
        head = i == 0 and nf
        struct.pack_into("<IHHI", p2, i_off + 12 * i, iid, tindex[(t, w)], nf if i == 0 else 0, v_off if head else 0)
    if nf:
        struct.pack_into("<IHBBI", p2, f_off, CMD_SET_MODEL, 0xFFFF, 12, 0xFF, g_off - (f_off + 8))
        struct.pack_into("<H", p2, v_off, 0)
        struct.pack_into("<4I", p2, g_off, *guid_words(model_guid))
    data = bytes(p1) + bytes(p2)
    recs, base = simgroup(data)
    imgs = loose_images(data, base)
    if recs[0]["guid"] != guid_text(rec) or imgs[image_id]["type_id"] != head_type[0]:
        raise ValueError("ZoneRender group does not read back")
    if nf:
        f = imgs[image_id]["fields"][0]
        at = f["offset"] + 8 + f["value"]
        if data[at:at + 16] != struct.pack("<4I", *guid_words(model_guid)):
            raise ValueError("model GUID does not resolve")
    return data


def retail_image_ids():
    used = set()
    catalog = HERE.parent / "analysis/catalog/entities.jsonl"
    if catalog.exists():
        for line in catalog.open(encoding="utf-8"):
            for img in json.loads(line)["images"]:
                used.add(img["image_id"])
    return used


def params_from_retail(data):
    """The generator inputs of a retail ZoneRender-only group."""
    recs, base = simgroup(data)
    imgs = loose_images(data, base)
    r = recs[0]
    head = imgs[r["image_id"]]
    model = None
    for f in head["fields"]:
        if f["field_id"] == CMD_SET_MODEL:
            at = f["offset"] + 8 + f["value"]
            model = guid_text(struct.unpack_from("<4I", data, at))
    ptypes = base + struct.unpack_from("<I", data, base + 8)[0]
    words = {}
    for i in range(struct.unpack_from("<H", data, base + 12)[0]):
        t, w = struct.unpack_from("<II", data, ptypes + 8 * i)
        words[t] = w
    comps = [(cid, imgs[cid]["type_id"], words[imgs[cid]["type_id"]]) for cid in r["component_images"]]
    matrix = struct.unpack_from("<16f", data, r["transform_offset"]) if r["transform_offset"] else None
    return dict(identity=struct.unpack_from("<I", data, 0x2C)[0], record_guid=r["guid"], image_id=r["image_id"],
                model_guid=model, components=comps, matrix=matrix, spawn_flags=r["spawn_flags"],
                head_type=(head["type_id"], words[head["type_id"]]))


def cmd_check_zonerenders(args):
    catalog = HERE.parent / "analysis/catalog/entities.jsonl"
    by_archive = {}
    for line in catalog.open(encoding="utf-8"):
        e = json.loads(line)
        by_archive.setdefault(e["archive"], []).append(e["images"][0]["class"])
    single = sorted(a for a, v in by_archive.items() if v == ["ZoneRender"])
    equal = 0
    failures = []
    for a in single:
        _, items = read_assets(WORK / a.replace("\\", "/"))
        for it in items:
            if it["meta"]["type"] != "SimGroup":
                continue
            data = it["payload"]
            try:
                p = params_from_retail(data)
                again = zone_simgroup(**p)
            except ValueError as e:
                failures.append((a, str(e)))
                continue
            if again == data:
                equal += 1
            else:
                failures.append((a, "first diff at %s (%d vs %d bytes)" % (diff_at(again, data), len(again), len(data))))
    print("ZoneRender-only groups: %d, rebuilt byte exact: %d" % (len(single), equal))
    for f in failures[:20]:
        print("  differs:", *f)
    return 0 if equal == len(single) else 1


# --- zone MetaModel ---------------------------------------------------------

# Retail zone MetaModels used as templates: the part table differs, the rest is copied.
MM_TEMPLATES = {
    # one Model, one CollisionHavok4Part, one NavPart (129 of the sampled zone MetaModels)
    "m1c1": ("ds2dat10/mp_detonate/mp_detonate/zone01/zonerenders/vent_room_z02/vent_room_z02.str", "vent_room_z02.meta.xml"),
    # one Model, two collision parts, one NavPart
    "m1c2": ("ds2dat7/ch02_ase/ch02_ase/area_tram_ride/crash_room_z01/crash_room_z01.str", "crash_room_z01.meta.xml"),
    # one Model only (skyboxes)
    "m1": ("ds2dat7/ch01_hos/ch01_hos/emergency/vista_sprawl_z03/vista_sprawl_z03.str", "skybox.meta.xml"),
    # collision only: one HKX entry plus its BA0FAFE6 twin (DS2's port of a DS1 invisible elevator blocker)
    "c1": ("ds2dat7/ch02_ase/ch02_ase/area_crash_to_decompression/global_scripting_crash_to_decompression/elevators/"
           "group_elevator_hallway_to_street.str", "ld_invisible_elevator_col_01.meta.xml"),
}
MM_TYPE_MESH, MM_TYPE_HKX, MM_TYPE_NAV, MM_TYPE_SUB, MM_TYPE_VFX = 0x01961BED, 0x33A1671E, 0x2E27AF5E, 0xF3F21004, 0x3A813F08


def metamodel_parts(data):
    """(offset, type, guid words) of each entry in a MetaModel's resource table."""
    if data[:4] != b"ldMM":
        raise ValueError("not a MetaModel")
    start, end = struct.unpack_from("<II", data, 0x34)
    return [(at, struct.unpack_from("<I", data, at + 8)[0], list(struct.unpack_from("<4I", data, at + 12)))
            for at in range(start, end, 0x20)]


def retarget_metamodel(template, own_guid, parts):
    """A copy of a retail zone MetaModel naming our own resources. parts: GUID texts for
    the Mesh, HKX and nested MetaModel entries in table order; NavPart entries name an
    authoring resource that ships nowhere in retail, they are kept."""
    data = bytearray(template)
    old_own = list(struct.unpack_from("<4I", data, 0x10))
    new_own = guid_words(own_guid)
    struct.pack_into("<4I", data, 0x10, *new_own)
    if struct.unpack_from("<I", data, 0x24)[0] == old_own[0]:
        struct.pack_into("<I", data, 0x24, new_own[0])
    table = [p for p in metamodel_parts(data) if p[1] != MM_TYPE_NAV]
    if len(table) != len(parts):
        raise ValueError("template has %d replaceable parts, %d given" % (len(table), len(parts)))
    for (at, kind, old), new in zip(table, parts):
        g = guid_words(new)
        if struct.unpack_from("<I", data, at + 4)[0] != old[0]:
            raise ValueError("unexpected part entry at %#x" % at)
        struct.pack_into("<I", data, at + 4, g[0])
        struct.pack_into("<4I", data, at + 12, *g)
    return bytes(data)


def metamodel_template(alias):
    rel, name = MM_TEMPLATES[alias]
    _, items = read_assets(WORK / rel)
    for it in items:
        if it["meta"]["type"] == "MetaModel" and it["meta"]["name"] == name:
            return it["payload"]
    raise ValueError("template %s not found in %s" % (name, rel))


def solve_guid(identity, w0, w2, w3):
    """Word 1 of a stream GUID whose hash is the given identity (33 is odd, so 33^2 has an inverse)."""
    inv = pow(33 * 33, -1, 1 << 32)
    w1 = ((identity - w0 * 33 ** 3 - w2 * 33 - w3) * inv) & 0xFFFFFFFF
    words = [w0, w1, w2, w3]
    if stream_hash(words) != identity:
        raise ValueError("identity solve failed")
    return words


# --- general SimGroup writer (StreamSets, StreamScripters, Checkpoints) ------

# Field kinds whose dword points at data of a size this writer does not know yet
# (13 angles, 14 vectors, 15 matrices, 3, and 5 without an enum type). Raw kinds:
# 0 float, 1/2 int, 7 bool, 10 hash, 11, 22; text: 16, 17 and enum fields; 12 GUID.
UNSUPPORTED_FLAGS = (3, 13, 14, 15)


def decode_group(data):
    """Records of a SimGroup with decoded field values: GUID text (flags 12), text
    (flags 16/17 and enum fields that name a type), else the raw dword."""
    recs, base = simgroup(data)
    imgs = loose_images(data, base)
    ptypes = base + struct.unpack_from("<I", data, base + 8)[0]
    types = [struct.unpack_from("<II", data, ptypes + 8 * i) for i in range(struct.unpack_from("<H", data, base + 12)[0])]

    def fields_of(iid):
        out = []
        for f in imgs[iid]["fields"]:
            at = f["offset"] + 8 + f["value"]
            if f["flags"] == 12:
                value = guid_text(struct.unpack_from("<4I", data, at))
            elif f["flags"] in (16, 17) or (f["flags"] in (1, 5) and f["descriptor"] != 0xFFFF):
                value = data[at:data.index(b"\0", at)].decode("latin1")
            elif f["flags"] in UNSUPPORTED_FLAGS or f["flags"] == 5:
                value = ("unsupported", f["value"])
            else:
                value = f["value"]
            enum = types[f["descriptor"]] if f["descriptor"] != 0xFFFF else None
            out.append((f["field_id"], f["flags"], value, enum))
        return out

    words = dict(types)
    result = []
    for r in recs:
        head = imgs[r["image_id"]]
        result.append({
            "guid": r["guid"], "image_id": r["image_id"], "type": (head["type_id"], words[head["type_id"]]),
            "fields": fields_of(r["image_id"]), "spawn_flags": r["spawn_flags"],
            "matrix": struct.unpack_from("<16f", data, r["transform_offset"]) if r["transform_offset"] else None,
            "components": [(c, imgs[c]["type_id"], words[imgs[c]["type_id"]], fields_of(c)) for c in r["component_images"]]})
    return result, struct.unpack_from("<I", data, 0x2C)[0]


def build_group(identity, records):
    """A SimGroup payload from decoded records (the shape decode_group returns). Field
    values: flags 12 a GUID text, 16/17 a text, flags 1 with an enum type a text, else a dword."""
    images = []          # (image_id, (type_id, word), fields); records may share an image
    seen = set()
    for r in records:
        if r["image_id"] not in seen:
            images.append((r["image_id"], tuple(r["type"]), r["fields"]))
            seen.add(r["image_id"])
    for r in records:
        for c in r["components"]:
            if c[0] not in seen:
                images.append((c[0], (c[1], c[2]), c[3]))
                seen.add(c[0])
    index_of = {iid: k for k, (iid, _, _) in enumerate(images)}
    if len(index_of) != len(images):
        raise ValueError("duplicate image ids")
    n, nrefs = len(records), len(images)
    with_comps = [r for r in records if r["components"]]
    refs = 0x3C
    inst = refs + 4 * nrefs
    pos = inst + 0x44 * n
    pos += -pos % 16
    xform = {}
    for i, r in enumerate(records):
        if r["matrix"] is not None:
            xform[i] = pos
            pos += 64
    lists = pos if with_comps else 0
    pos += 4 * len(with_comps)
    blocks = {}
    for i, r in enumerate(records):
        if r["components"]:
            blocks[i] = pos
            pos += 8 + 4 * len(r["components"])
    p1 = bytearray(pos)
    struct.pack_into("<IIIIIHHHH", p1, 0, 0, pos, refs, inst, lists, nrefs, n, len(with_comps), 0)
    struct.pack_into("<III", p1, 0x24, SG_MAGIC, SG_VERSION, identity)
    struct.pack_into("<I", p1, 0x30, 1)
    for k, (iid, _, _) in enumerate(images):
        struct.pack_into("<I", p1, refs + 4 * k, iid)
    slot = 0
    for i, r in enumerate(records):
        at = inst + 0x44 * i
        g = guid_words(r["guid"])
        struct.pack_into("<I4III", p1, at + 8, refs + 4 * index_of[r["image_id"]], *g, stream_hash(g), blocks.get(i, 0))
        struct.pack_into("<II", p1, at + 0x2C, r["spawn_flags"], xform.get(i, 0))
        if i in xform:
            struct.pack_into("<16f", p1, xform[i], *r["matrix"])
        if i in blocks:
            struct.pack_into("<I", p1, lists + 4 * slot, blocks[i])
            slot += 1
            struct.pack_into("<II", p1, blocks[i], LIST_HEAD, len(r["components"]))
            for k, c in enumerate(r["components"]):
                struct.pack_into("<I", p1, blocks[i] + 8 + 4 * k, refs + 4 * index_of[c[0]])
    p1 += bytes(-len(p1) % 16)

    types = sorted({t for _, t, _ in images} | {tuple(f[3]) for _, _, fs in images for f in fs if f[3]})
    tindex = {t: k for k, t in enumerate(types)}
    rows = [f for _, _, fs in images for f in fs]
    t_off = 0x20
    i_off = t_off + 8 * len(types)
    f_off = i_off + 12 * len(images)
    v_off = f_off + 12 * len(rows)
    pool_at = v_off + 2 * len(rows)
    pool = bytearray()
    placed = {}

    def place(blob):
        if blob not in placed:
            placed[blob] = pool_at + len(pool)
            pool.extend(blob)
        return placed[blob]

    p2 = bytearray(pool_at)
    struct.pack_into("<IIIHHIIII", p2, 0, PARAM_MAGIC, 0, t_off, len(types), 0, i_off, len(images),
                     f_off if rows else 0, len(rows))
    for k, t in enumerate(types):
        struct.pack_into("<II", p2, t_off + 8 * k, *t)
    row = 0
    for k, (iid, t, fs) in enumerate(images):
        struct.pack_into("<IHHI", p2, i_off + 12 * k, iid, tindex[t], len(fs), v_off + 2 * row if fs else 0)
        for fid, flags, value, enum in fs:
            at = f_off + 12 * row
            desc = tindex[tuple(enum)] if enum else 0xFFFF
            if flags == 12:
                v = place(struct.pack("<4I", *guid_words(value))) - (at + 8)
            elif flags in (16, 17) or (flags in (1, 5) and enum):
                v = place(value.encode("latin1") + b"\0") - (at + 8)
            elif flags in UNSUPPORTED_FLAGS or flags == 5:
                raise ValueError("field %08X: flags %d (vector, matrix or blob data) is not supported" % (fid, flags))
            else:
                v = value
            struct.pack_into("<IHBBI", p2, at, fid, desc, flags, 0xFF, v & 0xFFFFFFFF)
            struct.pack_into("<H", p2, v_off + 2 * row, row)
            row += 1
    p2 += pool
    struct.pack_into("<I", p2, 4, len(p2))
    data = bytes(p1) + bytes(p2)
    again, ident = decode_group(data)
    if ident != identity or [strip_ids(r) for r in again] != [strip_ids(r) for r in records]:
        raise ValueError("SimGroup does not read back")
    return data


def strip_ids(r):
    """A record for comparison: matrices rounded, fields in order."""
    return (r["guid"], r["image_id"], tuple(r["type"]), tuple((f[0], f[1], f[2], tuple(f[3]) if f[3] else None) for f in r["fields"]),
            r["spawn_flags"], tuple(round(v, 5) for v in r["matrix"]) if r["matrix"] else None,
            tuple((c[0], c[1], c[2], tuple((f[0], f[1], f[2], tuple(f[3]) if f[3] else None) for f in c[3])) for c in r["components"]))


def cmd_check_groups(args):
    """Decode and rebuild retail SimGroups (default: every level's _streamsets group)."""
    paths = [Path(p) for p in args.paths] if args.paths else sorted(WORK.rglob("*_streamsets.str"))
    ok = exact = total = 0
    for p in paths:
        _, items = read_assets(p)
        for it in items:
            if it["meta"]["type"] != "SimGroup":
                continue
            total += 1
            try:
                recs, ident = decode_group(it["payload"])
                again = build_group(ident, recs)
                ok += 1
                exact += again == it["payload"]
            except (ValueError, KeyError) as e:
                print("  failed:", p.name, e)
    print("SimGroups: %d, rebuilt and read back equal: %d, byte exact: %d" % (total, ok, exact))
    return 0 if ok == total else 1


# --- chapter root: StreamSets, StreamScripters, Checkpoints -------------------

STREAMSET_TYPE, CHECKPOINT_TYPE, SCRIPTER_TYPE = (0x9C326942, 3), (0xDC24DB08, 3), (0xE565B478, 1)
SPAWN_FLAG_ENUM = (0x41C8BDA7, 1)
CMD_SET = [0x36EC8834 + i for i in range(9)] + [0x0C6984FC + i for i in range(10)] + [0x0C6A853B + i for i in range(6)]
CMD_SET_FLAGS = {k: v for k, v in zip(range(2, 26), [0x17E9E108 + i for i in range(8)] + [0xC39560E9 + i for i in range(10)] +
                                       [0xC3966128 + i for i in range(6)])}
CMD_INCLUDED, CMD_POST_INCLUDED = 0xFB117741, 0x30434301
CMD_ACTIVATE_MSG, CMD_COMPLETE_MSG = 0x37C0C457, 0xBEBCFE71
CMD_SET_STREAMSET = 0x215C2B45
CMD_TARGET_STREAM1, CMD_ENABLE_VIS, CMD_DISABLE_VIS = 0x9035A2C3, 0xFB958933, 0xCA848D58


def record_guid(tag, index, kind):
    """Record GUIDs of a generated chapter: words 2 and 3 carry ASCII tags."""
    return guid_text([tag, 0x00010000 * kind + index, 0x4C315344, 0x52504843])   # "DS1L", "CHPR"


def chapter_group(identity, spec, zone_guids, image_taken):
    """Root SimGroup of a chapter. spec: sets [{name, members, hidden, included, activate, complete}],
    scripters [{targets, enable, disable}], checkpoints [{set, position}]. Members name zones of
    the chapter (resolved through zone_guids) or give stream GUIDs of retail streams."""
    tag = 0x4453314C   # "L1SD"
    records = []
    set_guid = {}

    def image_for(guid):
        iid = stream_hash(guid_words(guid) + [0x494D4147])
        while iid in image_taken:
            iid = (iid * 33 + 1) & 0xFFFFFFFF
        image_taken.add(iid)
        return iid

    def stream_ref(name):
        return zone_guids[name] if name in zone_guids else guid_text(guid_words(name))

    for i, s in enumerate(spec.get("sets", [])):
        set_guid[s["name"]] = s.get("guid") or record_guid(tag, i, 1)
    for i, s in enumerate(spec.get("sets", [])):
        members = s["members"]
        if len(members) > len(CMD_SET):
            raise ValueError("set %s: %d members, a StreamSet record has %d slots" % (s["name"], len(members), len(CMD_SET)))
        fields = []
        if s.get("complete"):
            fields.append((CMD_COMPLETE_MSG, 17, s["complete"], None))
        if s.get("activate"):
            fields.append((CMD_ACTIVATE_MSG, 17, s["activate"], None))
        for k, m in enumerate(members):
            fields.append((CMD_SET[k], 12, stream_ref(m), None))
        if s.get("included"):
            fields.append((CMD_INCLUDED, 12, set_guid.get(s["included"], s["included"]), None))
        for k, m in enumerate(members):
            if m in s.get("hidden", []):
                if k + 1 not in CMD_SET_FLAGS:
                    raise ValueError("set %s: slot 1 has no flags field in retail" % s["name"])
                fields.append((CMD_SET_FLAGS[k + 1], 1, "SPAWN_HIDDEN", SPAWN_FLAG_ENUM))
        g = set_guid[s["name"]]
        records.append({"guid": g, "image_id": image_for(g), "type": STREAMSET_TYPE, "fields": fields,
                        "spawn_flags": 1, "matrix": None, "components": []})
    for i, c in enumerate(spec.get("scripters", [])):
        if not 1 <= len(c["targets"]) <= 8:
            raise ValueError("a StreamScripter names 1 to 8 streams")
        fields = [(CMD_TARGET_STREAM1 + k, 12, stream_ref(t), None) for k, t in enumerate(c["targets"])]
        if c.get("enable"):
            fields.append((CMD_ENABLE_VIS, 17, c["enable"], None))
        if c.get("disable"):
            fields.append((CMD_DISABLE_VIS, 17, c["disable"], None))
        g = record_guid(tag, i, 2)
        records.append({"guid": g, "image_id": image_for(g), "type": SCRIPTER_TYPE, "fields": fields,
                        "spawn_flags": 1, "matrix": None, "components": []})
    for i, c in enumerate(spec.get("checkpoints", [])):
        x, y, zz = c["position"]
        g = record_guid(tag, i, 3)
        records.append({"guid": g, "image_id": image_for(g), "type": CHECKPOINT_TYPE,
                        "fields": [(CMD_SET_STREAMSET, 12, set_guid[c["set"]], None)], "spawn_flags": 1,
                        "matrix": (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, zz, 1), "components": []})
    return build_group(identity, records), set_guid


def cmd_zone_simgroup(args):
    words = guid_words(args.stream_guid)
    record = list(words)
    record[1] = (record[1] + 1) & 0xFFFFFFFF   # retail: the ZoneRender GUID is the stream GUID, word 1 plus one
    identity = stream_hash(words) if args.identity == "auto" else int(args.identity, 16)
    matrix = None
    if args.translate:
        x, y, z = (float(v) for v in args.translate.split(","))
        matrix = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1)
    image_id = int(args.image_id, 16) if args.image_id else stream_hash(record + [0x5A4E5244])
    if image_id in retail_image_ids():
        raise SystemExit("image id %08X is a retail image id; parameter images are shared by id" % image_id)
    data = zone_simgroup(identity, guid_text(record), image_id, args.model_guid, matrix=matrix)
    Path(args.out).write_bytes(data)
    info = {"payload": args.out, "bytes": len(data), "name": uuid_name(words), "identity": "%08X" % identity,
            "record_guid": guid_text(record), "image_id": "%08X" % image_id, "model_guid": args.model_guid,
            "matrix": matrix}
    print(json.dumps(info, indent=1))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("build"); p.add_argument("manifest"); p.add_argument("-o", "--out", required=True)
    p.add_argument("--sort", action="store_true", help="order resources by the retail type order")
    p.set_defaults(fn=cmd_build)
    p = sub.add_parser("build-chapter"); p.add_argument("manifest"); p.add_argument("-o", "--out", required=True)
    p.add_argument("--sort", action="store_true"); p.set_defaults(fn=cmd_build_chapter)
    p = sub.add_parser("extract"); p.add_argument("str"); p.add_argument("-o", "--out", required=True)
    p.add_argument("--raw", action="store_true"); p.add_argument("--name"); p.add_argument("--identity")
    p.set_defaults(fn=cmd_extract)
    p = sub.add_parser("roundtrip"); p.add_argument("str", nargs="+"); p.add_argument("--toc")
    p.add_argument("--scratch", help="keep the plain rebuilds here")
    p.set_defaults(fn=cmd_roundtrip)
    p = sub.add_parser("verify"); p.add_argument("str"); p.add_argument("--toc"); p.set_defaults(fn=cmd_verify)
    p = sub.add_parser("zone-simgroup"); p.add_argument("--stream-guid", required=True)
    p.add_argument("--model-guid", required=True, help="the MetaModel resource GUID")
    p.add_argument("--identity", default="auto"); p.add_argument("--translate", help="x,y,z")
    p.add_argument("--image-id"); p.add_argument("-o", "--out", required=True)
    p.set_defaults(fn=cmd_zone_simgroup)
    p = sub.add_parser("check-zonerenders"); p.set_defaults(fn=cmd_check_zonerenders)
    p = sub.add_parser("check-groups"); p.add_argument("paths", nargs="*"); p.set_defaults(fn=cmd_check_groups)
    p = sub.add_parser("toc-roundtrip"); p.add_argument("paths", nargs="*"); p.set_defaults(fn=cmd_toc_roundtrip)
    args = ap.parse_args()
    sys.exit(args.fn(args) or 0)


if __name__ == "__main__":
    main()
