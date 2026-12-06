"""DS1 door sign texts (TextVFXPart) and the idle door hologram for a built DS1 level in DS2.

  python -I tools/ds1_to_ds2_signs.py check --level LEVEL_DIR
  python -I tools/ds1_to_ds2_signs.py build --level LEVEL_DIR --out OUT_DIR [--no-door-prompt]

LEVEL_DIR holds <map>.str, <map>.toc and <map>/<zone>.str. OUT_DIR gets a full copy with:
  - each zone MetaModel extended by the DS1 zone MetaModel's TextVFXParts (matrix, sign VFX, string ids),
  - the sign VFX converted from DS1 (ds1_to_ds2_vfx rules) in every zone that uses them,
  - one LH2 text table with the English sign strings in the root stream (the DS2 text manager adds every
    loaded LH2 to its search list, 0x013718F0, and GetString 0x01370B60 searches newest first),
  - with the door option: far lock-state VFX fields set to the near (prompt) effect of the same door.
Every other chunk is copied byte for byte; TOC content sizes follow the new payloads.

ldMM v14 is the same in both games. Sections at +0x34: resource refs (0x20), states (0x30), attributes
(0x18: value, name, class, index, hash, type) with a pointer list behind them, parts (0x24) with a pointer
list, then the string pool and the value block (+0x50). DS2's TextVFXPart (vtable 0x01B1ABF0, ctor 0x0078B010)
hashes SetStringID1..3 with hash65599 and hands them to the effect's text records.
"""
import argparse
import hashlib
import json
import re
import shutil
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds2_build_zone_stream as zs  # noqa: E402
import ds2_simgroup_write as sw  # noqa: E402

E = Path("E:/DS1_Work/ds1_to_ds2")
DS1_CACHE = E / "entities/cache"
VFX_RULES = E / "vfx/upgrade_rules.json"
DS1_GAME = Path("W:/SteamLibrary/steamapps/common/Dead Space")
DS1_TEXT_EN = DS1_GAME / "text_assets/text/6B0631DC.str"
TEXT_WORK = E / "door_panels/work/ds1_text/en"

LH2_TYPE = 0x3596A436
VFX_TYPE = 0x3A813F08
TEXTVFX_HASH = 0x3C03E34E
XFORM, XFORM_HASH, LOADMATRIX_HASH = "XFORM", 0x979E89FC, 0xD550688C
ATTR, PART, STATE, REF = 0x18, 0x24, 0x30, 0x20
T_STRING, T_REF, T_MATRIX, T_BLOB = 8, 0x10, 0x20, 0x100
BLOB_SIZE = {T_MATRIX: 64, T_BLOB: 0x24}
INLINE_TYPES = (1, 2, 4)
# the level's own text table; name and id must not meet a retail table
LH2_NAME = "ds1_ch01_signs.en.lh2"
LH2_PATH = "shared\\localization\\ds1_ch01_signs.en.lh2"


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def cstr(d, o):
    return d[o:d.index(b"\0", o)].decode("latin1")


def hash65599(text):
    h = 0
    for c in text.lower().encode("latin1"):
        h = (h * 65599 + c) & 0xFFFFFFFF
    return h


def refuse_game(p):
    if "steamapps" in str(Path(p).resolve()).lower():
        raise SystemExit("refusing to write into a game folder: %s" % p)


# ---------------------------------------------------------------- ldMM

class LayoutError(ValueError):
    """A MetaModel using sections 2, 4 or 6 (props with states of their own); zone MetaModels do not."""


