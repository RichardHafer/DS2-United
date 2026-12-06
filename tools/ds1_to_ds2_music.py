"""DS1 chapter music, ambience and scripted streams as DS2 records in a built level root.

DS1 plays these from Lua: aud_ch01_music.lua maps a message per music section to a stream
(CreateMusicSection), aud_ch01_ambi_stream.lua names the ambience streams (NewAmbi), and
aud_ch01_logic.lua reacts to the aud_lua_* messages the chapter logic sends (StartMus,
StartAmb, PlayEarsAudioStreamWrapper, DelayMsg, ...). DS2 has no DS1 Lua layer, so this tool
turns the same data into retail entities:

- one PlayAudioStream per music section, ambience and scripted stream (2D, DS1 stream ids),
- a MultiManager per music section (TargetName = the DS1 section message) that stops the
  current music and starts its own stream, the same for ambiences,
- a MultiManager per aud_ch01_logic handler (TargetName = the DS1 message) with the handler's
  music, ambience, stream and message calls as delayed targets,
- a TriggerAuto that sends the start checkpoint's handler message once the level runs,
- the stream bank (SMB) with the needed entries of DS1 global_assets.smb and ch01_flt.smb as
  the root's first resource, as in retail roots.

The root (copy) gets the SMB row and the records, the TOC only the root's content size; the
stream files are staged for <DS2>/audiostreams. Not covered: crossfades and gain curves of the
DS1 music manager, random stingers, emitters (PlayEmx), the fear/creepy ambience layer.
"""
import argparse
import collections
import hashlib
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import ds1_to_ds2_audio as A   # noqa: E402

WORK_E = Path("E:/DS1_Work/ds1_to_ds2")
LUA_DIR = WORK_E / "audio/scratch/ds1_lua"
DEFAULT_ROOT = WORK_E / "final_next/ds1_ch01/ds1_ch01.str"
DEFAULT_OUT = WORK_E / "sound/out/ds1_ch01"
DS1_GLOBAL = A.DS1_GAME / "global_assets/global_assets.str"
DS1_CHAPTER = A.DS1_GAME / "ch01_flt/ch01_flt.str"

PLAY_AUDIO_STREAM = 0x1FB0C602
MULTI_MANAGER = 0x6DF50074
TRIGGER_AUTO = (0xACBDFE47, 1)
F_PLAY, F_STOP, F_STREAM = 0x572824D6, 0xE571C3A8, 0xD28E05D9
F_MM_NAME = 0x5D3DF619
F_MM_TARGET = [0x0216C4C3 + i for i in range(9)] + [0x485D6C2D + i for i in range(7)]
F_MM_DELAY = [0x0CF7222B + i for i in range(9)] + [0x52FC68C5 + i for i in range(7)]
F_AUTO_TARGET, F_AUTO_DELAY = 0x7A14F6EE, 0x423EBF86
TAG, KIND, IMAGE_SALT = 0x4453314C, 0xA1, 0x4D555331
SMB_NAME = "ds1_ch01.smb"
SMB_PATH = "levels\\ds1_ch01\\ds1_ch01\\audio\\streams\\ds1_ch01.smb"
MUS_STOP, AMB_STOP = "ds1_mus_stop", "ds1_amb_stop"
START_HANDLER = "aud_lua_g_checkpoint_workshop"
START_DELAY = 2.5   # after the main mix (2.0 s)
# music names the chapter logic uses that live in the global DS1 music table
MUSIC_ALIASES = {"aud_safe1_music": "mus_safe"}
# StartGenMus picks from this list in DS1 (aud_ch01_logic.lua main, sGenericMusic)
GENERIC_MUSIC = ["mus_creepy_01", "mus_creepy_02", "mus_creepy_03", "mus_creepy_04", "mus_creepy_05",
                 "mus_tension_01", "mus_tension_02", "mus_tension_03", "mus_tension_04", "mus_tension_05",
                 "mus_tension_06", "mus_chase_05"]

sys.path.insert(0, str(WORK_E / "audio/scratch/lua_disasm"))
import lua50   # noqa: E402


def decode(i):
    op = i & 63
    return (lua50.OPS[op] if op < len(lua50.OPS) else "?"), (i >> 24) & 255, (i >> 15) & 511, (i >> 6) & 511, (i >> 6) & 0x3FFFF


