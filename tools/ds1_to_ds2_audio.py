#!/usr/bin/env python3
"""DS1 zone audio (sound banks .sbk, stream banks .smb) as DS2 resources.

Both games use the EARS "sbnk" bank: file header, session (events, variant lists, containers, commands, two sorted
lookup tables), then "sdat" with SNR sounds.  DS1 writes version 0xCE, DS2 version 0xD1.  0xD1 drops the voice
slot block (offset and size, so the later session words move up by 8), grows events from 0x48 to 0x50 bytes and
keeps everything else, including the 0x94 byte container variants, the 8 byte commands, the 24 byte key and name
rows and the sdat entry table.  DS1 sounds are EA-XAS v1 (codec 4); DS2 retail uses EALayer3 (codec 7) but the
DS2 engine also decodes codec 4 (custom_sounds.py ships such banks), so the sound payloads carry over unchanged.

PlaySound ids reach a bank event through key = fold(id) (v = v * 33 + w over the four dwords) in both games.
PlayAudioStream ids are looked up whole in the stream banks; the stream files are the same SNU files in both.
Mix categories (sdbm of the name) differ between the games and are remapped by name.

  python -I ds1_to_ds2_audio.py survey ARCHIVE.str ... [--list F --root R] [--fields]   rebuild every bank
  python -I ds1_to_ds2_audio.py smb-survey ARCHIVE.str ... [--list F --root R]          same for stream banks
  python -I ds1_to_ds2_audio.py dump ARCHIVE.str|BANK.sbk         events of each bank
  python -I ds1_to_ds2_audio.py keys                              PlaySound ids against bank key rows (DS2)
  python -I ds1_to_ds2_audio.py convert DS1_ZONE.str OUT_DIR [--entities ZONE.json --also ARCHIVE ...]
  python -I ds1_to_ds2_audio.py convert-all DS1_CHAPTER_DIR OUT_DIR [--entities-dir DIR]
  python -I ds1_to_ds2_audio.py stream SRC_RANDOMIZER DST_RANDOMIZER --zone Z.str --toc C.toc --audio OUT/ZONE
  python -I ds1_to_ds2_audio.py stream SRC_RANDOMIZER DST_RANDOMIZER --all-zones --stage-all --toc C.toc --audio OUT
  python -I ds1_to_ds2_audio.py mainmix [--root LEVEL/ds1_ch01.str] [--toc T.toc] [--out DIR]   level main mix
  python -I ds1_to_ds2_audio.py asset-maps [--audio OUT] [--out DIR]   audio id maps for ds2_simgroup_write --asset-map

Read-only on its inputs; never writes into a game folder.
"""
from __future__ import annotations

import argparse
import collections
import json
import re
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from ds2_paths import WORK  # noqa: E402

SBK_TYPE = "SBK"
S = 0x18
ROW = 24
VARIANT = 0x94
ENTRY_MARKER, ENTRY_END = 0x0313BABE, 0xFEEDFEED
DS1_GAME = Path(r"W:\SteamLibrary\steamapps\common\Dead Space")

# session word offsets per bank version
LAYOUTS = {
    0xCE: {"lists": 0x0C, "nlists": 0x10, "dwords": 0x14, "cont": 0x18, "cont_size": 0x1C, "cmd": 0x20,
           "cmd_size": 0x24, "slots": 0x28, "slot_size": 0x2C, "keys": 0x30, "names": 0x34, "nev": 0x38,
           "nrows": 0x3C, "hash": 0x44, "area": 0x50, "area_size": 0x54, "evoffs": 0x58,
           "event": 0x48, "ev_bytes": 0x14, "ev_hash2": 0x3C, "ev_cmd": 0x40, "ev_slot": 0x44},
    0xD1: {"lists": 0x0C, "nlists": 0x10, "dwords": 0x14, "cont": 0x18, "cont_size": 0x1C, "cmd": 0x20,
           "cmd_size": 0x24, "keys": 0x28, "names": 0x2C, "nev": 0x30, "nrows": 0x34, "hash": 0x3C,
           "area": 0x48, "area_size": 0x4C, "evoffs": 0x50,
           "event": 0x50, "ev_bytes": 0x1C, "ev_hash2": 0x48, "ev_cmd": 0x4C},
}


# SHDR words 0-2 of every retail DS2 bank; ids are the 64 bit sdbm of the resource path (low half x3, high half
# in word 6), checked on all DS2 SBK and SMB resources surveyed
SBK_TYPE_ID = 0x39030F7C
SBK_SHDR_HEAD = (0x7A10372B, 0x00011000, SBK_TYPE_ID)


def sdbm64(text):
    value = 0
    for char in text.lower():
        value = (value * 65599 + ord(char)) & 0xFFFFFFFFFFFFFFFF
    return value


def ds2_shdr_words(path, size, head=SBK_SHDR_HEAD):
    h = sdbm64(path)
    lo, hi = h & 0xFFFFFFFF, h >> 32
    return [*head, lo, lo, lo, hi, size]


# Mix categories are sdbm(name).  DS1 names come from strings in its compiled audio Lua scripts (all 33 ch01,
# chapter and global bank categories resolve), DS2 names from frontend_global_assets global.aub.  Only
# prop_grondo and grondo exist in both games, so every other DS1 category is moved to the closest DS2 channel.
DS1_TO_DS2_CATEGORY = {
    "prop_use": "prop", "prop_vfx": "prop", "prop_very_filtered": "prop", "prop_vent": "prop",
    "prop_grondo": "prop_grondo",
    "grondo": "grondo", "prop_amb": "ambi_positional", "prop_ship_sounds": "ambi_positional",
    "creepy_ambi": "ambi_dynamic", "prop_explos": "destruction", "havok_impact": "havok",
    "airless_only_unfiltered": "decompression",
    "weap_pc_fire": "weapon", "weap_pc_impact": "weapon", "weap_pc_fly": "weapon_ds2_projectile",
    "weap_pc_foley": "weapon_foley", "weap_ai_impact": "foley_ai",
    "char_pc_vo": "vox_pc", "char_ai_vo": "vox_ai", "char_pc_fs": "foley_pc_fs", "char_ai_fs": "foley_ai",
    "char_pc_cloth": "foley_pc_filtered", "char_pc_impact": "foley_pc_filtered",
    "isaac_the_pimp": "foley_pc_filtered", "char_pc_hth": "melee_pc", "char_pc_combat": "melee_pc",
    "char_pc_heartbeat": "foley_pc_unfiltered", "rig_alwayson": "foley_pc_unfiltered",
    "char_ai_impact": "foley_ai", "char_ai_misc": "foley_ai", "boss": "foley_boss",
    "ui": "ui_hud_front_end", "ui_other": "ui_hud_front_end", "rig": "ui_hud_front_end",
}
DS2_CATEGORIES = ("vo_se vo_se_fx_split vo_vlog vo_alog vo_computer music_grondo music_looped music_stinger grondo "
                  "stream_grondo_discrete prop_grondo decompression ambi_stream_discrete ambi_quad_locations "
                  "ambi_positional ambi_dynamic env_video prop havok destruction sfx_hack_panel weapon weapon_ds2 "
                  "weapon_ds2_projectile weapon_foley melee_pc melee_ai foley_boss vox_boss boss_stream_positional "
                  "foley_pc_unfiltered foley_pc_filtered foley_pc_fs foley_ai vox_pc vox_ai ui_hud_front_end "
                  "ui_hud_stream ui_titles ambi_stream_dynamic1 ambi_stream_dynamic2 shared").split()
FALLBACK_CATEGORY = "prop"


def category_map():
    """{DS1 hash: DS2 hash} and {hash: name} for reports."""
    missing = set(DS1_TO_DS2_CATEGORY.values()) - set(DS2_CATEGORIES)
    if missing:
        raise ValueError("not DS2 categories: %s" % sorted(missing))
    names = {sdbm(n): n for n in list(DS1_TO_DS2_CATEGORY) + DS2_CATEGORIES}
    return {sdbm(a): sdbm(b) for a, b in DS1_TO_DS2_CATEGORY.items()}, names