class MetaModel:
    """Parsed ldMM that writes itself back byte for byte and can take extra parts."""

    def __init__(self, data):
        d = self.d = bytes(data)
        if d[:4] != b"ldMM" or u32(d, 4) != 0x0E:
            raise ValueError("not a v14 MetaModel")
        if u32(d, 8) != len(d):
            raise ValueError("size field %#x, file %#x" % (u32(d, 8), len(d)))
        self.starts = [u32(d, 0x34 + 4 * i) for i in range(7)]
        self.fblock = u32(d, 0x50)
        self.counts = list(struct.unpack_from("<8H", d, 0x58))
        if any(self.starts[i] for i in (2, 4, 6)) or any(self.counts[i] for i in (2, 4, 6, 7)):
            raise LayoutError("unexpected section layout %s %s" % (self.starts, self.counts))
        s0, s1, s3, s5 = self.starts[0], self.starts[1], self.starts[3], self.starts[5]
        n0, n1, n3, n5 = self.counts[0], self.counts[1], self.counts[3], self.counts[5]
        if not (s0 == 0x68 and s1 == s0 + REF * n0 and s3 == s1 + STATE * n1):
            raise ValueError("sections not packed")
        self.refs = [d[s0 + REF * k:s0 + REF * (k + 1)] for k in range(n0)]
        self.states = [list(struct.unpack_from("<5I8sIHHIII", d, s1 + STATE * k)) for k in range(n1)]
        self.attrs = [list(struct.unpack_from("<6I", d, s3 + ATTR * k)) for k in range(n3)]
        self.plist_at = s3 + ATTR * n3
        self.plist = [u32(d, o) for o in range(self.plist_at, s5, 4)]
        self.parts = [list(struct.unpack_from("<5I8sIHH", d, s5 + PART * k)) for k in range(n5)]
        self.partlist_at = s5 + PART * n5
        n_partptr = sum(st[11] for st in self.states)
        self.partptrs = [u32(d, self.partlist_at + 4 * k) for k in range(n_partptr)]
        self.str_at = self.partlist_at + 4 * n_partptr
        # props without matrices or blobs have no value block (+0x50 = 0)
        self.pool = d[self.str_at:self.fblock or len(d)]
        self.values = d[self.fblock:] if self.fblock else b""
        self.new_strings = {}

    # -- reading
    def attr_value(self, a):
        voff, name, cls, idx, h, typ = a
        if typ == T_STRING:
            return cstr(self.d, voff)
        if typ in BLOB_SIZE:
            return self.d[voff:voff + BLOB_SIZE[typ]]
        if typ == T_REF:
            return self.d[voff:voff + REF]
        return voff

    def parts_view(self):
        d = self.d
        at = {self.starts[3] + ATTR * k: a for k, a in enumerate(self.attrs)}
        out = []
        for p in self.parts:
            attrs = []
            for k in range(p[7]):
                a = at[u32(d, p[6] + 4 * k)]
                attrs.append({"name": cstr(d, a[1]), "class": cstr(d, a[2]), "index": a[3], "hash": a[4],
                              "type": a[5], "value": self.attr_value(a)})
            out.append({"class": cstr(d, p[1]), "classhash": p[0], "name": cstr(d, p[2]), "ids": (p[3], p[4]),
                        "author": p[5], "kind": p[8], "attrs": attrs})
        return out

    # -- writing
    def string(self, text):
        """Offset of text in the pool (relative to the pool start); new strings go to the end."""
        raw = text.encode("latin1") + b"\0"
        k = 0
        while True:
            k = self.pool.find(raw, k)
            if k < 0:
                break
            if k == 0 or self.pool[k - 1] == 0:
                return k
            k += 1
        if text not in self.new_strings:
            self.new_strings[text] = len(self.pool) + sum(len(t) + 1 for t in self.new_strings)
        return self.new_strings[text]

    def add_text_parts(self, parts):
        """parts: dicts with name, ids, author, kind, matrix (64 bytes), ref (32 bytes), strings [(attr, text)]."""
        self.extra = getattr(self, "extra", [])
        self.extra += parts

    def write(self):
        d = self.d
        extra = getattr(self, "extra", [])
        refs = list(self.refs)
        new_values = bytearray()
        ref_index = {r: k for k, r in enumerate(refs)}
        # attrs: old ones keep their place; new ones are (value kind, value, name, class, idx, hash, type)
        new_attrs, new_attr_key = [], {}
        new_parts = []
        for p in extra:
            keys = []
            for spec in p["attrs"]:
                kind, value, name, cls, idx, h, typ = spec
                if kind == "ref" and value not in ref_index:
                    ref_index[value] = len(refs)
                    refs.append(value)
                key = (kind, value, name, cls, idx, h, typ)
                if key not in new_attr_key:
                    new_attr_key[key] = len(new_attrs)
                    new_attrs.append(key)
                keys.append(new_attr_key[key])
            new_parts.append((p, keys))
        n_attr = len(self.attrs) + len(new_attrs)
        n_part = len(self.parts) + len(new_parts)
        extra_plist = sum(len(k) for _, k in new_parts)
        s0 = 0x68
        s1 = s0 + REF * len(refs)
        s3 = s1 + STATE * len(self.states)
        plist_at = s3 + ATTR * n_attr
        s5 = plist_at + 4 * (len(self.plist) + extra_plist)
        partlist_at = s5 + PART * n_part
        str_at = partlist_at + 4 * (len(self.partptrs) + len(new_parts))
        if new_parts and len(self.states) != 1:
            raise ValueError("%d states; parts are only added to single-state MetaModels" % len(self.states))
        # every string is resolved before the pool is finalised
        if new_parts:
            self.string("TextVFXPart")
        for p, _ in new_parts:
            self.string(p["name"])
        for key in new_attrs:
            kind, value, name, cls = key[:4]
            self.string(name)
            self.string(cls)
            if kind == "string":
                self.string(value)
        pool = self.pool + b"".join(t.encode("latin1") + b"\0" for t in self.new_strings)
        fblock = str_at + len(pool)
        fblock += -fblock % 4
        has_values = bool(self.fblock or new_values_needed(new_attrs))
        old_fblock, old_str = self.fblock or (self.str_at + len(self.pool)), self.str_at
        d_str = str_at - old_str
        d_val = fblock - old_fblock
        d_attr = s3 - self.starts[3]
        d_plist = plist_at - self.plist_at
        d_part = s5 - self.starts[5]
        d_partlist = partlist_at - self.partlist_at

        def fix_str(o):
            return o + d_str

        out = bytearray(d[:0x68])
        struct.pack_into("<I", out, 0x08, 0)
        for r in refs:
            out += r
        for st in self.states:
            st = list(st)
            st[1], st[2] = fix_str(st[1]), fix_str(st[2])
            st[6] += d_plist
            st[9] += d_partlist
            st[11] += len(new_parts)
            out += struct.pack("<5I8sIHHIII", *st)
        for a in self.attrs:
            a = list(a)
            typ = a[5]
            if typ == T_STRING:
                a[0] = fix_str(a[0])
            elif typ in BLOB_SIZE:
                a[0] += d_val
            elif typ == T_REF:
                pass  # refs keep their offsets: the table only grows at its end
            elif typ not in INLINE_TYPES and (d_str or d_val):
                raise ValueError("attribute type %#x not handled" % typ)
            a[1], a[2] = fix_str(a[1]), fix_str(a[2])
            out += struct.pack("<6I", *a)
        value_end = len(self.values)
        for key in new_attrs:
            kind, value, name, cls, idx, h, typ = key
            if kind == "string":
                voff = str_at + self.string(value)
            elif kind == "ref":
                voff = s0 + REF * ref_index[value]
            else:
                voff = fblock + value_end + len(new_values)
                new_values += value
            out += struct.pack("<6I", voff, str_at + self.string(name), str_at + self.string(cls), idx, h, typ)
        for o in self.plist:
            out += struct.pack("<I", o + d_attr)
        part_lists = []
        for p, keys in new_parts:
            part_lists.append(len(out))
            for k in keys:
                out += struct.pack("<I", s3 + ATTR * (len(self.attrs) + k))
        assert len(out) == s5, (hex(len(out)), hex(s5))
        for p in self.parts:
            p = list(p)
            p[1], p[2] = fix_str(p[1]), fix_str(p[2])
            p[6] += d_plist
            out += struct.pack("<5I8sIHH", *p)
        for (p, keys), lst in zip(new_parts, part_lists):
            ha, hb = p["ids"]
            out += struct.pack("<5I8sIHH", TEXTVFX_HASH, str_at + self.string("TextVFXPart"),
                               str_at + self.string(p["name"]), ha, hb, p["author"], lst, len(keys), p["kind"])
        for o in self.partptrs:
            out += struct.pack("<I", o + d_part)
        for k in range(len(new_parts)):
            out += struct.pack("<I", s5 + PART * (len(self.parts) + k))
        assert len(out) == str_at
        out += pool
        out += bytes(fblock - len(out))
        out += self.values + new_values
        struct.pack_into("<I", out, 0x08, len(out))
        for i, s in enumerate((s0, s1, 0, s3, 0, s5, 0)):
            struct.pack_into("<I", out, 0x34 + 4 * i, s)
        struct.pack_into("<I", out, 0x50, fblock if has_values else 0)
        counts = list(self.counts)
        counts[0], counts[3], counts[5] = len(refs), n_attr, n_part
        struct.pack_into("<8H", out, 0x58, *counts)
        return bytes(out)