NO_WRITE = {"SETTABLE", "SETGLOBAL", "SETUPVAL", "JMP", "EQ", "LT", "LE", "TEST", "RETURN", "SETLIST", "SETLISTO",
            "CLOSE", "FORLOOP", "TFORLOOP", "TFORPREP"}


def clear(reg, op, a):
    """Forget what an instruction overwrote that the callers do not track themselves."""
    if op not in NO_WRITE:
        reg.pop(a, None)


def main_code(path):
    return lua50.load(str(path))


def music_sections(path):
    """{section message: (stream base name, fade in, fade out)}; later definitions win, as in a Lua table."""
    f = main_code(path)
    out, reg = {}, {}
    pending = None
    for i in f["code"]:
        op, a, b, c, bx = decode(i)
        clear(reg, op, a)
        if op == "GETGLOBAL":
            reg[a] = ("g", f["K"][bx])
            if f["K"][bx] == "CreateMusicSection":
                pending = a
        elif op == "LOADK":
            reg[a] = ("k", f["K"][bx])
        elif op == "CALL" and pending == a:
            args = [reg.get(r, (None, None)) for r in range(a + 1, a + b)]
            consts = [v for t, v in args if t == "k"]
            pending = ("call", consts)
        elif op == "SETTABLE" and isinstance(pending, tuple) and b >= 250:
            consts = pending[1]
            nums = [x for x in consts[1:] if isinstance(x, float)]
            out[f["K"][b - 250]] = (consts[0], nums[0] if nums else 0.0, nums[1] if len(nums) > 1 else 0.0)
            pending = None
    return out


def ambiences(path):
    """{ambience name: stream file (.stx)} from NewAmbi calls."""
    f = main_code(path)
    out, reg, pending = {}, {}, None
    for i in f["code"]:
        op, a, b, c, bx = decode(i)
        clear(reg, op, a)
        if op == "GETGLOBAL":
            reg[a] = f["K"][bx]
            if f["K"][bx] == "NewAmbi":
                pending = a
        elif op == "LOADK":
            reg[a] = f["K"][bx]
        elif op == "CALL" and pending == a:
            pending = ("call", reg.get(a + 1))
        elif op == "SETTABLE" and isinstance(pending, tuple) and b >= 250:
            out[f["K"][b - 250]] = pending[1]
            pending = None
    return out


def calls(f):
    """Audio relevant calls of a closure and its nested closures: (function, [args])."""
    out, reg = [], {}
    for i in f["code"]:
        op, a, b, c, bx = decode(i)
        if op not in ("CALL", "TAILCALL"):
            clear(reg, op, a)
        if op == "GETGLOBAL":
            reg[a] = ("g", f["K"][bx])
        elif op == "LOADK":
            reg[a] = ("k", f["K"][bx])
        elif op == "GETUPVAL":
            reg[a] = ("u", f["ups"][b] if b < len(f["ups"]) else None)
        elif op == "MOVE":
            reg[a] = reg.get(b)
        elif op == "GETTABLE":
            base = reg.get(b)
            key = f["K"][c - 250] if c >= 250 else None
            reg[a] = ("g", "%s.%s" % (base[1], key)) if base and base[0] == "g" else ("t", key)
        elif op in ("CALL", "TAILCALL"):
            fn = reg.get(a)
            if fn == ("g", "FrameTime") and isinstance(reg.get(a + 1, (None, None))[1], float):
                seconds = reg[a + 1][1]
                for r in [r for r in reg if r >= a]:
                    del reg[r]
                reg[a] = ("k", seconds * 1000.0)   # DelayFunc takes milliseconds
                continue
            if fn and fn[0] == "g":
                args = []
                for r in range(a + 1, a + b if b else a + 9):
                    v = reg.get(r)
                    args.append(v[1] if v and v[0] == "k" else ("@" + v[1]) if v and v[0] == "g" else None)
                out.append((fn[1], args))
            for r in [r for r in reg if r >= a]:
                del reg[r]
    for p in f["P"]:
        out += calls(p)
    return out