def u32(raw, at):
    return struct.unpack_from("<I", raw, at)[0]


def sdbm(text):
    value = 0
    for char in text.lower():
        value = (value * 65599 + ord(char)) & 0xFFFFFFFF
    return value


def fold_key(words):
    """Bank key of a 16 byte PlaySound id (v = v * 33 + w, DS1 0x00402600)."""
    value = 0
    for w in words:
        value = (value * 33 + w) & 0xFFFFFFFF
    return value


class Bank:
    def __init__(self, raw: bytes):
        if raw[:4] != b"sbnk":
            raise ValueError("not a sound bank")
        self.raw = raw
        self.version, size, tail, sdat, tail2 = struct.unpack_from("<5I", raw, 4)
        if self.version not in LAYOUTS:
            raise ValueError("unknown bank version %X" % self.version)
        if sdat + tail != len(raw) or tail2 != tail or raw[sdat:sdat + 4] != b"sdat":
            raise ValueError("header does not match the file")
        L = self.L = LAYOUTS[self.version]

        def s(name):
            return u32(raw, S + L[name])
        self.session_size, self.sdat = size, sdat
        known = {L[k] for k in L if not k.startswith("ev")}
        self.extra = {o: u32(raw, S + o) for o in range(0, L["evoffs"], 4) if o not in known}
        nev, nrows, area = s("nev"), s("nrows"), s("area")
        self.event_offsets = [u32(raw, S + L["evoffs"] + 4 * i) for i in range(nev)]
        self.events = [bytes(raw[S + area + o:S + area + o + L["event"]]) for o in self.event_offsets]
        self.area_gap = area - (L["evoffs"] + 4 * nev)
        self.containers, by_offset, pos = [], {}, 0
        cont_end = s("cont_size")
        while pos < cont_end:
            at = S + s("cont") + pos
            count = u32(raw, at)
            by_offset[pos] = len(self.containers)
            self.containers.append([(raw[at + 4 + k * VARIANT:at + 4 + k * VARIANT + VARIANT - 4],
                                     u32(raw, at + k * VARIANT + VARIANT)) for k in range(count)])
            pos += 4 + count * VARIANT
        self.lists = []
        for i in range(s("nlists")):
            count, off = struct.unpack_from("<II", raw, S + s("lists") + 8 * i)
            self.lists.append([by_offset[u32(raw, S + s("dwords") + off + 4 * j)] for j in range(count)])
        self.commands = raw[S + s("cmd"):S + s("cmd") + s("cmd_size")]
        self.slots = raw[S + s("slots"):S + s("slots") + s("slot_size")] if "slots" in L else b""
        self.key_rows = [struct.unpack_from("<6I", raw, S + s("keys") + ROW * i) for i in range(nev)]
        self.name_rows = [struct.unpack_from("<6I", raw, S + s("names") + ROW * i) for i in range(nrows)]
        self.name_hash = s("hash")
        count = u32(raw, sdat + 4)
        entries = [struct.unpack_from("<4I", raw, sdat + 8 + 16 * i) for i in range(count)]
        self.entry_ok = all(e[1] == ENTRY_MARKER and e[3] == ENTRY_END for e in entries)
        self.sound_index = [e[0] for e in entries]
        offs = [e[2] for e in entries] + [len(raw) - sdat]
        self.sounds = [raw[sdat + offs[i]:sdat + offs[i + 1]] for i in range(count)]

    def codecs(self):
        return collections.Counter((u32(snd[:4][::-1], 0) >> 24) & 15 if snd else -1 for snd in self.sounds)

    def write(self) -> bytes:
        """Lay the bank out the way retail does (order: event offsets, events, lists, list dwords, containers,
        commands, [slots], key rows, name rows; sdat aligned to 0x40)."""
        L = self.L
        nev = len(self.events)
        area = L["evoffs"] + 4 * nev + self.area_gap
        lists_at = area + L["event"] * nev
        flat = [c for lst in self.lists for c in lst]
        dwords_at = lists_at + 8 * len(self.lists)
        cont_at = dwords_at + 4 * len(flat)
        cont, cont_off = bytearray(), []
        for variants in self.containers:
            cont_off.append(len(cont))
            cont += struct.pack("<I", len(variants))
            for params, index in variants:
                cont += params + struct.pack("<I", index)
        cmd_at = cont_at + len(cont)
        slot_at = cmd_at + len(self.commands)
        keys_at = slot_at + len(self.slots)
        names_at = keys_at + ROW * nev
        size = names_at + ROW * len(self.name_rows)
        sess = bytearray(size)
        hdr = {"lists": lists_at, "nlists": len(self.lists), "dwords": dwords_at, "cont": cont_at,
               "cont_size": len(cont), "cmd": cmd_at, "cmd_size": len(self.commands), "keys": keys_at,
               "names": names_at, "nev": nev, "nrows": len(self.name_rows), "hash": self.name_hash,
               "area": area, "area_size": L["event"] * nev}
        if "slots" in L:
            hdr.update(slots=slot_at, slot_size=len(self.slots))
        for k, v in hdr.items():
            struct.pack_into("<I", sess, L[k], v)
        for o, v in self.extra.items():
            struct.pack_into("<I", sess, o, v)
        for i in range(nev):
            o = L["event"] * i
            struct.pack_into("<I", sess, L["evoffs"] + 4 * i, o)
            sess[area + o:area + o + L["event"]] = self.events[i]
        pos = 0
        for i, lst in enumerate(self.lists):
            struct.pack_into("<II", sess, lists_at + 8 * i, len(lst), 4 * pos)
            for c in lst:
                struct.pack_into("<I", sess, dwords_at + 4 * pos, cont_off[c])
                pos += 1
        sess[cont_at:cmd_at] = cont
        sess[cmd_at:slot_at] = self.commands
        sess[slot_at:keys_at] = self.slots
        for i, r in enumerate(sorted(self.key_rows)):
            struct.pack_into("<6I", sess, keys_at + ROW * i, *r)
        for i, r in enumerate(sorted(self.name_rows)):
            struct.pack_into("<6I", sess, names_at + ROW * i, *r)
        sdat = (S + size + 0x3F) // 0x40 * 0x40
        table = bytearray(b"sdat" + struct.pack("<I", len(self.sounds)))
        off = 8 + 16 * len(self.sounds)
        for i, snd in enumerate(self.sounds):
            table += struct.pack("<4I", self.sound_index[i], ENTRY_MARKER, off, ENTRY_END)
            off += len(snd)
        tail = len(table) + sum(len(x) for x in self.sounds)
        out = bytearray(b"sbnk" + struct.pack("<5I", self.version, size, tail, sdat, tail))
        out += sess
        out += bytes(sdat - len(out))
        out += table
        for snd in self.sounds:
            out += snd
        return bytes(out)


# ---------------------------------------------------------------- archives

def archive_resources(path, types=None):
    from ds1_to_ds2_geo import read_archive
    return read_archive(path, types)


def banks_of(path):
    path = Path(path)
    if path.suffix.lower() == ".str":
        for r in archive_resources(path, {SBK_TYPE}):
            yield r["name"], r, r["data"]
    else:
        yield path.name, None, path.read_bytes()


# ---------------------------------------------------------------- DS1 -> DS2

def event_ce_to_d1(e: bytes) -> bytes:
    """0x48 byte DS1 event -> 0x50 byte DS2 event.

    DS1: +00 hash, +04 flags, +08 distance, +0C category, +10 ?, +14 bytes, +18 ?, +1C kind (0x50 loop, 0x20 once),
    +20..+38 floats (+34 volume), +3C hash, +40 command offset, +44 slot offset.
    DS2: +00 hash, +04 flags, +08 distance, +0C float (new), +10 0, +14 0, +18 category, +1C bytes, +20 0,
    +24 kind, +28 int (new), +2C..+44 the DS1 floats (+2C rolloff 10/distance, +40 volume), +48 hash,
    +4C command offset.  New DS2 words get their most common retail value (zero).  Byte 1 of +1C is 3 in DS1
    and 1-4 in DS2 (3 in about 2,400 of 11,842 events), so it is kept.  The DS1 0xFF word at +18 and the
    DS1 word at +10 have no DS2 counterpart (+20 is zero in every DS2 event)."""
    d = bytearray(0x50)
    d[0x00:0x0C] = e[0x00:0x0C]
    d[0x18:0x1C] = e[0x0C:0x10]
    d[0x1C:0x20] = e[0x14:0x18]
    d[0x24:0x28] = e[0x1C:0x20]
    d[0x2C:0x48] = e[0x20:0x3C]
    d[0x48:0x50] = e[0x3C:0x44]
    return bytes(d)