def new_values_needed(new_attrs):
    return any(key[0] == "value" for key in new_attrs)


def text_parts(ds1_mm):
    """TextVFXParts of a DS1 zone MetaModel as specs for MetaModel.add_text_parts."""
    m = MetaModel(ds1_mm)
    out = []
    for p in m.parts_view():
        if p["class"] != "TextVFXPart":
            continue
        attrs, strings, vfx = [], [], None
        for a in p["attrs"]:
            if a["type"] == T_STRING:
                attrs.append(("string", a["value"], a["name"], a["class"], a["index"], a["hash"], a["type"]))
                strings.append(a["value"])
            elif a["type"] == T_REF:
                attrs.append(("ref", a["value"], a["name"], a["class"], a["index"], a["hash"], a["type"]))
                vfx = struct.unpack_from("<I", a["value"], 4)[0]
            elif a["type"] == T_MATRIX:
                # DS2's MetaModelPart base (0x0078F300) takes the part transform from XFORM only; the DS1
                # CMD_LoadMatrix hash appears nowhere in the DS2 code
                name, h = (XFORM, XFORM_HASH) if a["hash"] == LOADMATRIX_HASH else (a["name"], a["hash"])
                attrs.append(("value", a["value"], name, a["class"], a["index"], h, a["type"]))
            else:
                raise ValueError("TextVFXPart attribute %s type %#x" % (a["name"], a["type"]))
        out.append({"name": p["name"], "ids": p["ids"], "author": p["author"], "kind": p["kind"], "attrs": attrs,
                    "strings": strings, "vfx": vfx,
                    "position": struct.unpack_from("<3f", next(a[1] for a in attrs if a[0] == "value"), 48)})
    return out


