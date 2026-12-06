"""DS1 effect files (VFX, header version 9) for DS2 (version 12).

Both games use the same container: a 16-byte packed name, a header, a table of 0x24-byte record entries and the
records (tag, version, data). DS2 inserted 16 header bytes at 0x30 and raised most record versions; its loader
(TFXSequencer::PatchInit 0x006DA2C0) drops every record whose version differs from the registered type.

Record upgrades are learned from effects both games ship under the same name (EA's own conversions) and checked
against them. Per DS1 effect the tool picks, in order: the DS2 retail effect of the same name, a converted copy,
or nothing (with the reason).

  python tools/ds1_to_ds2_vfx.py roundtrip            container parse/write check on DS2 retail effects
  python tools/ds1_to_ds2_vfx.py learn                learn record upgrades, write rules + validation
  python tools/ds1_to_ds2_vfx.py zone workshop_z01    map/convert the VFX the zone's logic refers to
  python tools/ds1_to_ds2_vfx.py reconvert            rewrite all converted payloads after a converter fix

trp., rlf. and efe. use fixed layouts (STRUCTURAL); the other types use the learned word maps.

Read-only on both game folders; writes only under E:/DS1_Work/ds1_to_ds2/vfx.
"""
from __future__ import annotations

import argparse
import collections
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_geo as geo  # noqa: E402  (read_archive works on both games)

DS1_DIR = Path("W:/SteamLibrary/steamapps/common/Dead Space")
DS2_WORK = Path("D:/SteamLibrary/steamapps/common/Dead Space 2/work")
OUT = Path("E:/DS1_Work/ds1_to_ds2/vfx")
CATALOG = HERE.parent / "analysis" / "catalog" / "assets.jsonl"
DS1_CATALOG = HERE.parent.parent / "analysis" / "DS1_VFX_Catalog.tsv"
LOGIC = Path("E:/DS1_Work/ds1_to_ds2/entities/simgroup")

VFX_SHDR = (0x5393AC01, 32, 0x3A813F08)  # same words in both games
PAD = b"#"

# effects both games ship, DS1 archive -> DS2 archive (training pairs)
PAIR_SETS = [
    ("global_assets/global_assets.str", "ds2dat10/global_assets/global_assets.str"),
    ("ch01_flt/ch01_flt/mainBay_z03.str", "ds2dat7/ch02_ase/ch02_ase/area_to_church/zerog/zerog_control_room_z01.str"),
    ("ch03_eng/ch03_eng/centrifuge_z01.str", "ds2dat9/ch08_ish/ch08_ish/eng_deck/centerfuge_z02/centerfuge_z02.str"),
    ("ch06_hyd/ch06_hyd.str", "ds2dat10/global_assets/global_assets/ds_assets/weapn_str/linegun.str"),
    ("ch01_flt/ch01_flt/workshop_z01.str", "ds2dat9/ch08_ish/ch08_ish/bridge/atrium_z01/atrium_z01.str"),
]

GAME_DIRS = (DS1_DIR, DS2_WORK.parent)

# DS2 PC effect types: table 0x020338C0 (count 0x02033940), tag at +8, version at +0x10
DS2_TYPES = {"trp.": 36, "clf.": 10, "rlf.": 10, "phs.": 0, "lrt.": 11, "tom.": 0, "cnf.": 2, "dns.": 2, "ule.": 2,
             "til.": 10, "gtl.": 1, "mbl.": 1, "efe.": 6, "efv.": 2, "pmi.": 14, "meb.": 9, "rcs.": 6, "tsd.": 4,
             "ptd.": 1, "crf.": 1, "dnw.": 2, "art.": 0, "tfb.": 2, "sia.": 3, "xua.": 0, "bma.": 0, "ksm.": 8,
             "dlb.": 1}


def check_ds2(data):
    """Records DS2 will load and records it will skip (unknown tag or other version)."""
    c = parse(data)
    if c["version"] != 12:
        raise ValueError("not a v12 effect")
    live, skipped = [], []
    for blob in c["records"]:
        tag, ver = rec_tag(blob)
        (live if DS2_TYPES.get(tag) == ver else skipped).append("%s%d" % (tag, ver))
    if write(c) != data:
        raise ValueError("container does not rebuild")
    return live, skipped


def refuse_game_dir(path):
    p = str(Path(path).resolve()).lower()
    for g in GAME_DIRS:
        if p.startswith(str(g.resolve()).lower()):
            raise SystemExit("refusing to write into a game folder: %s" % path)