def convert_bank(bank: Bank, category_map=None) -> Bank:
    if bank.version != 0xCE:
        raise ValueError("not a DS1 bank")
    out = Bank.__new__(Bank)
    out.__dict__.update(bank.__dict__)
    out.version, out.L = 0xD1, LAYOUTS[0xD1]
    out.events = []
    for e in bank.events:
        d = bytearray(event_ce_to_d1(e))
        if category_map:
            cat = u32(d, 0x18)
            struct.pack_into("<I", d, 0x18, category_map.get(cat, cat))
        out.events.append(bytes(d))
    out.slots = b""
    known = {LAYOUTS[0xD1][k] for k in LAYOUTS[0xD1] if not k.startswith("ev")}
    out.extra = {o: v for o, v in bank.extra.items() if o < 0x0C and o not in known}
    out.extra[0x00] = 0xD1
    out.area_gap = 0
    return out


# ---------------------------------------------------------------- stream banks (.smb)
#
# A stream bank maps PlayAudioStream ids to .exa stream files (audiostreams/<name[4:12]>/<name>.snu in both
# games).  File: 8 runtime bytes, +0x08 offset of the header (0x0C); header: version (DS1 0x0D, DS2 0x10),
# count, offset of the entry offset table.  The table is sorted by the 16 byte id (four u32 compared in order,
# DS2 AudioStreamBank::FindById), entries follow in table order.
# DS1 entry, 0x70 bytes: u16 0x11, u16 flags, id, 0, four floats (+18 min distance, +1C max distance, +20, +24),
#   +28 float, +2C float (-1 mostly), +30 int, +34 mix category, +38 stream class, +3C duck snapshot,
#   +40 name (inline, 0x2C bytes), +6C hash.
# DS2 entry: u16 0x16, u16 flags, id, 0, the same four floats, +28 float (1.0 in 1875 of 1892), +2C int,
#   +30 mix category, +34 stream class, +38 name hash (FindStxByName), +3C pointer used only with flag 0x80,
#   +40 name offset (0x48), +44 offset of optional extra data, +48 name, NUL, padded to 4.

SMB_TYPE_ID = 0x390E1228
SMB_SHDR_HEAD = (0x5393AC01, 0x00010010, SMB_TYPE_ID)

# DS1 stream categories -> DS2 stream categories (only names DS2 retail stream banks use)
DS1_TO_DS2_STREAM_CATEGORY = {
    "prop_amb": "ambi_stream_discrete", "stream_amb": "ambi_stream_discrete", "prop_use": "ambi_stream_discrete",
    "stream_amb_quad": "ambi_quad_locations", "stream_comp_vo": "vo_computer", "stream_vo": "vo_se",
    "stream_vosfx": "vo_se", "stream_vosfx_2": "vo_se", "stream_vosfx_3": "vo_se", "stream_vosfx_pos": "vo_se",
    "char_ai_vo": "vo_se", "bart": "vox_pc", "stream_a_log": "vo_alog", "stream_v_log": "vo_alog",
    "stream_mus_stinger": "music_stinger", "stream_mus_multi": "music_looped", "stream_mus": "music_looped",
    "daves_house_of_rock": "music_looped", "grondo": "grondo", "prop_grondo": "prop_grondo",
    "boss": "boss_stream_positional", "stream_boss": "boss_stream_positional", "ui": "ui_hud_stream", "stream_fullvol_nopause": "ui_hud_stream",
}
STREAM_FALLBACK = "ambi_stream_discrete"
# DS1 stream class names DS2 stream banks still carry at +34
STREAM_CLASSES = ("stream_vo stream_vo_sfx stream_vosfx stream_vosfx_2 stream_vosfx_3 stream_vosfx_pos "
                  "stream_mus_multi stream_mus_stinger stream_mus stream_amb_quad stream_amb stream_a_log "
                  "stream_comp_vo stream_fullvol_nopause stream_boss grondo prop_grondo boss").split()


class StreamBank:
    def __init__(self, raw: bytes):
        if u32(raw, 8) != 0x0C:
            raise ValueError("not a stream bank")
        self.raw = raw
        self.head = raw[:8]
        self.version, count, table = struct.unpack_from("<3I", raw, 0x0C)
        if self.version not in (0x0D, 0x10) or table != 0x18:
            raise ValueError("unknown stream bank version %X" % self.version)
        offs = list(struct.unpack_from("<%dI" % count, raw, table))
        ends = offs[1:] + [len(raw)]
        self.entries = [raw[o:e] for o, e in zip(offs, ends)]
        self.packed = offs == sorted(offs) and (not offs or offs[0] == table + 4 * count)

    def ident(self, e):
        return struct.unpack_from("<4I", e, 4)

    def name(self, e):
        at = 0x40 if self.version == 0x0D else u32(e, 0x40)
        return e[at:e.index(b"\0", at)].decode("latin1")

    def write(self) -> bytes:
        entries = sorted(self.entries, key=self.ident)
        out = bytearray(self.head + struct.pack("<4I", 0x0C, self.version, len(entries), 0x18))
        at = 0x18 + 4 * len(entries)
        for e in entries:
            out += struct.pack("<I", at)
            at += len(e)
        for e in entries:
            out += e
        return bytes(out)


def stream_entry_0d_to_10(e: bytes, cat_map, known_classes):
    """One DS1 entry as a DS2 entry; returns (bytes, notes)."""
    notes = []
    name = e[0x40:e.index(b"\0", 0x40)]
    d = bytearray(0x48)
    struct.pack_into("<HH", d, 0, 0x16, u32(e, 0) >> 16 & 0x7F)
    d[0x04:0x28] = e[0x04:0x28]
    struct.pack_into("<f", d, 0x28, 1.0)
    d[0x2C:0x30] = e[0x30:0x34]
    cat = u32(e, 0x34)
    to = cat_map.get(cat)
    if to is None:
        notes.append("category %08X -> fallback %s" % (cat, STREAM_FALLBACK))
        to = sdbm(STREAM_FALLBACK)
    struct.pack_into("<I", d, 0x30, to)
    cls = u32(e, 0x38)
    struct.pack_into("<I", d, 0x34, cls if cls in known_classes else 0)
    if cls not in known_classes:
        notes.append("stream class %08X dropped" % cls)
    d[0x38:0x3C] = e[0x6C:0x70]
    struct.pack_into("<I", d, 0x40, 0x48)
    d += name + b"\0"
    d += bytes(-len(d) & 3)
    return bytes(d), notes


def convert_stream_bank(bank: StreamBank):
    if bank.version != 0x0D:
        raise ValueError("not a DS1 stream bank")
    cat_map = {sdbm(a): sdbm(b) for a, b in DS1_TO_DS2_STREAM_CATEGORY.items()}
    known = {sdbm(n) for n in STREAM_CLASSES}
    out = StreamBank.__new__(StreamBank)
    out.head, out.version, out.packed = bank.head, 0x10, True
    out.entries, notes = [], []
    for e in bank.entries:
        if len(e) != 0x70:
            raise ValueError("DS1 stream entry of %d bytes" % len(e))
        d, n = stream_entry_0d_to_10(e, cat_map, known)
        out.entries.append(d)
        notes += ["%s: %s" % (bank.name(e), x) for x in n]
    return out, notes


def stream_banks_of(path):
    path = Path(path)
    if path.suffix.lower() == ".str":
        for r in archive_resources(path, {"SMB"}):
            yield r["name"], r, r["data"]
    else:
        yield path.name, None, path.read_bytes()