# ---------------------------------------------------------------- DS1 sources

def ds1_rows(zone):
    xml = (DS1_CACHE / zone / "@archive.xml").read_text(encoding="utf-8-sig")
    rows = []
    for m in re.finditer(r'<stream ([^>]*)>([^<]+)</stream>', xml):
        attrs = dict(re.findall(r'(\w+)="([^"]*)"', m.group(1)))
        attrs["member"] = m.group(2).replace("\\", "/")
        rows.append(attrs)
    return rows


def ds1_zone_mm(zone):
    want = zone.lower() + ".mm"
    for r in ds1_rows(zone):
        if r["type_name"] == "MetaModel" and r["file_name"].lower().split("\\")[-1] == want:
            return (DS1_CACHE / zone / r["member"]).read_bytes()
    return None


def ds1_vfx_index():
    """VFX id -> (name, path, DS1 bytes) over every cached ch01 zone."""
    out = {}
    for zdir in sorted(DS1_CACHE.iterdir()):
        if not (zdir / "@archive.xml").is_file():
            continue
        for r in ds1_rows(zdir.name):
            if r["type_name"] == "VFX":
                rid = int(r["u0C"], 16)
                if rid not in out:
                    out[rid] = (r["base_name"], r["file_name"], (zdir / r["member"]).read_bytes())
    return out


def ds1_english():
    lh2 = sorted(TEXT_WORK.glob("LH2/*.LH2"))
    if not lh2:
        sys.path.insert(0, str(HERE.parents[1] / "tools"))
        import ds1_level_zone  # noqa: E402
        ds1_level_zone.unpack(DS1_TEXT_EN, TEXT_WORK)
        lh2 = sorted(TEXT_WORK.glob("LH2/*.LH2"))
    data = lh2[0].read_bytes()
    count = u32(data, 0x10)
    keys = struct.unpack_from("<%dI" % count, data, 0x20)
    offs = struct.unpack_from("<%dI" % count, data, 0x20 + 4 * count)
    return {k: data[o:data.index(b"\0", o)].decode("cp1252") for k, o in zip(keys, offs)}