def write_out(path, data):
    path = Path(path)
    refuse_game_dir(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


# ---------------------------------------------------------------- container

def table_at(version):
    return {9: 0x30, 12: 0x40}[version]


def parse(data):
    """Effect container -> dict(head, entries, records). Records are kept in file order with their table slot;
    each record blob runs to the next record (padding stripped)."""
    version = struct.unpack_from("<I", data, 0x10)[0]
    tab = table_at(version)
    n = data[0x1C]
    entries = [bytes(data[tab + 0x24 * i:tab + 0x24 * (i + 1)]) for i in range(n)]
    offs = [struct.unpack_from("<I", e)[0] for e in entries]
    order = sorted(range(n), key=lambda i: offs[i])
    bounds = [offs[i] for i in order] + [len(data)]
    blobs = [None] * n
    for k, i in enumerate(order):
        blob = data[offs[i]:bounds[k + 1]]
        if k + 1 < n:
            nxt = bounds[k + 1]
            # strip the padding the writer recreates
            while blob.endswith(PAD) and next_record(offs[i] + len(blob) - 1) == nxt:
                blob = blob[:-1]
        blobs[i] = bytes(blob)
    # empty effects carry a blank 64-slot table
    tail = bytes(data[tab:]) if n == 0 else b""
    return {"version": version, "head": bytes(data[:tab]), "entries": entries, "records": blobs, "order": order,
            "table_end": tab + 0x24 * n, "tail": tail}


def next_record(pos):
    """Records start at offset 4 mod 8 (record+0x0C is 8-aligned)."""
    return pos + ((4 - pos) % 8)


def write(c):
    head = bytearray(c["head"])
    n = len(c["entries"])
    out = bytearray(head) + bytes(0x24 * n)
    tab = len(head)
    offs = [0] * n
    for i in c["order"]:
        at = next_record(len(out))
        out += PAD * (at - len(out))
        offs[i] = at
        out += c["records"][i]
    for i, e in enumerate(c["entries"]):
        out[tab + 0x24 * i:tab + 0x24 * (i + 1)] = struct.pack("<I", offs[i]) + e[4:]
    return bytes(out + c.get("tail", b""))


def rec_tag(blob):
    return blob[:4].decode("latin1"), struct.unpack_from("<I", blob, 4)[0]


# ---------------------------------------------------------------- record segments

def segments(tag, blob):
    """Split a record into fixed-size parts that can be mapped word by word. trp. keeps its parameters and
    colour block behind two relative offsets (+0x0C based) with 16-byte alignment in between."""
    if tag == "trp.":
        poff, coff = struct.unpack_from("<II", blob, 0x10)
        return [blob[0x0C + poff:0x0C + coff], blob[0x0C + coff:]]
    return [blob[0x0C:]]


def join_segments(tag, version, word2, segs, at):
    """Build a record at file offset `at` from its segments."""
    head = tag.encode("latin1") + struct.pack("<II", version, word2)
    if tag == "trp.":
        params, colour = segs
        poff = 0x10
        while (at + 0x0C + poff) % 16:
            poff += 4
        rec = bytearray(head + struct.pack("<III", 0, poff, poff + len(params)))
        rec += PAD * (0x0C + poff - len(rec))
        return bytes(rec + params + colour)
    return head + segs[0]


def words(b):
    return [b[i:i + 4] for i in range(0, len(b) - len(b) % 4, 4)]


# ---------------------------------------------------------------- header and table entry

HEAD_INSERT = struct.pack("<f", 0.1) + bytes(12)   # DS2 +0x30 in every retail effect
FAR = 65536.0


def upgrade_head(head):
    """v9 header (0x30) -> v12 (0x40): version word, 16 bytes inserted at 0x30, the rest kept."""
    return head[:0x10] + struct.pack("<I", 12) + head[0x14:0x30] + HEAD_INSERT


def upgrade_entry(e):
    """v9 entry +0x14 range, +0x18 fade, +0x1C/+0x20 constants -> v12 +0x14 fade, +0x18 range (capped at 65536),
    +0x1C/+0x20 the values 1257 of 1494 retail pairs carry."""
    rng, fade = struct.unpack_from("<ff", e, 0x14)
    return e[:0x14] + struct.pack("<ffff", fade, min(rng, FAR), -1024.0, 1025.0009765625)


# ---------------------------------------------------------------- pairs and learning

def load_pairs():
    pairs = {}
    for a, b in PAIR_SETS:
        p1, p2 = DS1_DIR / a, DS2_WORK / b
        if not (p1.exists() and p2.exists()):
            continue
        v1 = {r["name"].lower(): r for r in geo.read_archive(p1, types={"VFX"}) if r["type"] == "VFX"}
        v2 = {r["name"].lower(): r for r in geo.read_archive(p2, types={"VFX"}) if r["type"] == "VFX"}
        for n in v1.keys() & v2.keys():
            pairs.setdefault(n, (v1[n]["data"], v2[n]["data"]))
    return pairs


def learn_map(samples, n_out, agree=0.8):
    """samples: [(src words, dst words)] of one fixed-size part. Returns per destination word a rule:
    ["src", i] when source word i matches in at least `agree` of the samples, ["const", hex] when one value
    dominates, else ["guess", hex] with the most common value. EA retuned some effects for DS2, so a single
    differing sample must not break a rule."""
    import numpy as np
    n_in = len(samples[0][0])
    src = np.array([[int.from_bytes(w, "little") for w in s[:n_in]] for s, d in samples], dtype=np.uint32)
    dst = np.array([[int.from_bytes(w, "little") for w in d[:n_out]] for s, d in samples], dtype=np.uint32)
    rules, shift = [], 0
    for j in range(n_out):
        score = (src == dst[:, j:j + 1]).mean(axis=0)
        top = score.max()
        vals = collections.Counter(dst[:, j].tolist())
        value, count = vals.most_common(1)[0]
        if top >= agree:
            cands = [i for i in range(n_in) if score[i] >= top - 1e-9]
            best = min(cands, key=lambda i: (abs(i - (j - shift)), i))
            if len(cands) == 1:
                shift = j - best
            rules.append(["src", int(best)])
        elif 0 <= j - shift < n_in and score[j - shift] >= 0.25 and score[j - shift] * len(samples) >= count:
            # the structural position, retuned by EA in many samples (UI effects)
            rules.append(["src", int(j - shift)])
        elif count >= agree * len(samples):
            rules.append(["const", struct.pack("<I", value).hex()])
        else:
            bits = learn_bits(src, dst[:, j])
            rules.append(bits if bits else ["guess", struct.pack("<I", value).hex()])
    return rules


def learn_bits(src, col, agree=0.97):
    """A packed flag word: every destination bit from one source bit, from 'source word is nonzero', or a
    constant. None when some bit fits nothing."""
    import numpy as np
    out = []
    nz = (src != 0)
    for b in range(32):
        want = ((col >> b) & 1).astype(bool)
        if want.mean() >= agree or (~want).mean() >= agree:
            out.append(["c", int(want.mean() >= 0.5)])
            continue
        best = None
        for i in range(src.shape[1]):
            for kind, feat in (("nz", nz[:, i]),) + tuple(("b%d" % k, ((src[:, i] >> k) & 1).astype(bool))
                                                           for k in range(32)):
                for inv in (0, 1):
                    sc = ((feat ^ bool(inv)) == want).mean()
                    if best is None or sc > best[0]:
                        best = (sc, i, kind, inv)
        if best[0] < agree:
            return None
        out.append([best[2], best[1], best[3]])
    return ["bits", out]


def apply_map(rules, src):
    w = words(src)
    out = bytearray()
    for kind, v in rules:
        if kind == "src":
            out += w[v] if v < len(w) else bytes(4)
        elif kind == "bits":
            x = 0
            for b, r in enumerate(v):
                if r[0] == "c":
                    bit = r[1]
                else:
                    sw = int.from_bytes(w[r[1]], "little") if r[1] < len(w) else 0
                    bit = (sw != 0) if r[0] == "nz" else (sw >> int(r[0][1:])) & 1
                    bit ^= r[2]
                x |= int(bit) << b
            out += struct.pack("<I", x)
        else:
            out += bytes.fromhex(v)
    return bytes(out)


def collect(pairs):
    """Aligned records and table entries of all pairs whose record tags agree."""
    recs, ents, heads, skipped = collections.defaultdict(list), [], [], 0
    for n, (d1, d2) in sorted(pairs.items()):
        c1, c2 = parse(d1), parse(d2)
        t1 = [rec_tag(b)[0] for b in c1["records"]]
        t2 = [rec_tag(b)[0] for b in c2["records"]]
        if t1 != t2 or c1["version"] != 9 or c2["version"] != 12:
            skipped += 1
            continue
        heads.append((n, c1["head"], c2["head"]))
        for b1, b2, e1, e2 in zip(c1["records"], c2["records"], c1["entries"], c2["entries"]):
            tag, v1 = rec_tag(b1)
            v2 = rec_tag(b2)[1]
            recs[(tag, v1, v2)].append((n, b1, b2))
            ents.append((n, e1, e2))
    return recs, ents, heads, skipped


SAME_LAYOUT = ("dns.", "ule.", "phs.", "xua.")
# Records whose DS2 form keeps the version but grew at the end (body bytes after the 12 byte head).
# xua. v0: DS1 0x30, DS2 0x40; the extra 16 bytes are a parameter field the DS2 handler resolves
# (0x006DDE70, read at body +0x30) and must be zero when unused. Copied as is, the next record's
# head sat there and loading crashed at 0x006B6F00 (29.11., ui_fe_creditscomp in se_1_1).
GROWN_BODY = {"xua.": (0x30, 0x40)}


# Record upgrades with a known layout. They replace the learned word maps, which copied neighbouring words
# into fields DS2 added and dropped flag bits that are rare in the training pairs. Layouts: DS2 Xbox PDB
# (TFastParticleInitPartA 0x1C0, TBillBoardParticleInitPart 0xA0, TEffectFlareParams, TEffectEFEParams),
# DS1 offsets from the 1181 trp. pairs EA converted itself.
PI_BITS = 0x40490FDB
F1, F2 = 0x3F800000, 0x40000000


def _u32s(b):
    return list(struct.unpack_from("<%dI" % (len(b) // 4), b))


def _pack(ws):
    return struct.pack("<%dI" % len(ws), *ws)


def trp_28_36(parts):
    """trp. v28 -> v36. PartA: DS2 inserted onCollisionVFXImpactType (+0x60), rollRotationSpeed and
    maxCollisionDeathVFXangle (+0x110/+0x114) and moved particleFlags out of DS1's +0x168 word (high half;
    the low half stays iUVMirroring/uiAlphaTestValue). DS1's byte at +0x108 (always 3 or 4) is gone, so
    maxParticleBounces/blendType/fadeByAngleControl move down a byte. DS1 +0x10C (always -1) is gone, and
    randomAnimSpeedBase/Range are new. DS2 flags2 drops bits 9 and 27. PartB +0x98 (counterRotate slot) holds
    uvanimPeriod unless flags bit 29 is set."""
    a, b = _u32s(parts[0]), _u32s(parts[1])
    if len(a) < 104 or len(b) < 40:
        return None
    out = (a[0:24] + [0] * 4 + a[24:64]
           + [0, PI_BITS, a[90] >> 16, a[64], a[65] & ~((1 << 27) | (1 << 9)) & 0xFFFFFFFF, a[66] >> 8]
           + a[68:90] + [a[90] & 0xFFFF] + a[91:101] + [0, 0] + a[101:104])
    pb = b[:40]
    pb[38] = 0 if out[71] >> 29 & 1 else out[97]
    return [_pack(out), _pack(pb) + parts[1][160:]]


def rlf_3_10(parts):
    """rlf. v3 -> v10: DS2 appended uvMirroring .. ooFadeOutTimeOnSoftKill with the values EA used."""
    a = _u32s(parts[0])
    if len(a) < 15:
        return None
    return [_pack(a[:15] + [0, F1, F1, 0, 0, 0, F2, F1, 0, 0])]


def efe_4_6(parts):
    """efe. v4 -> v6: DS2 appended CameraShakeBlendIn/BlendOut (zero in EA's conversions)."""
    a = _u32s(parts[0])
    if len(a) < 23:
        return None
    return [_pack(a[:23] + [0, 0])]


STRUCTURAL = {("trp.", 28): trp_28_36, ("rlf.", 3): rlf_3_10, ("efe.", 4): efe_4_6}


def validate_structural(pairs):
    """Word accuracy and exact records of the fixed layouts against EA's own conversions."""
    recs, _, _, _ = collect(pairs)
    res = {}
    for (tag, v1, v2), items in sorted(recs.items()):
        fn = STRUCTURAL.get((tag, v1))
        if not fn:
            continue
        good = total = exact = 0
        for n, a, b in items:
            conv = fn(segments(tag, a))
            ref = segments(tag, b)
            ok = conv is not None
            for cv, rf in zip(conv or [], ref):
                cw, rw = words(cv), words(rf)
                g = sum(x == y for x, y in zip(cw, rw))
                good += g
                total += len(rw)
                ok &= g == len(rw) == len(cw)
            exact += ok
        res["%s%d>%d" % (tag, v1, v2)] = {"samples": len(items), "exact": exact,
                                          "word_accuracy": round(good / max(total, 1), 4)}
    return res


def learn(pairs):
    recs, ents, heads, skipped = collect(pairs)
    rules = {"records": {}, "skipped_pairs": skipped}
    report = {}
    for (tag, v1, v2), items in sorted(recs.items()):
        segs1 = [segments(tag, a) for n, a, b in items]
        segs2 = [segments(tag, b) for n, a, b in items]
        nseg = len(segs1[0])
        seg_rules = []
        ok = True
        for k in range(nseg):
            # keep the samples with the most common part sizes (alignment tails differ by a word)
            sizes = collections.Counter((len(s1[k]) // 4, len(s2[k]) // 4) for s1, s2 in zip(segs1, segs2))
            (n_in, n_out), _ = sizes.most_common(1)[0]
            samp = [(words(s1[k])[:n_in], words(s2[k])[:n_out]) for s1, s2 in zip(segs1, segs2)
                    if len(s1[k]) // 4 >= n_in and len(s2[k]) // 4 >= n_out]
            if not samp:
                ok = False
                break
            seg_rules.append({"in": n_in, "out": n_out, "map": learn_map(samp, n_out)})
        if not ok:
            continue
        if tag in SAME_LAYOUT and v1 == v2:
            # unchanged layout: copy as is (dns. keeps the DS1 sound id, which our converted banks are keyed by)
            seg_rules = [{"in": r["in"], "out": r["in"], "map": [["src", i] for i in range(r["in"])]}
                         for r in seg_rules]
        key = "%s%d>%d" % (tag, v1, v2)
        rules["records"][key] = {"tag": tag, "from": v1, "to": v2, "segments": seg_rules,
                                 "word2": "keep", "samples": len(items)}
        # validation: convert every DS1 record and compare its parts with EA's DS2 record
        exact = 0
        bad_words = collections.Counter()
        for (n, a, b), s1, s2 in zip(items, segs1, segs2):
            conv = [apply_map(r["map"], s) for r, s in zip(seg_rules, s1)]
            same = True
            for r, cv, ref in zip(seg_rules, conv, s2):
                ref = ref[:r["out"] * 4]
                if cv != ref:
                    same = False
                    for j in range(r["out"]):
                        if cv[4 * j:4 * j + 4] != ref[4 * j:4 * j + 4]:
                            bad_words[j] += 1
            exact += same
        kinds = collections.Counter(m[0] for r in seg_rules for m in r["map"])
        n_words = len(items) * sum(r["out"] for r in seg_rules)
        acc = 1 - sum(bad_words.values()) / max(n_words, 1)
        conf = "high" if acc >= 0.97 and len(items) >= 10 else "medium" if acc >= 0.9 and len(items) >= 5 else "low"
        if tag in SAME_LAYOUT and v1 == v2:
            conf = "identity"          # unchanged layout; differences are EA's content edits
        elif conf == "low" and exact == len(items) >= 2:
            conf = "medium"            # few samples, all byte-exact
        rules["records"][key]["confidence"] = conf
        rules["records"][key]["word_accuracy"] = round(acc, 4)
        report[key] = {"samples": len(items), "exact": exact, "word_accuracy": round(acc, 4), "confidence": conf,
                       "rules": dict(kinds), "worst_words": bad_words.most_common(6)}
    hdr_ok = sum(upgrade_head(a) == b for n, a, b in heads)
    ent_ok = sum(upgrade_entry(a)[4:] == b[4:] for n, a, b in ents)
    report["_header"] = {"samples": len(heads), "exact": hdr_ok}
    report["_entry"] = {"samples": len(ents), "exact": ent_ok}
    return rules, report


# ---------------------------------------------------------------- conversion

def convert(data, rules):
    """DS1 effect -> (DS2 effect or None, notes). Records without a learned upgrade (or whose version already
    matches DS2) are reported; an effect with any unconvertible record is refused."""
    c = parse(data)
    if c["version"] != 9:
        return None, ["not a DS1 v9 effect"]
    notes, recs = [], []
    head = bytearray(upgrade_head(c["head"]))
    guesses = 0
    for blob in c["records"]:
        tag, v1 = rec_tag(blob)
        fixed = STRUCTURAL.get((tag, v1))
        if fixed:
            new = fixed(segments(tag, blob))
            if new is not None:
                recs.append((tag, DS2_TYPES[tag], struct.unpack_from("<I", blob, 8)[0], new))
                continue
            notes.append("%s v%d shorter than its known layout" % (tag, v1))
        rule = next((r for r in rules["records"].values() if r["tag"] == tag and r["from"] == v1), None)
        if rule is None or rule.get("confidence") == "low":
            # keep the DS1 record: its old version makes PatchInit skip it (table entry zeroed, 0x006DA30B)
            notes.append("%s v%d parked (%s)" % (tag, v1, "no upgrade" if rule is None else "low confidence"))
            recs.append(("raw", blob))
            continue
        if rule.get("confidence") == "medium":
            notes.append("%s upgrade medium confidence" % tag)
        parts = segments(tag, blob)
        new = []
        for r, p in zip(rule["segments"], parts):
            if len(p) // 4 < r["in"]:
                notes.append("%s part shorter than learned (%d < %d words)" % (tag, len(p) // 4, r["in"]))
            new.append(apply_map(r["map"], p))
            guesses += sum(1 for m in r["map"] if m[0] == "guess")
        if tag in GROWN_BODY:
            keep, size = GROWN_BODY[tag]
            new[0] = bytes(new[0][:keep]).ljust(size, b"\0")
        recs.append((tag, rule["to"], struct.unpack_from("<I", blob, 8)[0], new))
    if all(r[0] == "raw" for r in recs):
        return None, notes + ["no record converts"]
    entries = [upgrade_entry(e) for e in c["entries"]]
    out = bytearray(head) + bytes(0x24 * len(entries))
    offs = [0] * len(recs)
    for i in c["order"]:
        at = next_record(len(out))
        out += PAD * (at - len(out))
        offs[i] = at
        if recs[i][0] == "raw":
            out += recs[i][1]
            continue
        tag, v2, w2, segs = recs[i]
        out += join_segments(tag, v2, w2, segs, at)
    for i, e in enumerate(entries):
        out[0x40 + 0x24 * i:0x40 + 0x24 * (i + 1)] = struct.pack("<I", offs[i]) + e[4:]
    if guesses:
        notes.append("%d words filled with the most common DS2 value" % guesses)
    return bytes(out), notes


# ---------------------------------------------------------------- DS2 catalog

def ds2_index(types=("VFX", "tg4h")):
    """type -> name -> [(archive, resource id, size)] from the DS2 asset catalog."""
    idx = {t: collections.defaultdict(list) for t in types}
    keys = ['"type": "%s"' % t for t in types]
    with open(CATALOG, encoding="utf-8") as f:
        for line in f:
            if not any(k in line for k in keys):
                continue
            r = json.loads(line)
            if r["type"] in idx:
                idx[r["type"]][r["name"].lower()].append((r["archive"], r["resource_id"], r["size"]))
    return idx


def resident(archives):
    return any(a.lower().replace("\\", "/").endswith("ds2dat10/global_assets/global_assets.str") for a in archives)


def read_textures(path, names):
    """{name: (tg4h record, tg4d record)} for the given texture names of an archive."""
    got = collections.defaultdict(dict)
    for r in geo.read_archive(path, types={"tg4h", "tg4d"}):
        n = r["name"].lower()
        if r["type"] in ("tg4h", "tg4d") and n in names:
            got[n].setdefault(r["type"], r)
    return {n: (v["tg4h"], v["tg4d"]) for n, v in got.items() if "tg4h" in v and "tg4d" in v}


_DS2_VFX = {}


def ds2_payload(archive, name):
    if archive not in _DS2_VFX:
        path = DS2_WORK / archive.replace("\\", "/")
        _DS2_VFX[archive] = {r["name"].lower(): r for r in geo.read_archive(path, types={"VFX"}) if r["type"] == "VFX"}
    return _DS2_VFX[archive].get(name)


def fold_key(ws):
    """Sound bank key of a 16-byte sound id (v = v * 33 + w, as the audio converter uses)."""
    v = 0
    for w in ws:
        v = (v * 33 + w) & 0xFFFFFFFF
    return v


def sound_refs(data):
    """dns. records: the 16-byte sound id at body +8 and its bank key."""
    out = []
    for blob in parse(data)["records"]:
        if rec_tag(blob)[0] == "dns.":
            ws = struct.unpack_from("<4I", blob, 0x14)
            out.append({"sound_id": "-".join("%08X" % w for w in ws), "bank_key": "%08X" % fold_key(ws)})
    return out


NAME_CHARS = set("abcdefghijklmnopqrstuvwxyz0123456789_")


def packed_names(blob, start=0x0C):
    """Plain 16-byte names (NUL padded, 4+ chars) at 4-byte steps of a record."""
    out, k = [], start
    while k + 16 <= len(blob):
        s = blob[k:k + 16]
        t = s.split(b"\0")[0]
        if len(t) >= 3 and s[len(t):] == bytes(16 - len(t)) and all(chr(ch) in NAME_CHARS for ch in t):
            out.append(t.decode())
            k += 16
        else:
            k += 4
    return out


def child_names(data):
    """Child effects (efv. records) and other names an effect refers to, by record tag."""
    kids, names = [], collections.defaultdict(list)
    for blob in parse(data)["records"]:
        tag, _ = rec_tag(blob)
        found = packed_names(blob)
        if tag == "efv.":
            kids += found
        elif found:
            names[tag] += found
    return kids, dict(names)


# ---------------------------------------------------------------- commands

def cmd_roundtrip(args):
    files = list((DS2_WORK).glob("**/*.vfb"))
    total = ok = 0
    fails = []
    for f in files:
        d = f.read_bytes()
        total += 1
        if write(parse(d)) == d:
            ok += 1
        else:
            fails.append(str(f))
    extra = 0
    for _, b in PAIR_SETS:
        p = DS2_WORK / b
        if p.exists():
            for r in geo.read_archive(p, types={"VFX"}):
                if r["type"] == "VFX":
                    total += 1
                    extra += 1
                    if write(parse(r["data"])) == r["data"]:
                        ok += 1
                    else:
                        fails.append(r["name"])
    # DS1 containers use the same layout rules
    d1_total = d1_ok = 0
    for a, _ in PAIR_SETS:
        p = DS1_DIR / a
        if p.exists():
            for r in geo.read_archive(p, types={"VFX"}):
                if r["type"] == "VFX":
                    d1_total += 1
                    d1_ok += write(parse(r["data"])) == r["data"]
    res = {"ds2_files": total, "ds2_byte_exact": ok, "ds2_from_archives": extra, "fails": fails[:20],
           "ds1_files": d1_total, "ds1_byte_exact": d1_ok}
    print(json.dumps(res, indent=1))
    write_out(OUT / "roundtrip.json", json.dumps(res, indent=1).encode())


def cmd_learn(args):
    pairs = load_pairs()
    if args.holdout:
        # learn on half of the effects, measure on the other half
        import zlib
        train = {n: p for n, p in pairs.items() if zlib.crc32(n.encode()) & 1}
        test = {n: p for n, p in pairs.items() if not zlib.crc32(n.encode()) & 1}
        rules, _ = learn(train)
        recs, ents, heads, _ = collect(test)
        res = {}
        for key, items in recs.items():
            rk = "%s%d>%d" % key
            if rk not in rules["records"]:
                res[rk] = {"samples": len(items), "rule": None}
                continue
            r = rules["records"][rk]
            good = total = exact = 0
            for n, a, b in items:
                ok = True
                for sr, s1, s2 in zip(r["segments"], segments(key[0], a), segments(key[0], b)):
                    cv, ref = words(apply_map(sr["map"], s1)), words(s2)[:sr["out"]]
                    g = sum(x == y for x, y in zip(cv, ref))
                    good += g
                    total += len(ref)
                    ok &= g == len(ref)
                exact += ok
            res[rk] = {"samples": len(items), "exact": exact, "word_accuracy": round(good / max(total, 1), 4)}
        res["_split"] = {"train": len(train), "test": len(test)}
        print(json.dumps(res, indent=1))
        write_out(OUT / "upgrade_holdout.json", json.dumps(res, indent=1).encode())
        return
    rules, report = learn(pairs)
    report["_pairs"] = len(pairs)
    report["_structural"] = validate_structural(pairs)
    write_out(OUT / "upgrade_rules.json", json.dumps(rules, indent=0).encode())
    write_out(OUT / "upgrade_validation.json", json.dumps(report, indent=1).encode())
    for k, v in report.items():
        print(k, v)
    # whole-effect check: convert each DS1 member and compare with EA's DS2 payload
    exact = total = 0
    for n, (d1, d2) in sorted(pairs.items()):
        out, notes = convert(d1, rules)
        if out is None:
            continue
        total += 1
        exact += out == d2
    print("whole effects converted %d, byte-exact with DS2 retail %d" % (total, exact))
    report["_whole"] = {"converted": total, "byte_exact": exact}
    write_out(OUT / "upgrade_validation.json", json.dumps(report, indent=1).encode())


def cmd_zone(args):
    zone = args.zone
    logic_path = Path(args.logic) if args.logic else LOGIC / ("%s_logic_v2.json" % zone)
    logic = json.loads(logic_path.read_text(encoding="utf-8"))
    wanted = collections.defaultdict(list)
    for a in logic["assets_left_out"]:
        if "VFX" in a["cmd"]:
            wanted[a["ds1_id"].split("-")[0].upper()].append(a)
    ds1 = {}
    # the zone archive first, then the chapter and global streams for effects the zone does not carry
    for a in (args.archive, "ch01_flt/ch01_flt.str", "global_assets/global_assets.str"):
        if (DS1_DIR / a).exists():
            for r in geo.read_archive(DS1_DIR / a, types={"VFX"}):
                if r["type"] == "VFX":
                    ds1.setdefault("%08X" % r["words"][3], dict(r, archive=a))
    lost = set(wanted) - set(ds1)
    if lost and DS1_CATALOG.exists():
        # effects that live in scripted-event or other streams: the DS1 VFX catalog names one archive per id
        import csv
        with open(DS1_CATALOG, encoding="utf-8") as fh:
            extra = {row["archive"] for row in csv.DictReader(fh, delimiter="\t") if row["id"].upper() in lost}
        for a in sorted(extra):
            if (DS1_DIR / a).exists():
                for r in geo.read_archive(DS1_DIR / a, types={"VFX"}):
                    if r["type"] == "VFX":
                        ds1.setdefault("%08X" % r["words"][3], dict(r, archive=a))
    ds1_names = {r["name"].lower() for r in ds1.values()}
    audio_keys = set()
    am = Path("E:/DS1_Work/ds1_to_ds2/audio/out/%s/manifest.json" % zone)
    if am.exists():
        for r in json.loads(am.read_text(encoding="utf-8"))["resources"]:
            audio_keys.update(k.upper() for k in r.get("event_keys", []))
    rules = json.loads((OUT / "upgrade_rules.json").read_text(encoding="utf-8"))
    cat = ds2_index()
    idx, tex_idx = cat["VFX"], cat["tg4h"]
    out_dir = OUT / "out" / zone
    vmap, resources, todo = {}, [], list(wanted)
    done = set()
    while todo:
        rid = todo.pop(0)
        if rid in done:
            continue
        done.add(rid)
        r = ds1.get(rid)
        users = wanted.get(rid, [])
        if r is None:
            vmap[rid] = {"status": "missing", "why": "id not in the DS1 zone archive", "users": len(users)}
            continue
        name = r["name"].lower()
        entry = {"ds1_name": r["name"], "ds1_path": r["path"], "users": [u["guid"] for u in users],
                 "cmds": sorted({u["cmd"] for u in users})}
        hits = idx.get(name, [])
        if hits:
            arch, rid2, size = hits[0]
            ds2r = ds2_payload(arch, name)
            w = ds2r["words"]
            guid = "%08X-%08X-%08X-%08X" % tuple(w[3:7])
            payload = out_dir / ("%s_%08X.vfb" % (name[:-4], w[3]))
            write_out(payload, ds2r["data"])
            entry.update(status="ds2_retail", ds2_archive=arch, ds2_guid=guid, size=len(ds2r["data"]),
                         same_id=(rid2 == r["words"][3]))
            resources.append({"type": "VFX", "name": ds2r["name"], "path": ds2r["path"], "payload": str(payload),
                              "guid": guid, "source": "ds2 retail " + arch})
            data_for_children = ds2r["data"]
        else:
            data, notes = convert(r["data"], rules)
            data_for_children = r["data"]
            if data is None:
                entry.update(status="left_out", why="; ".join(notes))
            else:
                guid = "%s-%s-%s-%s" % (rid, rid, rid, rid)
                payload = out_dir / ("%s_%s.vfb" % (name[:-4], rid))
                write_out(payload, data)
                live, skipped = check_ds2(data)
                entry.update(status="converted", ds2_guid=guid, size=len(data), notes=notes,
                             records_live=live, records_skipped_by_ds2=skipped)
                resources.append({"type": "VFX", "name": r["name"], "path": r["path"], "payload": str(payload),
                                  "guid": guid, "source": "converted from DS1 " + r["archive"]})
        # children named inside the effect must load too
        snd = sound_refs(data_for_children)
        if snd:
            entry["sounds"] = [dict(x, in_audio_manifest=x["bank_key"] in audio_keys) for x in snd]
        kids, names = child_names(data_for_children)
        entry["names"] = names
        # trp. collision effects and the like: any name that is an effect of this zone
        kids += sorted({n for v in names.values() for n in v if n + ".vfx" in ds1_names} - set(kids))
        if kids:
            entry["children"] = kids
            for k in kids:
                kr = next((x for x in ds1.values() if x["name"].lower() == k + ".vfx"), None)
                if kr is not None:
                    todo.append("%08X" % kr["words"][3])
                elif k + ".vfx" not in idx:
                    entry.setdefault("missing_children", []).append(k)
        vmap[rid] = entry
    textures = zone_textures(vmap, tex_idx, ds1, args, out_dir, resources)
    stats = collections.Counter(v["status"] for v in vmap.values())
    res = {"zone": zone, "stats": dict(stats), "map": vmap, "textures": textures,
           "manifest_resources": resources,
           "note": "DS2 GUIDs of converted effects repeat the DS1 id; retail ones keep their DS2 SHDR words. "
                   "manifest_resources rows follow the ds2_build_zone_stream resource format (type VFX)."}
    write_out(OUT / ("%s_vfx_map.json" % zone), json.dumps(res, indent=1).encode())
    # for the entity writer (DS1 id word -> DS2 GUID) and the stream packer (resource rows)
    amap = {rid: {"guid": v["ds2_guid"], "name": v["ds1_name"], "status": v["status"]}
            for rid, v in vmap.items() if v.get("ds2_guid")}
    write_out(OUT / ("%s_vfx_asset_map.json" % zone), json.dumps(amap, indent=1).encode())
    write_out(OUT / ("%s_vfx_manifest.json" % zone), json.dumps({"resources": resources}, indent=1).encode())
    print(json.dumps(dict(stats)))
    for rid, v in vmap.items():
        print(rid, v.get("ds1_name"), v["status"], v.get("why", "") or v.get("notes", ""), v.get("children", ""))


def zone_textures(vmap, tex_idx, ds1, args, out_dir, resources):
    """Textures the effects name: DS2 global_assets keeps most of them resident; the rest are copied from a
    DS2 stream that ships them, or converted from DS1 (tg4h version 3 -> 4, tg4d unchanged)."""
    zone_man = Path("E:/DS1_Work/ds1_to_ds2/streaming/zones/%s/manifest.json" % args.zone)
    if not zone_man.exists():
        zone_man = Path("E:/DS1_Work/ds1_to_ds2/streaming/ds1_ch01/zones_out_v5_props_all/%s/manifest.json" % args.zone)
    in_zone = set()
    if zone_man.exists():
        in_zone = {r["name"].lower() for r in json.loads(zone_man.read_text(encoding="utf-8"))["resources"]
                   if r["type"] == "tg4h"}
    names = set()
    for v in vmap.values():
        for tag, found in v.get("names", {}).items():
            if tag not in ("cnf.",):
                names.update(found)
    ds1_vfx = {r["name"].lower()[:-4] for r in ds1.values()}
    names -= ds1_vfx
    ds1_tex = read_textures(DS1_DIR / args.archive, names)
    ds1_glob = read_textures(DS1_DIR / "global_assets/global_assets.str", names)
    report, by_arch = {}, collections.defaultdict(set)
    for n in sorted(names):
        arcs = [a for a, _, _ in tex_idx.get(n, [])]
        if not arcs and n not in ds1_tex and n not in ds1_glob:
            continue                       # a curve or light function name, not a texture
        if resident(arcs):
            report[n] = {"status": "ds2_resident"}
        elif n in in_zone:
            report[n] = {"status": "in_zone_manifest"}
        elif arcs:
            by_arch[sorted(arcs, key=len)[0]].add(n)
        elif n in ds1_tex or n in ds1_glob:
            h, d = ds1_tex.get(n) or ds1_glob[n]
            report[n] = {"status": "converted_ds1", "source": "zone" if n in ds1_tex else "ds1 global_assets"}
            emit_texture(h, geo.convert_tg4h(h["data"]), d, out_dir, resources, "converted from DS1")
    for arch, ns in by_arch.items():
        got = read_textures(DS2_WORK / arch.replace("\\", "/"), ns)
        for n in ns:
            if n in got:
                h, d = got[n]
                emit_texture(h, h["data"], d, out_dir, resources, "ds2 retail " + arch)
                report[n] = {"status": "ds2_copied", "source": arch}
            else:
                report[n] = {"status": "missing", "why": "not readable from " + arch}
    return report


def emit_texture(h, hdata, d, out_dir, resources, source):
    for rec, data in ((h, hdata), (d, d["data"])):
        w = rec["words"]
        guid = "%08X-%08X-%08X-%08X" % tuple(w[3:7])
        payload = out_dir / ("%s_%08X.%s" % (rec["name"].lower(), w[6], rec["type"]))
        write_out(payload, data)
        resources.append({"type": rec["type"], "name": rec["name"], "path": rec["path"], "payload": str(payload),
                          "guid": guid, "source": source})


RANK = {"SBK": 0, "tg4h": 1, "tg4d": 1, "Material": 2, "Mesh": 3, "MeshVolatile": 3, "HKX": 4, "VFX": 5, "RCB": 6,
        "LightTOC": 7, "NAV": 8, "BNK": 9, "MetaModel": 10, "SimGroup": 11}


def cmd_stream(args):
    """Copy a built chapter, add resource rows to one zone stream (retail type order, texture pairs kept
    together), optionally swap its SimGroup, and fix the zone's TOC content size. Uses the packer's own
    Writer and Toc (ds2_build_zone_stream.py is not changed)."""
    import shutil
    import ds2_build_zone_stream as zs
    src, dst = Path(args.src), Path(args.dst)
    refuse_game_dir(dst)
    zone_src = src / args.zone
    original = zone_src.read_bytes()
    _, items = zs.read_assets(zone_src)

    def build(seq):
        w = zs.Writer()
        for shdr, payload in seq:
            w.chunk(shdr)
            if payload:
                w.sdat(zs.pad4(payload))
        return w.finish()

    seq = [(bytes(it["shdr"]), it["payload"], it["meta"]["type"], it["meta"]) for it in items]
    if build([(a, b) for a, b, _, _ in seq]) != original:
        raise SystemExit("unchanged rewrite of %s differs; layout rules changed" % zone_src)
    old_content = sum(len(b) for _, b, _, _ in seq)
    have = {(m["type"], "%08X" % struct.unpack_from("<I", sh, 16)[0], m["name"].lower()) for sh, _, _, m in seq}
    added, dup = [], []
    rows = []
    for mpath in args.rows:
        rows += json.loads(Path(mpath).read_text(encoding="utf-8"))["resources"]
    for r in rows:
        payload = Path(r["payload"]).read_bytes()
        key = (r["type"], r["guid"].split("-")[0], r["name"].lower())
        if key in have:
            dup.append(key)
            continue
        res = {"type": r["type"], "name": r["name"], "path": r["path"], "guid": r["guid"], "size": len(payload)}
        if r.get("shdr"):
            res["shdr"] = r["shdr"]     # retail header copied as is
        shdr = zs.shdr_body(res)
        rank = RANK[r["type"]]
        at = next((i for i, x in enumerate(seq) if RANK.get(x[2], 99) > rank), len(seq))
        seq.insert(at, (shdr, payload, r["type"], {"type": r["type"], "name": r["name"]}))
        have.add(key)
        added.append(r["name"] + "." + r["type"])
    if args.simgroup:
        new_sg = Path(args.simgroup).read_bytes()
        hits = [i for i, x in enumerate(seq) if x[2] == "SimGroup"]
        if len(hits) != 1:
            raise SystemExit("expected one SimGroup, found %d" % len(hits))
        i = hits[0]
        sh = seq[i][0]
        seq[i] = (sh[:32] + struct.pack("<I", len(new_sg)) + sh[36:], new_sg, "SimGroup", seq[i][3])
    data = build([(a, b) for a, b, _, _ in seq])
    zs.validate_layout(data)
    new_content = sum(len(b) for _, b, _, _ in seq)

    toc = zs.Toc.read((src / args.toc).read_bytes())
    stem = Path(args.zone).stem.lower()
    hits = [e for e in toc.entries if e["name"].lower().split("\\")[-1] == stem]
    if len(hits) != 1 or hits[0]["size"] != old_content:
        raise SystemExit("TOC entry for %s missing or size differs" % stem)
    if args.simgroup and struct.unpack_from("<I", new_sg, 0x2C)[0] != hits[0]["key"]:
        raise SystemExit("SimGroup identity differs from the TOC")
    hits[0]["size"] = new_content
    toc_data = toc.write()
    if src.resolve() != dst.resolve():      # same folder: update in place, one zone after another
        for f in sorted(src.rglob("*")):
            if f.is_file():
                out = dst / f.relative_to(src)
                out.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(f, out)
    (dst / args.zone).write_bytes(data)
    (dst / args.toc).write_bytes(toc_data)
    res = {"zone": args.zone, "bytes": [len(original), len(data)], "content": [old_content, new_content],
           "added": added, "duplicates_skipped": [list(k) for k in dup], "simgroup": args.simgroup,
           "toc": "%s %08X" % (hits[0]["name"], hits[0]["key"])}
    print(json.dumps(res, indent=1))
    write_out(dst.parent / ("stream_report_%s.json" % stem), json.dumps(res, indent=1).encode())


def cmd_reconvert(args):
    """Convert every effect the zone manifests list as 'converted from DS1' again with the current rules and
    overwrite its payload (same path, same GUID). Keeps vfx/out in step with converter fixes without rerunning
    the zone mapping."""
    rules = json.loads((OUT / "upgrade_rules.json").read_text(encoding="utf-8"))
    archives = collections.defaultdict(set)
    rows = []
    for man in sorted(OUT.glob("*_vfx_manifest.json")):
        for r in json.loads(man.read_text(encoding="utf-8"))["resources"]:
            if r["type"] == "VFX" and r["source"].startswith("converted from DS1 "):
                arch = r["source"][len("converted from DS1 "):]
                archives[arch].add(r["guid"].split("-")[0].upper())
                rows.append((arch, r))
    data = {}
    for arch, ids in archives.items():
        for rec in geo.read_archive(DS1_DIR / arch, types={"VFX"}):
            rid = "%08X" % rec["words"][3]
            if rec["type"] == "VFX" and rid in ids:
                data[(arch, rid)] = rec["data"]
    changed = same = lost = 0
    for arch, r in rows:
        src = data.get((arch, r["guid"].split("-")[0].upper()))
        if src is None:
            lost += 1
            print("no DS1 source for %s in %s" % (r["name"], arch))
            continue
        out, notes = convert(src, rules)
        p = Path(r["payload"])
        if out is None:
            lost += 1
            print("%s no longer converts: %s" % (r["name"], "; ".join(notes)))
        elif p.exists() and p.read_bytes() == out:
            same += 1
        else:
            write_out(p, out)
            changed += 1
    print("converted payloads: %d rewritten, %d unchanged, %d without source" % (changed, same, lost))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("roundtrip")
    sub.add_parser("reconvert", help="rewrite every converted payload under vfx/out with the current converter")
    lp = sub.add_parser("learn")
    lp.add_argument("--holdout", action="store_true", help="learn on half the pairs, report accuracy on the rest")
    z = sub.add_parser("zone")
    z.add_argument("zone")
    z.add_argument("--logic", help="entity writer report with assets_left_out (default entities/simgroup/ZONE_logic_v2.json)")
    z.add_argument("--archive", default=None, help="DS1 archive relative to the install (default ch01_flt/ch01_flt/ZONE.str)")
    st = sub.add_parser("stream")
    st.add_argument("src", help="built randomizer folder to copy")
    st.add_argument("dst")
    st.add_argument("--zone", required=True, help="zone stream relative to src, e.g. ds1_ch01/workshop_z01.str")
    st.add_argument("--toc", required=True, help="chapter TOC relative to src")
    st.add_argument("--rows", action="append", default=[], help="JSON with a resources list (repeatable)")
    st.add_argument("--simgroup", help="replacement root SimGroup payload")
    a = p.parse_args()
    if a.cmd == "zone" and not a.archive:
        a.archive = "ch01_flt/ch01_flt/%s.str" % a.zone
    {"roundtrip": cmd_roundtrip, "learn": cmd_learn, "zone": cmd_zone, "stream": cmd_stream,
     "reconvert": cmd_reconvert}[a.cmd](a)


if __name__ == "__main__":
    main()