def cmd_smb_survey(a):
    inputs = list(a.inputs)
    if a.list:
        root = Path(a.root) if a.root else WORK
        inputs += [root / line.strip().replace("\\", "/") for line in open(a.list) if line.strip()]
    total, fails, versions = 0, [], collections.Counter()
    for src in inputs:
        for name, res, raw in stream_banks_of(src):
            total += 1
            try:
                b = StreamBank(raw)
            except ValueError as exc:
                fails.append((str(src), name, str(exc)))
                continue
            versions["%X" % b.version] += 1
            if b.version == 0x10 and b.write() != raw:
                fails.append((str(src), name, "rebuild differs"))
            if b.version == 0x0D:
                conv, _ = convert_stream_bank(b)
                back = StreamBank(conv.write())
                if sorted(back.name(e) for e in back.entries) != sorted(b.name(e) for e in b.entries):
                    fails.append((str(src), name, "converted names differ"))
                if back.write() != conv.write():
                    fails.append((str(src), name, "converted bank does not rebuild"))
            if res is not None and b.version == 0x10:
                w = res["words"]
                if w != ds2_shdr_words(res["path"], w[7], SMB_SHDR_HEAD):
                    fails.append((str(src), name, "SHDR words differ from the path rule: %s" % w))
    print("stream banks", total, "versions", dict(versions), "failures", len(fails))
    for f in fails[:20]:
        print("  ", *f)
    return 1 if fails else 0


# ---------------------------------------------------------------- commands

def cmd_survey(a):
    versions, codecs, fails, total = collections.Counter(), collections.Counter(), [], 0
    fields = collections.defaultdict(collections.Counter)
    inputs = list(a.inputs)
    if a.list:
        root = Path(a.root) if a.root else WORK
        inputs += [root / line.strip().replace("\\", "/") for line in open(a.list) if line.strip()]
    for src in inputs:
        if not Path(src).exists():
            fails.append((str(src), "", "missing"))
            continue
        for name, res, raw in banks_of(src):
            total += 1
            try:
                b = Bank(raw)
            except ValueError as exc:
                fails.append((str(src), name, str(exc)))
                continue
            versions[hex(b.version)] += 1
            codecs.update(b.codecs())
            if b.write() != raw:
                fails.append((str(src), name, "rebuild differs"))
            for e in b.events:
                for o in range(4, b.L["event"], 4):
                    fields[o][u32(e, o)] += 1
            if res is not None and b.version == 0xD1:
                w = res["words"]
                rule = ds2_shdr_words(res["path"], w[7])
                if w != rule:
                    fails.append((str(src), name, "SHDR words differ from the path rule: %s" % w))
            if res is not None and a.verbose:
                print(name, hex(b.version), "words", " ".join("%08X" % w for w in res["words"]))
    print("banks", total, "versions", dict(versions), "codecs", dict(codecs))
    print("rebuild failures", len(fails))
    for f in fails[:20]:
        print("  ", *f)
    if a.fields:
        for o in sorted(fields):
            c = fields[o]
            print("+%02X distinct %d top %s" % (o, len(c), ", ".join("%08X:%d" % kv for kv in c.most_common(4))))
    return 1 if fails else 0


def cmd_dump(a):
    for name, res, raw in banks_of(a.input):
        b = Bank(raw)
        print("%s version %X events %d sounds %d codecs %s name %08X" % (name, b.version, len(b.events),
              len(b.sounds), dict(b.codecs()), b.name_hash))
        if res is not None:
            print("  SHDR", " ".join("%08X" % w for w in res["words"]))
        keys = {r[1]: r[0] for r in b.key_rows}
        for i, e in enumerate(b.events):
            print("  %2d key %08X %s" % (i, keys.get(i, 0), e.hex(" ", 4)))


def cmd_keys(a):
    """For each DS2 PlaySound audio script id, is fold(id) a key row of a bank in the same level archive?"""
    cat = HERE.parent / "analysis" / "catalog" / "entities.jsonl"
    ids = collections.defaultdict(set)
    for line in open(cat, encoding="utf8"):
        if '"PlaySound"' not in line:
            continue
        e = json.loads(line)
        for im in e["images"]:
            for f in im["fields"]:
                if f.get("name") in ("CMD_SetAudioScript", "CMD_SetAudioScriptFile") and f.get("guid_candidate"):
                    ids[e["archive"]].add(f["guid_candidate"])
    hit = miss = 0
    for arch in sorted(ids)[:a.limit]:
        keys, names = set(), set()
        for _, _, raw in banks_of(WORK / arch):
            b = Bank(raw)
            keys |= {r[0] for r in b.key_rows}
            names |= {r[5] for r in b.key_rows}
        h = m = 0
        for g in ids[arch]:
            w = [int(x, 16) for x in g.split("-")]
            if fold_key(w) in keys:
                h += 1
            else:
                m += 1
                if a.verbose:
                    print("   miss", g, "fold %08X" % fold_key(w), "w0 in names", w[0] in names)
        print(arch, "ids", len(ids[arch]), "hit", h, "miss", m, "bank keys", len(keys))
        hit, miss = hit + h, miss + m
    print("total hit", hit, "miss", miss)


def check_references(entities_json, archives):
    """Which bank answers each audio guid of a translated DS1 zone (entities agent output)."""
    key_owner = {}
    for arch in archives:
        for name, _, raw in banks_of(arch):
            for r in Bank(raw).key_rows:
                key_owner.setdefault(r[0], (Path(arch).name, name, r[1]))
    stream_owner = {}
    for arch in archives:
        for name, _, raw in stream_banks_of(arch):
            sb = StreamBank(raw)
            for e in sb.entries:
                stream_owner.setdefault(sb.ident(e), (Path(arch).name, name, sb.name(e)))
    d = json.loads(Path(entities_json).read_text(encoding="utf8"))
    rows, summary = [], collections.Counter()
    for ent in d["entities"]:
        for comp in ent.get("components", []):
            for f in comp.get("fields", []):
                if f.get("ds2_type") != "guid" or comp.get("ds2_level") not in (
                        "PlaySound", "PlayAudioStream", "LuaAudioScript", "SetAudioMix"):
                    continue
                words = [int(x, 16) for x in str(f["value"]).split("-")]
                if comp["ds2_level"] == "PlayAudioStream":
                    owner = stream_owner.get(tuple(words))
                else:
                    owner = key_owner.get(fold_key(words))
                rows.append({"entity": ent["index"], "guid": ent["guid"], "class": comp["ds2_level"],
                             "cmd": f["cmd"], "value": f["value"], "key": "%08X" % fold_key(words),
                             "bank": owner[1] if owner else None, "event": owner[2] if owner else None})
                summary[(comp["ds2_level"], f["cmd"], owner[1] if owner else "unresolved")] += 1
    return {"rows": rows, "summary": [" ".join(k) + " x%d" % v for k, v in sorted(summary.items())]}


DS1_STREAMS = DS1_GAME / "audiostreams"
DS2_STREAM_DIRS = (WORK / "ds2dat1" / "audiostreams", WORK.parent / "audiostreams")


def stream_file(name):
    """Relative stream path; both games put <name>.snu into a folder named name[4:12]."""
    base = name[:-4] if name.lower().endswith(".exa") else name
    return "%s/%s.snu" % (base[4:12], name)


def snu_codec(path):
    head = Path(path).open("rb").read(0x18)
    return head[0x10] & 15 if len(head) > 0x10 else None


def bank_entry(res, name, data, out_dir, head, type_name, type_id, extra):
    fname = name.replace("\\", "_")
    (out_dir / fname).write_bytes(data)
    path = res["path"] if res else "levels\\" + name
    words = ds2_shdr_words(path, len(data), head)
    entry = {"file": fname, "payload": str(out_dir / fname), "name": res["name"] if res else name, "path": path,
             "type": type_name, "type_id": "%08x" % type_id, "resource_id": "%08x" % words[3],
             "guid_w": "%08x" % words[6], "shdr_words": ["%08x" % w for w in words],
             "order": 0 if type_name == "SMB" else 1,
             "ds1_shdr_words": ["%08x" % w for w in res["words"]] if res else None, "size": len(data)}
    entry.update(extra)
    return entry