def handlers(path):
    f = main_code(path)
    msgs, reg = {}, {}
    for i in f["code"]:
        op, a, b, c, bx = decode(i)
        if op == "CLOSURE":
            reg[a] = bx
        elif op == "SETTABLE" and b >= 250 and c < 250 and c in reg and isinstance(f["K"][b - 250], str):
            msgs[f["K"][b - 250]] = calls(f["P"][reg[c]])
    return msgs


def base_name(name):
    n = name.lower()
    for ext in (".exa", ".stx"):
        if n.endswith(ext):
            n = n[:-len(ext)]
    return n


def primed_streams(hs):
    """{handler: [stream base names it primes]}; a play handler with the stream in a variable plays what it or
    its aud_lua_prime_* partner primed."""
    out = {}
    for h, cs in hs.items():
        for fn, args in cs:
            if fn == "PrimeEarsAudioStreamWrapper" and args and isinstance(args[0], str):
                out.setdefault(h, []).append(base_name(args[0]))
    return out


def handler_targets(name, cs, sections, ambi, notes, primed=None):
    """(targets [(message, delay s)], streams wanted [base names]) for one aud_ch01_logic handler."""
    targets, streams = [], []
    primed = primed or {}
    own_primed = []

    def ms(v):
        return v / 1000.0 if isinstance(v, float) else 0.0

    for fn, args in cs:
        short = fn.split(".")[-1]
        if short == "DelayFunc" and args and isinstance(args[0], str) and args[0].startswith("@"):
            fn, delay, args = args[0][1:], ms(args[1] if len(args) > 1 else None), args[2:]
            short = fn
        else:
            delay = 0.0
        arg = args[0] if args else None
        arg = MUSIC_ALIASES.get(arg, arg)
        if short == "StartMus":
            if arg in sections:
                targets.append((arg, delay))
            else:
                notes.append("%s: StartMus(%r) is no music section" % (name, arg))
        elif short == "StartGenMus":
            pick = GENERIC_MUSIC[A.sdbm(name) % len(GENERIC_MUSIC)]
            targets.append((pick, delay))
        elif short == "StopMus":
            targets.append((MUS_STOP, delay))
        elif short == "StartAmb":
            if arg in ambi:
                targets.append(("ds1_amb_" + arg, delay))
            else:
                notes.append("%s: StartAmb(%r) is no ambience" % (name, arg))
        elif short == "StopAmb":
            targets.append((AMB_STOP, delay))
        elif short == "PrimeEarsAudioStreamWrapper":
            if isinstance(arg, str):
                own_primed.append(base_name(arg))
        elif short in ("PlayEarsAudioStreamWrapper", "PA_Play"):
            if short == "PA_Play" and len(args) > 1:
                delay += ms(args[1])
            partner = primed.get(name.replace("_play_", "_prime_"), []) if "_play_" in name else []
            if isinstance(arg, str):
                pick = base_name(arg)
            elif own_primed:
                pick = own_primed[-1]
            elif len(partner) == 1:
                pick = partner[0]
            else:
                pick = None
                notes.append("%s: stream from a variable, left out" % name)
            if pick:
                streams.append(pick)
                targets.append(("ds1_stx_" + pick, delay))
        elif short == "SetMainMix":
            targets.append(("aud_ds1_mix_main", delay))   # the root's SetAudioMix records (ds1_to_ds2_audio mainmix)
        elif short in ("SendMsg", "DelayMsg"):
            if isinstance(arg, str) and not arg.startswith("iMsg"):
                d = ms(args[1]) if short == "DelayMsg" and len(args) > 1 else 0.0
                targets.append((arg, delay + d))
        elif short in ("PlayRandomStinger", "PlayEmx", "CFS_Play", "ApplyMix", "SetMixValues"):
            notes.append("%s: %s(%s) not ported" % (name, short, ", ".join(repr(x) for x in args if x is not None)))
    # keep order, drop exact duplicates
    seen, out = set(), []
    for t in targets:
        if t not in seen:
            seen.add(t)
            out.append(t)
    return out, streams


def guid_maker(zs, existing, retail, image_taken):
    counter = [0]

    def make():
        g = zs.record_guid(TAG, counter[0], KIND)
        counter[0] += 1
        if g.upper() in existing or g.upper() in retail:
            raise SystemExit("record GUID %s is taken" % g)
        iid = zs.stream_hash(zs.guid_words(g) + [IMAGE_SALT])
        while iid in image_taken:
            iid = (iid * 33 + 1) & 0xFFFFFFFF
        image_taken.add(iid)
        return g, iid
    return make