def build_lh2(strings):
    """DS2 PC text table: header as the retail en table (word 8 = 0x40000001), sorted hashes, offsets, text."""
    keys = sorted(strings)
    offset = 0x20 + 8 * len(keys)
    body, offs = b"", []
    for k in keys:
        offs.append(offset + len(body))
        body += strings[k].encode("cp1252") + b"\0"
    total = offset + len(body)
    return (struct.pack("<4sIIIIIII", b"LCH2", total, 0x40000001, 0, len(keys), 1, 0, 0) +
            struct.pack("<%dI" % len(keys), *keys) + struct.pack("<%dI" % len(keys), *offs) + body)


def vfx_shdr(rid, name, path, size):
    return zs.shdr_body({"type": "VFX", "guid": "%08X-%08X-%08X-%08X" % (rid, rid, rid, rid), "name": name,
                         "path": path, "size": size})


def lh2_shdr(rid, size):
    head = struct.pack("<4sIHHI4II", b"RDHS", 0x5393AC01, 16, 1, LH2_TYPE, rid, rid, rid, rid, size)
    return zs.pad4(head + (LH2_NAME + "\0" + LH2_PATH + "\0LH2\0").encode("latin1"))


# ---------------------------------------------------------------- streams

def item_res(it):
    return {"type": it["meta"]["type"], "shdr": it["shdr"].hex(), "raw": it["pieces"], "payload": b"",
            "size": it["meta"]["size"]}


def new_res(shdr, payload):
    return {"type": "?", "shdr": shdr.hex(), "payload": payload, "size": len(payload)}


def swap_payload(it, payload):
    shdr = bytearray(it["shdr"])
    struct.pack_into("<I", shdr, 32, len(payload))
    return {"type": it["meta"]["type"], "shdr": bytes(shdr).hex(), "payload": payload, "size": len(payload)}


def stream_rid(it):
    return struct.unpack_from("<I", it["shdr"], 16)[0]


def door_prompt_group(data, log):
    """SimGroup with each door's far lock-state effects set to its near ones. Returns new bytes or None."""
    g = sw.read_group(data)
    if sw.write_group(g) != data:
        raise SystemExit("SimGroup does not rewrite identically")
    door = sw.sdbm("StandardDoor")
    fid = {n: sw.sdbm(n) for n in ("CMD_DoorLockedNearVFX", "CMD_DoorLockedFarVFX", "CMD_DoorUnlockedNearVFX",
                                   "CMD_DoorUnlockedFarVFX")}
    pairs = (("CMD_DoorLockedFarVFX", "CMD_DoorLockedNearVFX"), ("CMD_DoorUnlockedFarVFX", "CMD_DoorUnlockedNearVFX"))
    changed = 0
    for im in g["images"]:
        if g["types"][im["type"]][0] != door:
            continue
        rows = {g["rows"][r]["field_id"]: r for r in im["rows"]}
        for far, near in pairs:
            if fid[far] in rows and fid[near] in rows:
                fr, nr = g["rows"][rows[fid[far]]], g["rows"][rows[fid[near]]]
                if nr["value"] and fr["value"] != nr["value"]:
                    # rows can be shared by several images; give this image its own copy
                    g["rows"].append(dict(fr, value=nr["value"]))
                    im["rows"][im["rows"].index(rows[fid[far]])] = len(g["rows"]) - 1
                    log.append("image %08X %s -> %s" % (im["image_id"], far, nr["value"].hex()))
                    changed += 1
    if not changed:
        return None, 0
    out = sw.write_group(g)
    if sw.write_group(sw.read_group(out)) != out:
        raise SystemExit("patched SimGroup does not read back")
    return out, changed