def convert_zone(src_path, out_dir, entities=None, also=()):
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    # retail zone archives start with the audio: SMB, SBK, then textures (manifest "order")
    manifest = {"source": str(src_path), "resources": [], "streams": []}
    cmap, cnames = category_map()
    for name, res, raw in banks_of(src_path):
        src = Bank(raw)
        problems = []
        if src.write() != raw:
            problems.append("DS1 bank does not rebuild byte-exact")
        dst = convert_bank(src, cmap)
        cats = collections.Counter()
        for e in src.events:
            c = u32(e, 0x0C)
            to = cmap.get(c)
            if to is None:
                problems.append("category %08X has no DS2 mapping (left as is)" % c)
            cats["%s -> %s" % (cnames.get(c, "%08X" % c), cnames.get(to, "?"))] += 1
        data = dst.write()
        back = Bank(data)
        if back.write() != data:
            problems.append("converted bank does not rebuild")
        if back.sounds != src.sounds:
            problems.append("sound payloads changed")
        if sorted(back.key_rows) != sorted(src.key_rows) or sorted(back.name_rows) != sorted(src.name_rows):
            problems.append("lookup rows changed")
        for i, (e1, e2) in enumerate(zip(src.events, back.events)):
            if e1[:0x0C] != e2[:0x0C] or e1[0x3C:0x44] != e2[0x48:0x50] or e1[0x20:0x3C] != e2[0x2C:0x48]:
                problems.append("event %d moved wrongly" % i)
        manifest["resources"].append(bank_entry(res, name, data, out_dir, SBK_SHDR_HEAD, SBK_TYPE, SBK_TYPE_ID, {
            "version": "%X" % dst.version, "events": len(dst.events), "sounds": len(dst.sounds),
            "codecs": {str(k): v for k, v in back.codecs().items()},
            "event_keys": ["%08X" % r[0] for r in sorted(src.key_rows)],
            "categories": dict(cats), "problems": problems}))
    for name, res, raw in stream_banks_of(src_path):
        src = StreamBank(raw)
        problems = []
        dst, notes = convert_stream_bank(src)
        data = dst.write()
        back = StreamBank(data)
        if back.write() != data:
            problems.append("converted stream bank does not rebuild")
        if sorted(map(back.ident, back.entries)) != sorted(map(src.ident, src.entries)):
            problems.append("stream ids changed")
        for e in back.entries:
            sname = back.name(e)
            rel = stream_file(sname)
            ds1 = DS1_STREAMS / rel
            clash = [str(d / rel) for d in DS2_STREAM_DIRS if (d / rel).exists()]
            manifest["streams"].append({
                "id": "-".join("%08X" % w for w in back.ident(e)), "name": sname, "ds1_file": str(ds1),
                "ds2_file": "audiostreams/" + rel, "exists": ds1.exists(),
                "codec": snu_codec(ds1) if ds1.exists() else None, "ds2_name_clash": clash})
            if not ds1.exists():
                problems.append("stream file missing: %s" % ds1)
        manifest["resources"].append(bank_entry(res, name, data, out_dir, SMB_SHDR_HEAD, "SMB", SMB_TYPE_ID, {
            "version": "%X" % back.version, "entries": len(back.entries), "notes": notes, "problems": problems}))
    if entities:
        manifest["references"] = check_references(entities, [src_path] + list(also))
    (out_dir / "manifest.json").write_bytes((json.dumps(manifest, indent=1) + "\n").encode())
    return manifest


def print_manifest(m):
    for r in m["resources"]:
        print("  %-28s %-4s %8d bytes %s" % (r["file"], r["type"], r["size"],
              "OK" if not r["problems"] else r["problems"]))
    if m["streams"]:
        print("  streams %d, codecs %s, missing %d, DS2 name clashes %d" % (
            len(m["streams"]), dict(collections.Counter(s["codec"] for s in m["streams"])),
            sum(not s["exists"] for s in m["streams"]), sum(bool(s["ds2_name_clash"]) for s in m["streams"])))
    for r in m.get("references", {}).get("summary", []):
        print("  refs", r)


def cmd_convert(a):
    m = convert_zone(a.input, a.out, a.entities, a.also or [])
    print_manifest(m)
    return 1 if any(r["problems"] for r in m["resources"]) else 0


def cmd_convert_all(a):
    """Every retail zone of a DS1 chapter folder (le_* are custom levels and skipped)."""
    folder = Path(a.chapter)
    chapter_archives = sorted(folder.parent.glob(folder.name + "*.str"))
    global_assets = DS1_GAME / "global_assets" / "global_assets.str"
    ent_dir = Path(a.entities_dir) if a.entities_dir else None
    summary, bad = {}, 0
    # le_* are custom levels, *_H_M_S_D_M_YYYY are dated copies of mini globals, neither is retail
    zones = [p for p in sorted(folder.rglob("*.str")) if not p.name.lower().startswith("le_")
             and not re.search(r"_\d+_\d+_\d+_\d+_\d+_\d{4}$", p.stem)]
    zones += chapter_archives
    for z in zones:
        ents = None
        if ent_dir:
            hits = sorted(ent_dir.glob(z.stem + "__*.json"))
            ents = hits[0] if hits else None
        out = Path(a.out) / z.stem
        m = convert_zone(z, out, ents, chapter_archives + [global_assets])
        if not m["resources"]:
            (out / "manifest.json").unlink()
            if not any(out.iterdir()):
                out.rmdir()
            continue
        print(z.stem)
        print_manifest(m)
        bad += any(r["problems"] for r in m["resources"])
        summary[z.stem] = {"resources": [(r["type"], r["file"], r["size"], len(r["problems"]))
                                         for r in m["resources"]],
                           "streams": len(m["streams"]),
                           "references": m.get("references", {}).get("summary", [])}
    (Path(a.out) / "summary.json").write_bytes((json.dumps(summary, indent=1) + "\n").encode())
    print("zones with audio", len(summary), "with problems", bad)
    return 1 if bad else 0


# ---------------------------------------------------------------- install into a built chapter

# Retail zone stream order (ch01_hos, DS1 workshop_z01): SMB, SBK, then the packer's TYPE_ORDER.
STREAM_RANK = {"SMB": -1, "SBK": 0, "tg4h": 1, "tg4d": 1, "Material": 2, "Mesh": 3, "MeshVolatile": 3, "HKX": 4,
               "VFX": 5, "RCB": 6, "LightTOC": 7, "NAV": 8, "BNK": 9, "MetaModel": 10, "SimGroup": 11}
GAME_DIRS = (DS1_GAME, WORK.parent)


def refuse_game_dir(path):
    p = str(Path(path).resolve()).lower()
    for g in GAME_DIRS:
        if p.startswith(str(Path(g).resolve()).lower()):
            raise SystemExit("refusing to write into a game folder: %s" % path)


def _zone_with_audio(zs, zone_path, audio_dir):
    """New bytes of one zone stream with the audio rows of audio_dir inserted in retail order."""
    original = zone_path.read_bytes()
    _, items = zs.read_assets(zone_path)
    seq = [(bytes(it["shdr"]), it["payload"], it["meta"]["type"]) for it in items]
    if _build_stream(zs, seq) != original:
        raise SystemExit("unchanged rewrite of %s differs; layout rules changed" % zone_path)
    if any(t in ("SBK", "SMB") for _, _, t in seq):
        raise SystemExit("%s already holds audio rows" % zone_path)
    old_content = sum(len(p) for _, p, _ in seq)
    man = json.loads((audio_dir / "manifest.json").read_text(encoding="utf8"))
    added = []
    for r in sorted(man["resources"], key=lambda r: STREAM_RANK[r["type"]]):
        if r["problems"]:
            raise SystemExit("%s has conversion problems: %s" % (r["file"], r["problems"]))
        payload = (audio_dir / r["file"]).read_bytes()
        res = {"type": r["type"], "name": r["name"], "path": r["path"], "resource_id": r["resource_id"],
               "guid_w": r["guid_w"], "size": len(payload)}
        shdr = zs.shdr_body(res)
        words = list(struct.unpack_from("<8I", shdr, 4))
        if ["%08x" % w for w in words] != r["shdr_words"]:
            raise SystemExit("packer SHDR %s differs from the manifest %s" % (words, r["shdr_words"]))
        rank = STREAM_RANK[r["type"]]
        at = next((i for i, x in enumerate(seq) if STREAM_RANK.get(x[2], 99) > rank), len(seq))
        seq.insert(at, (shdr, payload, r["type"]))
        added.append({"type": r["type"], "name": r["name"], "index": at, "bytes": len(payload),
                      "shdr": ["%08X" % w for w in words]})
    data = _build_stream(zs, seq)
    zs.validate_layout(data)
    return {"original": original, "data": data, "seq": seq, "old_content": old_content,
            "new_content": sum(len(p) for _, p, _ in seq), "added": added, "manifest": man}