def field(fid, flags, value):
    return {"field_id": fid, "flags": flags, "value": value, "enum": None}


def multi_manager(make, mm_type, name, targets):
    if len(targets) > 16:
        raise SystemExit("MultiManager %s has %d targets" % (name, len(targets)))
    g, iid = make()
    fs = [field(F_MM_NAME, 17, name)]
    for k, (msg, delay) in enumerate(targets):
        fs.append(field(F_MM_TARGET[k], 17, msg))
        if delay:
            fs.append(field(F_MM_DELAY[k], 0, float(delay)))
    return {"guid": g, "image_id": iid, "type": mm_type, "matrix": None, "spawn_flags": 1, "components": [], "fields": fs}


def audio_stream(make, pas_type, play, stop, stream_id):
    g, iid = make()
    fs = [field(F_STREAM, 12, stream_id), field(F_PLAY, 17, play)]
    if stop:
        fs.append(field(F_STOP, 17, stop))
    return {"guid": g, "image_id": iid, "type": pas_type, "matrix": None, "spawn_flags": 1, "components": [], "fields": fs}


def build(a):
    import ds2_build_zone_stream as zs
    import ds2_simgroup_write as sw
    root, out = Path(a.root), Path(a.out)
    toc_path = root.with_suffix(".toc")
    A.refuse_game_dir(out)
    if out.resolve() == root.parent.resolve():
        raise SystemExit("out must differ from the root's folder")
    notes = []

    # DS1 Lua
    sections = music_sections(LUA_DIR / "aud_ch01_music.lua")
    ambi = ambiences(LUA_DIR / "aud_ch01_ambi_stream.lua")
    hs = handlers(LUA_DIR / "aud_ch01_logic.lua")

    # root as it is
    original = root.read_bytes()
    _, items = zs.read_assets(root)
    kinds = [it["meta"]["type"] for it in items]
    if kinds.count("SimGroup") != 1 or "SMB" in kinds or "SBK" in kinds:
        raise SystemExit("%s should hold one SimGroup and no audio rows (got %s)" % (root, kinds))
    res = [{"type": it["meta"]["type"], "shdr": bytes(it["shdr"]).hex(), "raw": it["pieces"], "payload": b"", "size": it["meta"]["size"]} for it in items]
    if zs.write_stream(res)[0] != original:
        raise SystemExit("root stream does not rewrite byte exact")
    sg_at = kinds.index("SimGroup")
    meta, payload = items[sg_at]["meta"], items[sg_at]["payload"]
    g = sw.read_group(payload)
    if sw.write_group(g) != payload or g.get("p1_tail"):
        raise SystemExit("root SimGroup does not rebuild byte exact")
    sg_res = {"type": "SimGroup", "name": meta["name"], "path": meta["path"], "payload": payload, "size": len(payload),
              "guid": "00000000-00000000-00000000-00000000"}
    if struct.unpack_from("<I", bytes(items[sg_at]["shdr"]), 32)[0] != len(payload):
        raise SystemExit("root SimGroup header is not the packer's; cannot resize it")
    old_content = sum(r["size"] for r in res)
    names = {r["value"] for r in g["rows"] if r["flags"] == 17}
    if MUS_STOP in names:
        raise SystemExit("root already holds the music records")
    imgs = {im["image_id"]: im for im in g["images"]}
    types = {}
    for r in g["records"]:
        t = tuple(g["types"][imgs[r["image_id"]]["type"]])
        types.setdefault(t[0], t)
    mm_type = types.get(MULTI_MANAGER)
    pas_type = None
    if not mm_type:
        raise SystemExit("no MultiManager in the root to copy the type word from")

    # who sends what in the whole level (root + zones), to report handlers nobody triggers
    senders = collections.Counter()
    level_streams = [root] + sorted((root.parent / root.stem).glob("*.str"))
    for path in level_streams:
        _, its = zs.read_assets(path)
        for it in its:
            if it["meta"]["type"] == "SimGroup":
                gg = sw.read_group(it["payload"])
                for row in gg["rows"]:
                    if row["flags"] == 17 and isinstance(row["value"], str):
                        senders[row["value"]] += 1
                gi = {im["image_id"]: im for im in gg["images"]}
                for r in gg["records"]:
                    tt = tuple(gg["types"][gi[r["image_id"]]["type"]])
                    if tt[0] == PLAY_AUDIO_STREAM:
                        pas_type = pas_type or tt

    if not pas_type:
        raise SystemExit("no PlayAudioStream in the level to copy the type word from")
    primed = primed_streams(hs)
    # handlers -> targets
    plan, stx = {}, set()
    for h, cs in hs.items():
        targets, streams = handler_targets(h, cs, sections, ambi, notes, primed)
        if targets:
            plan[h] = targets
            stx.update(streams)
    used_music = set(sections)
    used_amb = set(ambi)

    # DS1 stream banks: chapter first, global for the rest
    banks = []
    for path in (DS1_CHAPTER, DS1_GLOBAL):
        for name, _, raw in A.stream_banks_of(path):
            banks.append((name, A.StreamBank(raw)))
    by_name = {}
    for bname, b in banks:
        for e in b.entries:
            by_name.setdefault(base_name(b.name(e)), (bname, b, e))
    want = {}
    for k in sorted(used_music):
        want.setdefault(base_name(sections[k][0]), []).append("music " + k)
    for k in sorted(used_amb):
        want.setdefault(base_name(ambi[k]), []).append("ambience " + k)
    for s in sorted(stx):
        want.setdefault(s, []).append("stream")
    chapter_bank = [b for n, b in banks if n.lower().startswith("ch01_flt")]
    for b in chapter_bank:
        for e in b.entries:
            want.setdefault(base_name(b.name(e)), []).append("chapter bank")
    # streams that live in a zone's stream bank (already packed with the zone): id only
    zone_ids = {}
    for man in sorted((WORK_E / "audio/out").glob("*/manifest.json")):
        for s in json.loads(man.read_text(encoding="utf8"))["streams"]:
            zone_ids.setdefault(base_name(s["name"]), (man.parent.name, s["id"]))
    # DS1 resolves some names at run time: ship PA lines per language (_eng is the English stream) and
    # music split in parts (mx_chase_03 -> mx_chase_03a)
    for n in sorted(want):
        if n in by_name or n in zone_ids:
            continue
        for suffix in ("_eng", "a"):
            if n + suffix in by_name:
                by_name[n] = by_name[n + suffix]
                notes.append("%s plays %s%s (%s)" % (n, n, suffix, ", ".join(want[n])))
                break
    missing = sorted(n for n in want if n not in by_name and n not in zone_ids)
    for n in missing:
        notes.append("no DS1 stream bank entry for %s (%s)" % (n, ", ".join(want[n])))

    # stream files, and refuse paths DS2 ships with other content
    entries, staged, skipped = [], [], []
    stream_id = {}
    for n in sorted(want):
        if n not in by_name:
            if n in zone_ids:
                stream_id[n] = zone_ids[n][1]
                notes.append("%s plays from the %s zone bank (only while that zone is loaded)" % (n, zone_ids[n][0]))
            continue
        bname, b, e = by_name[n]
        sname = b.name(e)
        rel = A.stream_file(sname)
        ds1 = A.DS1_STREAMS / rel
        if not ds1.exists():
            notes.append("stream file missing: %s" % ds1)
            continue
        clash = None
        for d in A.DS2_STREAM_DIRS:
            if (d / rel).exists():
                clash = (d / rel).read_bytes() == ds1.read_bytes()
                if not clash:
                    break
        if clash is False:
            # same name in DS2 (its own version of the asset); the entry then plays DS2's file
            skipped.append({"name": sname, "reason": "DS2 ships a different file at %s, that one plays" % rel})
            entries.append(e)
            stream_id[n] = "-".join("%08X" % w for w in b.ident(e))
            continue
        entries.append(e)
        stream_id[n] = "-".join("%08X" % w for w in b.ident(e))
        if clash is None:
            staged.append((sname, ds1, rel))
        else:
            skipped.append({"name": sname, "reason": "DS2 ships this path, identical"})
    if len({b2 for b2 in stream_id.values()}) != len(stream_id):
        notes.append("two names share a stream id")

    # DS2 stream bank
    src = A.StreamBank.__new__(A.StreamBank)
    src.head, src.version, src.packed = banks[-1][1].head, 0x0D, True
    src.entries = entries
    smb, conv_notes = A.convert_stream_bank(src)
    notes += conv_notes
    smb_data = smb.write()
    back = A.StreamBank(smb_data)
    if back.write() != smb_data or sorted(map(back.ident, back.entries)) != sorted(map(src.ident, entries)):
        raise SystemExit("stream bank does not read back")
    words = A.ds2_shdr_words(SMB_PATH, len(smb_data), A.SMB_SHDR_HEAD)
    smb_res = {"type": "SMB", "name": SMB_NAME, "path": SMB_PATH, "payload": smb_data, "size": len(smb_data),
               "resource_id": "%08x" % words[3], "guid_w": "%08x" % words[6]}
    if list(struct.unpack_from("<8I", zs.shdr_body(smb_res), 4)) != words:
        raise SystemExit("packer SHDR of the stream bank differs from the DS2 rule")

    # records
    retail = set()
    for line in (HERE.parent / "analysis/catalog/entities.jsonl").open(encoding="utf-8"):
        retail.add(json.loads(line)["guid"].upper())
    existing = {r["guid"].upper() for r in g["records"]}
    make = guid_maker(zs, existing, retail, zs.retail_image_ids() | {im["image_id"] for im in g["images"]})
    specs, report_rows = [], []
    for k in sorted(used_music):
        sid = stream_id.get(base_name(sections[k][0]))
        if not sid:
            continue
        specs.append(audio_stream(make, pas_type, "ds1_mus_play_" + k, MUS_STOP, sid))
        specs.append(multi_manager(make, mm_type, k, [(MUS_STOP, 0.0), ("ds1_mus_play_" + k, 0.1)]))
        report_rows.append(("music", k, sections[k][0], sid, senders.get(k, 0)))
    for k in sorted(used_amb):
        sid = stream_id.get(base_name(ambi[k]))
        if not sid:
            continue
        specs.append(audio_stream(make, pas_type, "ds1_amb_play_" + k, AMB_STOP, sid))
        specs.append(multi_manager(make, mm_type, "ds1_amb_" + k, [(AMB_STOP, 0.0), ("ds1_amb_play_" + k, 0.1)]))
        report_rows.append(("ambience", k, ambi[k], sid, None))
    for s in sorted(stx):
        sid = stream_id.get(s)
        if not sid:
            continue
        specs.append(audio_stream(make, pas_type, "ds1_stx_" + s, None, sid))
        report_rows.append(("stream", s, s, sid, None))
    known = {r[1] for r in report_rows if r[0] == "music"} | {"ds1_amb_" + r[1] for r in report_rows if r[0] == "ambience"} \
        | {"ds1_stx_" + r[1] for r in report_rows if r[0] == "stream"} | {MUS_STOP, AMB_STOP}
    handler_rows = []
    for h in sorted(plan):
        targets = [t for t in plan[h] if t[0] in known or t[0] in hs or senders.get(t[0])
                   or not t[0].startswith(("ds1_", "mus_"))]
        dropped = [t for t in plan[h] if t not in targets]
        for t in dropped:
            notes.append("%s: target %s has no record, left out" % (h, t[0]))
        if not targets:
            continue
        if h in sections:
            notes.append("%s is a music section and a handler; handler skipped" % h)
            continue
        specs.append(multi_manager(make, mm_type, h, targets))
        handler_rows.append({"message": h, "sent_by_level": senders.get(h, 0), "targets": targets})
    if not a.no_start:
        g2, iid = make()
        specs.append({"guid": g2, "image_id": iid, "type": TRIGGER_AUTO, "matrix": None, "spawn_flags": 1, "components": [],
                      "fields": [field(F_AUTO_TARGET, 17, START_HANDLER), field(F_AUTO_DELAY, 0, START_DELAY)]})

    group = sw.merge_groups(g, sw.read_group(sw.build_logic_group(g["identity"], specs, None)))
    gb = sw.read_group(group)
    if gb["identity"] != g["identity"] or len(gb["records"]) != len(g["records"]) + len(specs):
        raise SystemExit("new root SimGroup does not read back")
    sg_res = dict(sg_res, payload=group, size=len(group))
    shdr = bytearray(items[sg_at]["shdr"]); struct.pack_into("<I", shdr, 32, len(group))
    res[sg_at] = {"type": "SimGroup", "shdr": bytes(shdr).hex(), "payload": group, "size": len(group)}; res.insert(0, smb_res)
    data = zs.write_stream(res)[0]
    zs.validate_layout(data)
    new_content = sum(r["size"] for r in res)

    toc_data = toc_path.read_bytes()
    toc = zs.Toc.read(toc_data)
    if toc.write() != toc_data:
        raise SystemExit("TOC does not rewrite byte exact")
    entry = [e for e in toc.entries if e["key"] == g["identity"]]
    if len(entry) != 1 or entry[0]["size"] != old_content:
        raise SystemExit("TOC has no root descriptor of identity %08X and size %d" % (g["identity"], old_content))
    entry[0]["size"] = new_content
    new_toc = toc.write()
    if len(new_toc) != len(toc_data) or zs.Toc.read(new_toc).write() != new_toc:
        raise SystemExit("new TOC does not rewrite byte exact")

    out.mkdir(parents=True, exist_ok=True)
    (out / root.name).write_bytes(data)
    (out / toc_path.name).write_bytes(new_toc)
    problems = ["root: %s" % e for e in zs.verify(out / root.name, out / toc_path.name, quiet=True)["errors"]]
    _, back_items = zs.read_assets(out / root.name)
    if [it["meta"]["type"] for it in back_items] != [r["type"] for r in res] or back_items[0]["payload"] != smb_data or back_items[sg_at + 1]["payload"] != group:
        problems.append("root does not read back as written")
    for zone in sorted((root.parent / root.stem).glob("*.str")):
        rep = zs.verify(zone, out / toc_path.name, quiet=True)
        problems += ["%s: %s" % (zone.name, e) for e in rep["errors"]]
    streams_out = out.parent / "audiostreams"
    for sname, ds1, rel in staged:
        t = streams_out / rel
        t.parent.mkdir(parents=True, exist_ok=True)
        t.write_bytes(ds1.read_bytes())
    report = {
        "root_in": str(root), "root_out": str(out / root.name), "toc_out": str(out / toc_path.name),
        "content": [old_content, new_content], "resources": [r["type"] for r in res], "records_added": len(specs),
        "smb_entries": len(entries), "streams_staged": [s[2] for s in staged], "streams_skipped": skipped,
        "music_sections": len([r for r in report_rows if r[0] == "music"]),
        "ambiences": len([r for r in report_rows if r[0] == "ambience"]),
        "scripted_streams": len([r for r in report_rows if r[0] == "stream"]),
        "handlers": handler_rows, "rows": report_rows, "notes": notes, "problems": problems,
        "start": None if a.no_start else [START_HANDLER, START_DELAY],
        "sha256": {root.name: hashlib.sha256(data).hexdigest(), toc_path.name: hashlib.sha256(new_toc).hexdigest()},
    }
    (out / "music_report.json").write_bytes((json.dumps(report, indent=1) + "\n").encode())
    print("root %08X: +SMB %d entries (%d bytes), +%d records (%d music, %d ambience, %d streams, %d handlers), content %d -> %d"
          % (g["identity"], len(entries), len(smb_data), len(specs), report["music_sections"], report["ambiences"],
             report["scripted_streams"], len(handler_rows), old_content, new_content))
    print("streams staged %d -> %s, skipped %d; handlers sent by the level %d of %d; notes %d; problems %d"
          % (len(staged), streams_out, len(skipped), sum(1 for h in handler_rows if h["sent_by_level"]), len(handler_rows),
             len(notes), len(problems)))
    for p in problems:
        print("  PROBLEM", p)
    return 1 if problems else 0


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--root", default=str(DEFAULT_ROOT), help="built level root .str (its .toc beside it, zones in <stem>/)")
    p.add_argument("--out", default=str(DEFAULT_OUT), help="output folder for the root and TOC copies")
    p.add_argument("--no-start", action="store_true", help="no TriggerAuto for the start checkpoint's handler")
    return build(p.parse_args())


if __name__ == "__main__":
    sys.exit(main())