def cmd_check(args):
    """Every MetaModel of the level and of the DS1 cache must write back byte for byte."""
    level = Path(args.level)
    n = bad = 0
    files = sorted(level.glob("*.str")) + sorted((level / level.name).glob("*.str")) if (level / level.name).is_dir() \
        else sorted(level.rglob("*.str"))
    skipped = 0

    def one(data, label):
        nonlocal n, bad, skipped
        try:
            m = MetaModel(data)
        except LayoutError:
            skipped += 1
            return
        n += 1
        if m.write() != data:
            bad += 1
            print("MISMATCH", label)

    for f in files:
        _, items = zs.read_assets(f)
        for it in items:
            if it["meta"]["type"] == "MetaModel":
                one(it["payload"], "%s %s" % (f.name, it["meta"]["name"]))
    for p in sorted(DS1_CACHE.glob("*/MetaModel/*.mm")):
        one(p.read_bytes(), p)
    print("%d MetaModels rewritten, %d differ, %d with other sections skipped" % (n, bad, skipped))
    return 1 if bad else 0


def cmd_build(args):
    level, out = Path(args.level), Path(args.out)
    refuse_game(out)
    mapname = level.name
    root = level / (mapname + ".str")
    toc_path = level / (mapname + ".toc")
    zones = sorted((level / mapname).glob("*.str"))
    toc = zs.Toc.read(toc_path.read_bytes())
    entry = {e["name"].lower().split("\\")[-1]: e for e in toc.entries}
    rules = json.loads(VFX_RULES.read_text(encoding="utf-8"))
    sys.path.insert(0, str(HERE))
    import ds1_to_ds2_vfx as vx  # noqa: E402
    vfx_src = ds1_vfx_index()
    english = ds1_english()
    report = {"level": str(level), "out": str(out), "zones": {}, "problems": []}
    keys_used = {}
    converted = {}
    if out.exists():
        shutil.rmtree(out)
    (out / mapname).mkdir(parents=True)

    for f in zones:
        zone = f.stem
        original = f.read_bytes()
        _, items = zs.read_assets(f)
        if zs.write_stream([item_res(it) for it in items])[0] != original:
            raise SystemExit("%s: stream does not rewrite identically" % zone)
        info = {"parts": [], "vfx_added": [], "door_fields": 0}
        res = [item_res(it) for it in items]
        changed = False
        ds1 = ds1_zone_mm(zone)
        parts = text_parts(ds1) if ds1 else []
        mm_name = zone.lower() + ".meta.xml"
        mm_idx = [i for i, it in enumerate(items) if it["meta"]["type"] == "MetaModel" and
                  it["meta"]["name"].lower() == mm_name]
        if parts and len(mm_idx) != 1:
            report["problems"].append("%s: zone MetaModel %s found %d times" % (zone, mm_name, len(mm_idx)))
            parts = []
        if parts:
            it = items[mm_idx[0]]
            mm = MetaModel(it["payload"])
            names = [p["name"] for p in mm.parts_view()]
            top = max([int(n[8:]) for n in names if re.fullmatch(r"opt_part\d+", n)] or [0])
            for k, p in enumerate(parts):
                p = dict(p, name="opt_part%d" % (top + 1 + k))
                mm.add_text_parts([p])
                info["parts"].append({"name": p["name"], "vfx": "%08X" % p["vfx"], "strings": p["strings"],
                                      "position": [round(x, 3) for x in p["position"]]})
                for s in p["strings"]:
                    keys_used.setdefault(s, []).append(zone)
            new = mm.write()
            back = MetaModel(new).parts_view()
            texts = [x for x in back if x["class"] == "TextVFXPart"]
            if len(texts) != len(parts) or [x["name"] for x in back[:len(names)]] != names:
                raise SystemExit("%s: MetaModel parts do not read back" % zone)
            res[mm_idx[0]] = swap_payload(it, new)
            changed = True
            have = {stream_rid(x) for x in items if x["meta"]["type"] == "VFX"}
            last_vfx = max([i for i, x in enumerate(items) if x["meta"]["type"] == "VFX"] or
                           [min(i for i, x in enumerate(items) if x["meta"]["type"] in ("RCB", "LightTOC", "NAV",
                                                                                         "BNK", "MetaModel")) - 1])
            insert = []
            for rid in sorted({p["vfx"] for p in parts}):
                if rid in have:
                    continue
                if rid not in converted:
                    name, path, raw = vfx_src[rid]
                    data, notes = vx.convert(raw, rules)
                    if data is None:
                        raise SystemExit("sign VFX %08X %s does not convert: %s" % (rid, name, notes))
                    converted[rid] = (name, path, data, notes)
                name, path, data, notes = converted[rid]
                insert.append(new_res(vfx_shdr(rid, name, path, len(data)), data))
                info["vfx_added"].append({"id": "%08X" % rid, "name": name, "size": len(data), "notes": notes})
            res[last_vfx + 1:last_vfx + 1] = insert
        if not args.no_door_prompt:
            sg = [i for i, it in enumerate(res) if it["type"] == "SimGroup"]
            if len(sg) != 1:
                raise SystemExit("%s: %d SimGroups" % (zone, len(sg)))
            it = next(x for x in items if x["meta"]["type"] == "SimGroup")
            log = []
            new_sg, n = door_prompt_group(it["payload"], log)
            if new_sg is not None:
                res[sg[0]] = swap_payload(it, new_sg)
                changed = True
                info["door_fields"] = n
                info["door_log"] = log
        dst = out / mapname / f.name
        if changed:
            data, _ = zs.write_stream(res)
            dst.write_bytes(data)
        else:
            shutil.copyfile(f, dst)
        content = sum(r["size"] for r in res)
        e = entry.get(zone.lower())
        if e is None:
            report["problems"].append("%s: no TOC entry" % zone)
        else:
            e["size"] = content
        info["content"] = content
        report["zones"][zone] = info

    missing = sorted(k for k in keys_used if hash65599(k) not in english)
    if missing:
        report["problems"].append("strings not in the DS1 English table: %s" % missing)
    strings = {hash65599(k): english[hash65599(k)] for k in keys_used if hash65599(k) in english}
    report["strings"] = {k: english.get(hash65599(k)) for k in sorted(keys_used)}
    lh2 = build_lh2(strings)
    lh2_rid = hash65599("ds1_ch01:" + LH2_PATH)
    _, ritems = zs.read_assets(root)
    if zs.write_stream([item_res(it) for it in ritems])[0] != root.read_bytes():
        raise SystemExit("root stream does not rewrite identically")
    if any(it["meta"]["type"] == "LH2" for it in ritems):
        raise SystemExit("root already holds an LH2 (run on the base level, not on a build)")
    rres = [item_res(it) for it in ritems]
    sg_at = next(i for i, it in enumerate(ritems) if it["meta"]["type"] == "SimGroup")
    rres.insert(sg_at, new_res(lh2_shdr(lh2_rid, len(lh2)), lh2))
    data, _ = zs.write_stream(rres)
    (out / root.name).write_bytes(data)
    e = entry.get(mapname.lower())
    e["size"] = sum(r["size"] for r in rres)
    report["root"] = {"lh2_id": "%08X" % lh2_rid, "lh2_bytes": len(lh2), "strings": len(strings),
                      "content": e["size"]}
    (out / toc_path.name).write_bytes(toc.write())

    # read back against the new TOC
    for f in [out / root.name] + sorted((out / mapname).glob("*.str")):
        rep = zs.verify(f, out / toc_path.name, quiet=True)
        if rep["errors"]:
            report["problems"].append("%s: %s" % (f.name, rep["errors"][:3]))
    report["files"] = {str(p.relative_to(out)).replace("\\", "/"): hashlib.sha256(p.read_bytes()).hexdigest()
                       for p in sorted(out.rglob("*.str")) + [out / toc_path.name]}
    (out.parent / ("%s_signs_report.json" % mapname)).write_bytes(json.dumps(report, indent=1).encode())
    n_parts = sum(len(z["parts"]) for z in report["zones"].values())
    n_door = sum(z["door_fields"] for z in report["zones"].values())
    print("%d sign parts in %d zones, %d sign VFX converted, %d strings, %d door fields; problems %d" % (
        n_parts, sum(1 for z in report["zones"].values() if z["parts"]), len(converted), len(strings), n_door,
        len(report["problems"])))
    for p in report["problems"]:
        print("  PROBLEM", p)
    return 1 if report["problems"] else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("check")
    p.add_argument("--level", required=True)
    p = sub.add_parser("build")
    p.add_argument("--level", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--no-door-prompt", action="store_true", help="keep the far (ambient) door effects")
    args = ap.parse_args()
    return {"check": cmd_check, "build": cmd_build}[args.cmd](args) or 0


if __name__ == "__main__":
    sys.exit(main())