def _build_stream(zs, seq):
    w = zs.Writer()
    for shdr, payload, _ in seq:
        w.chunk(shdr)
        if payload:
            w.sdat(zs.pad4(payload))
    return w.finish()


def cmd_stream(a):
    """Copy a built chapter, add audio rows (SMB, SBK) to zone streams in retail order, fix only those zones' TOC
    content sizes, and stage stream files.  Uses the packer's Writer, shdr_body, Toc and verify;
    ds2_build_zone_stream.py itself is not changed."""
    import shutil
    import ds2_build_zone_stream as zs
    src, dst = Path(a.src), Path(a.dst)
    streams_out = Path(a.streams_out) if a.streams_out else dst.parent / "audiostreams"
    refuse_game_dir(dst)
    refuse_game_dir(streams_out)
    if dst.resolve() == src.resolve():
        raise SystemExit("dst must differ from src")
    toc = zs.Toc.read((src / a.toc).read_bytes())
    before = {e["name"]: e["size"] for e in toc.entries}
    by_stem = {e["name"].lower().split("\\")[-1]: e for e in toc.entries}

    # (zone stream relative to src, audio folder)
    jobs, open_items = [], []
    if a.all_zones:
        audio_root = Path(a.audio)
        zone_dir = (src / a.toc).with_suffix("")
        streams = {p.stem.lower(): p for p in zone_dir.glob("*.str")}
        for d in sorted(p for p in audio_root.iterdir() if (p / "manifest.json").exists()):
            z = streams.get(d.name.lower())
            if z is None:
                if re.search(r"_z\d+$", d.name):
                    kind = "zone not in this build"
                elif d.name.lower().endswith("_se"):
                    kind = "scene archive not in this build"
                elif d.name.lower().startswith("global_"):
                    kind = "DS1 mini global"
                else:
                    kind = "chapter bank, belongs into the root stream"
                open_items.append({"audio": d.name, "reason": "no zone stream (%s)" % kind,
                                   "resources": [r["file"] for r in json.loads(
                                       (d / "manifest.json").read_text(encoding="utf8"))["resources"]]})
                continue
            jobs.append((z.relative_to(src).as_posix(), d))
    else:
        if not a.zone:
            raise SystemExit("give --zone or --all-zones")
        jobs.append((a.zone, Path(a.audio)))

    results = []
    for zone_rel, audio_dir in jobs:
        stem = Path(zone_rel).stem.lower()
        entry = by_stem.get(stem)
        r = _zone_with_audio(zs, src / zone_rel, audio_dir)
        if entry is None or entry["size"] != r["old_content"]:
            raise SystemExit("TOC entry for %s missing or its size differs from the payload sum" % stem)
        entry["size"] = r["new_content"]
        r.update(zone=zone_rel, toc_name=entry["name"], toc_key=entry["key"])
        results.append(r)
    toc_data = toc.write()

    for f in sorted(src.rglob("*")):
        if f.is_file():
            out = dst / f.relative_to(src)
            out.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(f, out)
    for r in results:
        (dst / r["zone"]).write_bytes(r["data"])
    (dst / a.toc).write_bytes(toc_data)

    # stream files: the added zones' ones, or every converted one with --stage-all
    wanted = {}
    manifests = [r["manifest"] for r in results]
    if a.stage_all:
        manifests = [json.loads(p.read_text(encoding="utf8")) for p in sorted(Path(a.audio).glob("*/manifest.json"))]
    for m in manifests:
        for s in m["streams"]:
            wanted.setdefault(s["name"].lower(), s)
    staged, skipped = [], []
    for s in wanted.values():
        if s["ds2_name_clash"]:
            skipped.append({"name": s["name"], "reason": "DS2 ships this path, identical"})
            continue
        target = streams_out / stream_file(s["name"])
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(s["ds1_file"], target)
        staged.append({"name": s["name"], "file": str(target), "bytes": target.stat().st_size})

    # read everything back
    problems = []
    for r in results:
        _, back = zs.read_assets(dst / r["zone"])
        if [(bytes(it["shdr"]), it["payload"]) for it in back] != [(s, p) for s, p, _ in r["seq"]]:
            problems.append("%s does not read back as written" % r["zone"])
        for it in back:
            if it["meta"]["type"] == "SBK":
                b = Bank(it["payload"])
                if b.version != 0xD1 or b.write() != it["payload"]:
                    problems.append("%s: SBK does not parse back" % r["zone"])
            if it["meta"]["type"] == "SMB":
                sb = StreamBank(it["payload"])
                if sb.version != 0x10 or sb.write() != it["payload"]:
                    problems.append("%s: SMB does not parse back" % r["zone"])
        rep = zs.verify(dst / r["zone"], dst / a.toc, quiet=True)
        problems += ["%s: %s" % (r["zone"], e) for e in rep["errors"]]
        r["types"] = rep.get("types")
    toc_back = zs.Toc.read((dst / a.toc).read_bytes())
    changed = sorted(e["name"] for e in toc_back.entries if before.get(e["name"]) != e["size"])
    if changed != sorted(r["toc_name"] for r in results):
        problems.append("TOC entries changed: %s" % changed)
    touched = {Path(r["zone"]) for r in results} | {Path(a.toc)}
    for f in sorted(src.rglob("*")):
        rel = f.relative_to(src)
        if f.is_file() and rel not in touched and (dst / rel).read_bytes() != f.read_bytes():
            problems.append("copy differs: %s" % rel)
    for s in staged:
        if Path(s["file"]).read_bytes() != (DS1_STREAMS / stream_file(s["name"])).read_bytes():
            problems.append("staged stream differs: %s" % s["name"])

    result = {"src": str(src), "dst": str(dst), "toc": a.toc, "problems": problems,
              "zones": [{"zone": r["zone"], "bytes": [len(r["original"]), len(r["data"])],
                         "content": [r["old_content"], r["new_content"]],
                         "toc": "%s %08X" % (r["toc_name"], r["toc_key"]), "added": r["added"],
                         "types": r["types"]} for r in results],
              "open": open_items, "streams_staged": staged, "streams_skipped": skipped}
    tag = "all" if a.all_zones else Path(a.zone).stem.lower()
    report = dst.parent / ("audio_stream_report_%s.json" % tag)
    report.write_bytes((json.dumps(result, indent=1) + "\n").encode())
    for z in result["zones"]:
        print("%-40s +%s content %d -> %d" % (z["zone"], "+".join(x["type"] for x in z["added"]),
                                            z["content"][0], z["content"][1]))
    for o in open_items:
        print("open: %-28s %s %s" % (o["audio"], o["reason"], o["resources"]))
    print("zones %d, streams staged %d, skipped %d -> %s" % (len(results), len(staged), len(skipped), streams_out))
    print("problems", problems or "none")
    print("report", report)
    return 1 if problems else 0


# ---------------------------------------------------------------- level mix

# A DS2 level starts with the submix snapshots group_state and channel_state on "LoadScreen" (LoadMixPatch
# PT_SUBMIX in global_assets). Retail chapters leave it from Lua: the chapter logic file applies MainCheckpoint
# (aud_utils StartupLogicFile), the location manager then SetMainMix (dsp/group/channel "Main"); MP maps call
# SetMainMix on iMsgPlayerSpawned. A level without those scripts stays on LoadScreen and only UI sounds play.
# These records do the same with retail SetAudioMix entities (HandleEvents -> MixerManager::ApplySnapshot).
SET_AUDIO_MIX_TYPE = (0x48AF91A8, 1)
TRIGGER_AUTO_TYPE = (0xACBDFE47, 1)
CMD_MIX_TARGET_NAME, CMD_MIX_INTERFACE, CMD_MIX_STATE = 0x5D3DF619, 0x8BEB2B78, 0x65BD1950
CMD_AUTO_TARGET, CMD_AUTO_DELAY = 0x7A14F6EE, 0x423EBF86
MIX_TAG, MIX_KIND, MIX_IMAGE_SALT = 0x4453314C, 0xA0, 0x4D495831
MIX_STEPS = [
    ("aud_ds1_mix_checkpoint", 0.0, [("dsp_state", "MainCheckpoint"), ("group_state", "MainCheckpoint"),
                                      ("channel_state", "MainCheckpoint"), ("dynamics_state", "Main")]),
    ("aud_ds1_mix_main", 2.0, [("dsp_state", "Main"), ("group_state", "Main"), ("channel_state", "Main")]),
]
WORK_E = Path("E:/DS1_Work/ds1_to_ds2")
LEVEL_OUT = WORK_E / "level/out/ds1_ch01"
MIX_OUT = WORK_E / "audio/out_next/ds1_ch01"


def mix_records(zs, existing_guids, image_taken, retail_guids):
    """TriggerAuto and SetAudioMix records for MIX_STEPS in the decoded record shape of the packer."""
    out = []

    def new_guid():
        g = zs.record_guid(MIX_TAG, len(out), MIX_KIND)
        if g.upper() in existing_guids or g.upper() in retail_guids:
            raise SystemExit("mix record GUID %s is taken" % g)
        iid = zs.stream_hash(zs.guid_words(g) + [MIX_IMAGE_SALT])
        while iid in image_taken:
            iid = (iid * 33 + 1) & 0xFFFFFFFF
        image_taken.add(iid)
        return g, iid

    for message, delay, states in MIX_STEPS:
        g, iid = new_guid()
        fields = [(CMD_AUTO_TARGET, 17, message, None)]
        if delay:
            fields.append((CMD_AUTO_DELAY, 0, struct.unpack("<I", struct.pack("<f", delay))[0], None))
        out.append({"guid": g, "image_id": iid, "type": TRIGGER_AUTO_TYPE, "fields": fields, "spawn_flags": 1,
                    "matrix": None, "components": []})
        for interface, state in states:
            g, iid = new_guid()
            out.append({"guid": g, "image_id": iid, "type": SET_AUDIO_MIX_TYPE, "spawn_flags": 1, "matrix": None,
                        "components": [], "fields": [(CMD_MIX_TARGET_NAME, 17, message, None),
                                                     (CMD_MIX_INTERFACE, 16, interface, None),
                                                     (CMD_MIX_STATE, 16, state, None)]})
    return out


def retail_mix_shapes(zs):
    """Type words, field kinds and spawn flags of the retail records the mix records copy."""
    want = {SET_AUDIO_MIX_TYPE[0], TRIGGER_AUTO_TYPE[0]}
    found = {}
    for path in (WORK / "ds2dat10/global_assets/global_assets.str", WORK / "ds2dat0/ch01_hos/ch01_hos.str"):
        _, items = zs.read_assets(path)
        for it in items:
            if it["meta"]["type"] != "SimGroup":
                continue
            recs, _ = zs.decode_group(it["payload"])
            for r in recs:
                if r["type"][0] in want and r["type"][0] not in found:
                    found[r["type"][0]] = (tuple(r["type"]), {f[0]: f[1] for f in r["fields"]}, r["spawn_flags"])
    return found


def mix_view(g):
    """Records of a ds2_simgroup_write group as comparable tuples (fields resolved through the images)."""
    imgs = {im["image_id"]: im for im in g["images"]}

    def fields(iid):
        out = []
        for j in imgs[iid]["rows"]:
            r = g["rows"][j]
            v = r["value"]
            if r["flags"] == 12 and v is not None:
                v = zs_guid(v)
            out.append((r["field_id"], r["flags"], v))
        return tuple(out)

    return [(r["guid"], r["image_id"], tuple(g["types"][imgs[r["image_id"]]["type"]]), fields(r["image_id"]),
             r["spawn_flags"], r.get("matrix_raw"),
             tuple((c, tuple(g["types"][imgs[c]["type"]]), fields(c)) for c in r["components"])) for r in g["records"]]


def zs_guid(blob):
    return "-".join("%08X" % w for w in struct.unpack("<4I", blob))


def cmd_mainmix(a):
    """Add the main mix records to a built level root (copy) and fix the root's TOC content size."""
    import hashlib
    import ds2_build_zone_stream as zs
    import ds2_simgroup_write as sw
    root = Path(a.root)
    toc_path = Path(a.toc) if a.toc else root.with_suffix(".toc")
    out = Path(a.out)
    refuse_game_dir(out)
    if out.resolve() == root.parent.resolve():
        raise SystemExit("out must differ from the root's folder")
    original = root.read_bytes()
    _, items = zs.read_assets(root)
    if len(items) != 1 or items[0]["meta"]["type"] != "SimGroup":
        raise SystemExit("%s should hold exactly one SimGroup" % root)
    meta, payload = items[0]["meta"], items[0]["payload"]
    # full field kind reader/writer (vectors, angles, matrices), so logic records of other writers survive
    g = sw.read_group(payload)
    if sw.write_group(g) != payload:
        # roots from the StreamSet packer use its layout; it must still rebuild there (content is compared below)
        try:
            exact = zs.build_group(*reversed(zs.decode_group(payload))) == payload
        except ValueError:
            exact = False
        if not exact:
            raise SystemExit("root SimGroup does not rebuild byte exact; writer rules changed")
    if g.get("p1_tail"):
        raise SystemExit("root SimGroup has unreferenced tail bytes; merging would drop them")
    identity = g["identity"]

    def stream_of(group):
        res = [{"type": "SimGroup", "name": meta["name"], "path": meta["path"], "payload": group, "size": len(group),
                "guid": "00000000-00000000-00000000-00000000"}]
        return zs.write_stream(res)[0]

    if stream_of(payload) != original:
        raise SystemExit("root stream does not rewrite byte exact")
    names = {r["value"] for r in g["rows"] if r["flags"] == 17}
    if any(step[0] in names for step in MIX_STEPS):
        raise SystemExit("root already holds the mix records")

    if a.check_retail:
        # the new records copy retail shapes; stop if the game data says otherwise (reads the DS2 work folder)
        shapes = retail_mix_shapes(zs)
        checks = {SET_AUDIO_MIX_TYPE: {CMD_MIX_TARGET_NAME: 17, CMD_MIX_INTERFACE: 16, CMD_MIX_STATE: 16},
                  TRIGGER_AUTO_TYPE: {CMD_AUTO_TARGET: 17}}
        for t, kinds in checks.items():
            got = shapes.get(t[0])
            if not got or got[0] != t or any(got[1].get(k) != v for k, v in kinds.items()) or got[2] != 1:
                raise SystemExit("retail record shape of %08X differs: %s" % (t[0], got))

    retail = set()
    for line in (HERE.parent / "analysis/catalog/entities.jsonl").open(encoding="utf-8"):
        retail.add(json.loads(line)["guid"].upper())
    existing = {r["guid"].upper() for r in g["records"]}
    image_taken = zs.retail_image_ids() | {im["image_id"] for im in g["images"]}
    added = mix_records(zs, existing, image_taken, retail)
    specs = [{"guid": r["guid"], "image_id": r["image_id"], "type": r["type"], "matrix": None, "spawn_flags": 1,
              "components": [], "fields": [{"field_id": f[0], "flags": f[1], "value": f[2], "enum": None}
                                           for f in r["fields"]]} for r in added]
    group = sw.merge_groups(g, sw.read_group(sw.build_logic_group(identity, specs, None)))
    records = g["records"]
    want = mix_view(g) + [(r["guid"], r["image_id"], tuple(r["type"]),
                           tuple((f[0], f[1], f[2]) for f in r["fields"]), 1, None, ()) for r in added]
    if sw.read_group(group)["identity"] != identity or mix_view(sw.read_group(group)) != want:
        raise SystemExit("new root SimGroup does not read back")
    data = stream_of(group)
    zs.validate_layout(data)

    toc_data = toc_path.read_bytes()
    toc = zs.Toc.read(toc_data)
    if toc.write() != toc_data:
        raise SystemExit("TOC does not rewrite byte exact")
    entry = [e for e in toc.entries if e["key"] == identity]
    if len(entry) != 1 or entry[0]["size"] != len(payload):
        raise SystemExit("TOC has no root descriptor of identity %08X and size %d" % (identity, len(payload)))
    entry[0]["size"] = len(group)
    new_toc = toc.write()
    if zs.Toc.read(new_toc).write() != new_toc or len(new_toc) != len(toc_data):
        raise SystemExit("new TOC does not rewrite byte exact")
    changed = [i for i in range(len(new_toc)) if new_toc[i] != toc_data[i]]

    out.mkdir(parents=True, exist_ok=True)
    root_out, toc_out = out / root.name, out / toc_path.name
    root_out.write_bytes(data)
    toc_out.write_bytes(new_toc)
    problems = ["root: %s" % e for e in zs.verify(root_out, toc_out, quiet=True)["errors"]]
    zones = []
    zone_dir = root.parent / root.stem
    if not a.skip_zones and zone_dir.is_dir():
        for zone in sorted(zone_dir.glob("*.str")):
            rep = zs.verify(zone, toc_out, quiet=True)
            problems += ["%s: %s" % (zone.name, e) for e in rep["errors"]]
            zones.append(zone.name)
    report = {
        "root_in": str(root), "toc_in": str(toc_path), "root_out": str(root_out), "toc_out": str(toc_out),
        "identity": "%08X" % identity, "records_before": len(records), "records_added": len(added),
        "content_size": [len(payload), len(group)], "root_bytes": [len(original), len(data)],
        "toc_bytes_changed": changed,
        "added": [{"guid": r["guid"], "image_id": "%08X" % r["image_id"],
                   "class": "TriggerAuto" if r["type"] == TRIGGER_AUTO_TYPE else "SetAudioMix",
                   "fields": [("%08X" % f[0], f[1], f[2]) for f in r["fields"]]} for r in added],
        "zones_verified": zones, "problems": problems,
        "sha256": {root_out.name: hashlib.sha256(data).hexdigest(), toc_out.name: hashlib.sha256(new_toc).hexdigest()},
    }
    (out / "mainmix_report.json").write_bytes(json.dumps(report, indent=1).encode())
    print("root %08X: %d records + %d mix records, content %d -> %d, TOC bytes changed %s, zones verified %d, problems %d"
          % (identity, len(records), len(added), len(payload), len(group), changed, len(zones), len(problems)))
    for p in problems:
        print("  PROBLEM", p)
    return 1 if problems else 0


def cmd_asset_maps(a):
    """Per zone {DS1 id word: {guid, name}} maps for ds2_simgroup_write.py --asset-map. Audio keeps the DS1 ids, so
    every PlaySound/PlayAudioStream id that resolved to a converted bank of the zone maps to itself."""
    src, out = Path(a.audio), Path(a.out)
    refuse_game_dir(out)
    out.mkdir(parents=True, exist_ok=True)
    summary = {}
    for man_path in sorted(src.glob("*/manifest.json")):
        zone = man_path.parent.name
        rows = json.loads(man_path.read_text(encoding="utf8")).get("references", {}).get("rows", [])
        amap, unresolved = {}, []
        for r in rows:
            words = r["value"].split("-")
            if len(words) != 4 or len(set(words)) != 1:
                unresolved.append(r["value"])
                continue
            if not r.get("bank"):
                unresolved.append(r["value"])
                continue
            amap[words[0].upper()] = {"guid": r["value"].upper(), "name": "%s %s" % (r["bank"], r["cmd"])}
        if not rows:
            continue
        (out / ("%s_audio_asset_map.json" % zone)).write_bytes(json.dumps(amap, indent=1).encode())
        summary[zone] = {"rows": len(rows), "ids": len(amap), "unresolved": sorted(set(unresolved))}
    (out / "audio_asset_maps.json").write_bytes(json.dumps(summary, indent=1).encode())
    for zone, s in summary.items():
        print("%-34s rows %3d ids %3d unresolved %d" % (zone, s["rows"], s["ids"], len(s["unresolved"])))
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("survey")
    s.add_argument("inputs", nargs="*")
    s.add_argument("--list", help="file with one archive path per line (relative to --root, default DS2 work)")
    s.add_argument("--root")
    s.add_argument("--fields", action="store_true")
    s.add_argument("-v", "--verbose", action="store_true")
    s.set_defaults(func=cmd_survey)
    s = sub.add_parser("smb-survey")
    s.add_argument("inputs", nargs="*")
    s.add_argument("--list")
    s.add_argument("--root")
    s.set_defaults(func=cmd_smb_survey)
    s = sub.add_parser("dump")
    s.add_argument("input")
    s.set_defaults(func=cmd_dump)
    s = sub.add_parser("keys")
    s.add_argument("--limit", type=int, default=6)
    s.add_argument("-v", "--verbose", action="store_true")
    s.set_defaults(func=cmd_keys)
    s = sub.add_parser("convert")
    s.add_argument("input")
    s.add_argument("out")
    s.add_argument("--entities", help="translated zone JSON (entities/out) to check audio guids against banks")
    s.add_argument("--also", nargs="*", help="more DS1 archives whose banks answer guids (chapter, global)")
    s.set_defaults(func=cmd_convert)
    s = sub.add_parser("convert-all")
    s.add_argument("chapter", help="DS1 chapter zone folder, e.g. .../ch01_flt/ch01_flt")
    s.add_argument("out")
    s.add_argument("--entities-dir", help="entities/out folder with <zone>__*.json")
    s.set_defaults(func=cmd_convert_all)
    s = sub.add_parser("stream", help="add a zone's audio rows to a built chapter (copy) and stage its streams")
    s.add_argument("src", help="built randomizer folder to copy")
    s.add_argument("dst", help="new randomizer folder")
    s.add_argument("--zone", help="zone stream relative to src, e.g. ds1_ch01/workshop_z01.str")
    s.add_argument("--toc", required=True, help="chapter TOC relative to src, e.g. ds1_ch01.toc")
    s.add_argument("--audio", required=True,
                   help="convert output of the zone, or with --all-zones the convert-all output folder")
    s.add_argument("--all-zones", action="store_true",
                   help="every zone stream next to the TOC that has an audio manifest of the same name")
    s.add_argument("--stage-all", action="store_true", help="stage every converted stream file, not only the added zones'")
    s.add_argument("--streams-out", help="staging folder for stream files (default DST/../audiostreams)")
    s.set_defaults(func=cmd_stream)
    s = sub.add_parser("mainmix", help="add the main mix records to a built level root (copy) and fix its TOC size")
    s.add_argument("--root", default=str(LEVEL_OUT / "ds1_ch01.str"), help="built level root stream")
    s.add_argument("--toc", help="level TOC (default next to the root)")
    s.add_argument("--out", default=str(MIX_OUT), help="folder for the new root and TOC")
    s.add_argument("--skip-zones", action="store_true", help="do not verify the zone streams against the new TOC")
    s.add_argument("--check-retail", action="store_true",
                   help="check the copied record shapes against retail global_assets and ch01_hos (DS2 work folder)")
    s.set_defaults(func=cmd_mainmix)
    s = sub.add_parser("asset-maps", help="DS1 audio id maps per zone for ds2_simgroup_write.py --asset-map")
    s.add_argument("--audio", default=str(WORK_E / "audio/out"), help="convert-all output folder")
    s.add_argument("--out", default=str(WORK_E / "audio/out_next/asset_maps"))
    s.set_defaults(func=cmd_asset_maps)
    a = p.parse_args()
    return a.func(a) or 0


if __name__ == "__main__":
    sys.exit(main())
