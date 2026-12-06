#!/usr/bin/env python3
"""Translate Dead Space (2008) SimGroup entities into Dead Space 2 style entity lists.

DS1 v1 SimGroups store each entity as one record per class level (TriggerBox,
TriggerFilter, TriggerBase, ...), properties by index.  DS1 reads them in
Class::HandleAttributes(index, value).  DS2 keeps the same RenderWare Studio
command lists per class level but stores the fields by CMD name hash
(sdbm of the lower case name).  The DS2 declaration order comes from the
unpacked PC exe: every class registers a ClassDesc whose init function builds
the Attributes object, one decl call per CMD (name, packet offset, default,
enum desc), base levels first.

  tables     DS2 exe + DS1 kinds TSV + DS2 catalog -> per class index tables
  translate  DS1 zone archives (.str, folder or .simgroup.bin) -> JSON entity lists
  coverage   summary over translated JSON files

  python -I tools/ds1_to_ds2_entities.py tables --out E:/DS1_Work/ds1_to_ds2/entities/tables
  python -I tools/ds1_to_ds2_entities.py translate ZONE.str ... --tables DIR --out DIR
  python -I tools/ds1_to_ds2_entities.py coverage DIR/*.json -o coverage.json

Never writes into a game folder.
"""

from __future__ import annotations

import argparse
import collections
import json
import re
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DS1_TOOLS = REPO / "tools"
DS2_EXE = Path(r"D:/SteamLibrary/steamapps/common/Dead Space 2/deadspace2 Severed1 .exe")
DS1_KINDS = REPO / "analysis" / "DS1_RecordPropertyKinds.tsv"
DS1_EXE = REPO / "analysis" / "DeadSpace1_LiveDump.exe"
DS1_DECODERS = Path(r"E:/DS_Research/ds1_pdb/final3_decoders.txt")
# DS1 helpers called from HandleAttributes cases (seen in ScriptedSequence 0x5AF030 and TriggerBase 0x765C60)
DS1_LISTEN = 0x426DF0      # links a listened message name to the entity
DS1_MSGID = 0x6D8380       # message id lookup: sent names, also names polled in HandleEvents (no direction)
DS1_HASH = 0x6C2040        # hashes a name (sent messages, animation and bone names)
CATALOG_FIELDS = REPO / "DeadSpace2Randomizer" / "analysis" / "catalog" / "entities.jsonl"
GAME_DIRS = [Path(r"W:/SteamLibrary/steamapps/common/Dead Space"),
             Path(r"D:/SteamLibrary/steamapps/common/Dead Space 2")]

# DS2 attribute decl functions (deadspace2 Severed1 .exe) -> value type.
# Types checked against the catalog field flags of the CMDs each decl declares.
CLASSDESC_CTOR = 0x7CD020
PLACEMENT_HASH = "B390B11A"  # DS1 record holding the world matrix (property 1), see ds1_level_scene.py
ENUM_ADD = 0x7CB980
DECL_TYPES = {
    0x7CBE00: "message",   # flags 17
    0x7CD690: "guid",      # flags 12
    0x7CCC80: "guid",      # flags 12 (a few enums)
    0x7CD6F0: "guid",      # flags 12/11
    0x7CD870: "enum",      # flags 1 (string names), 5
    0x7CD310: "enum8",     # flags 5
    0x7CD130: "float",     # flags 0
    0x7CD190: "number",    # flags 1/0, enum or float depending on class
    0x7CD1F0: "int",       # flags 2/16
    0x7CD250: "int",
    0x7CD0D0: "bool",      # flags 7
    0x7CD4A0: "string",    # flags 10
    0x7CD430: "hstring",   # flags 16
    0x7CD630: "variant",   # flags 12/11/17
    0x7CD7B0: "vector",    # flags 14
    0x7CD810: "vector",    # flags 13
    0x7CD3D0: "matrix",    # flags 15
    0x7CD500: "color",     # flags 8
}
# catalog field flags -> value type, used where the decl alone is ambiguous
FLAG_TYPES = {17: "message", 12: "guid", 11: "guid", 0: "float", 2: "int", 1: "enum", 5: "enum8", 7: "bool",
              10: "string", 16: "hstring", 14: "vector", 13: "vector", 15: "matrix", 8: "color"}

# Index fixes where the type sequence alone cannot place a DS1 property.  Evidence is the DS1 ch01 data
# (message and animation names) against the DS2 CMD names; None drops a DP pairing.
OVERRIDES = {
    "StandardDoor": {
        "evidence": "ch01 values: 42 enable_*_controls, 44 *_start_close, 45/46 *_start_close_front/back, "
                    "47 disable_*_controls, 48 mm_elevator_*_call_*, 49-52 door_open/door_open_idle/door_close/"
                    "door_close_idle, 53-56 locked/unlocked prompt/ambient VFX, 65/67 script_state_01/_end. "
                    "DS2 added CloseREALLYStart*, DoorKeyItem, DoorClosingVFX and moved the scripting messages.",
        20: None, 21: None, 22: None,
        23: ("CMD_SetFrontBone", "medium"),
        42: ("CMD_OpenFinishFront", "low"), 43: ("CMD_OpenFinishBack", "low"),
        44: ("CMD_CloseStartMessage", "medium"),
        45: ("CMD_CloseStartFrontMessage", "medium"), 46: ("CMD_CloseStartBackMessage", "medium"),
        47: ("CMD_CloseFinishMessage", "low"), 48: ("CMD_ActivateElevatorMessage", "medium"),
        49: ("CMD_SetOpeningAnimationString", "high"), 50: ("CMD_SetOpenIdleAnimationString", "high"),
        51: ("CMD_SetClosingAnimationString", "high"), 52: ("CMD_SetClosedIdleAnimationString", "high"),
        53: ("CMD_DoorLockedNearVFX", "high"), 54: ("CMD_DoorLockedFarVFX", "high"),
        55: ("CMD_DoorUnlockedNearVFX", "high"), 56: ("CMD_DoorUnlockedFarVFX", "high"),
        57: ("CMD_DoorOneWayLockedNearVFX", "medium"), 58: ("CMD_DoorOneWayLockedFarVFX", "medium"),
        59: ("CMD_DoorOneWayUnlockedNearVFX", "medium"), 60: ("CMD_DoorOneWayUnlockedFarVFX", "medium"),
        61: ("CMD_DoorAccessGrantedVFX", "low"), 62: ("CMD_DoorAccessDeniedVFX", "low"),
        63: ("CMD_DoorLoadingVFX", "low"), 64: ("CMD_DoorMovingVFX", "low"),
        65: ("CMD_StartUsingScriptingVFX", "medium"), 66: ("CMD_StartUsingScriptingVFX2", "low"),
        67: ("CMD_StopUsingScriptingVFX", "medium"),
        68: ("CMD_DoorScriptingVFX", "medium"), 69: ("CMD_DoorScriptingFarVFX", "medium"),
        70: ("CMD_DoorScriptingVFX2", "medium"), 71: ("CMD_DoorScriptingFarVFX2", "medium"),
        72: None,
    },
    "StreamSet": {**{
        "evidence": "DS1 has 18 stream slots (2-19) and 18 flag slots (23-40); 20-22 are the three included "
                    "stream set GUIDs between them, as in the DS2 declaration.",
        20: ("CMD_IncludedStreamSet", "medium"), 21: ("CMD_PostIncludedStreamSet", "medium"),
        22: ("CMD_PostIncludedStreamSet2", "medium")},
        **{i: ("CMD_Set%d" % (i - 1), "high") for i in range(2, 20)},
        **{i: ("CMD_SetFlags%d" % (i - 22), "high") for i in range(23, 41)}},
    "DamageableProp": {
        "evidence": "ch01 values: 7/9/11 hold 75/50/25 on all 150 props (damage thresholds), each after a string; "
                    "DS2 declares DamageMsgN before DamageMsgNVal.",
        1: None, 2: None, 3: None, 4: None,
        5: ("CMD_SetHitReactAnim", "low"),
        6: ("CMD_SetDamageMsg1", "medium"), 7: ("CMD_SetDamageMsg1Val", "medium"),
        8: ("CMD_SetDamageMsg2", "medium"), 9: ("CMD_SetDamageMsg2Val", "medium"),
        10: ("CMD_SetDamageMsg3", "medium"), 11: ("CMD_SetDamageMsg3Val", "medium"),
        12: ("CMD_SetDamageMsg4", "low"), 13: ("CMD_SetDamageMsg4Val", "low"),
        14: ("CMD_SetOnDeletedMsg", "low"),
    },
    "ScriptedSequence": {
        "evidence": "ch01 values: 0 ss_*/mm_* listened names, 2 next sequence names, 3 death_* (listened), "
                    "11 *_run/*_walk, 12 *_stationary_turn, 13 idle/taunt/action clips, 14 count 1..6. "
                    "DS2 added Item and PullToPos animation strings; which of OnInterrupt/OnActionStart is new "
                    "is open.",
        10: ("CMD_SetIdleAnimationString", "low"), 11: ("CMD_SetRunAnimationString", "medium"),
        12: ("CMD_SetWaitAnimationString", "low"), 13: ("CMD_SetActionAnimationString", "medium"),
        14: ("CMD_SetActionCount", "medium"),
    },
    "EquipCommand": {**{
        "evidence": "DS1 keeps the ten item slots together (4-13) and then the ten quantities (14-23, values 1/2, "
                    "slot use falls off like the item slots); DS2 interleaves TargetItemN/QuantityN.",
        2: ("CMD_SetAutoRun", "low"), 24: ("CMD_UseExisting", "low"), 25: ("CMD_DisplayMessage", "medium")},
        **{i: ("CMD_SetTargetItem%d" % (i - 3), "high") for i in range(4, 14)},
        **{i: ("CMD_SetQuantity%d" % (i - 13), "high") for i in range(14, 24)}},
    "ObjectiveEntry": {**{
        "evidence": "ch01 values: 3 header and 4-6 body text ids of the DS1 text table (same hash as DS2 text "
                    "fields, e.g. 30406761 in both), 8 priority 1/2/3/6, 9 count 1, "
                    "15 the priority as float, 21 *_received, 22 *_active, 23 *_inactive, 25 *_complete, "
                    "26 *_received_silent (all listened), 130-132 iMsgObjectiveComplete/iMsgSubObjectiveComplete/"
                    "iMsgNewObjective; between them 20 subobjective blocks of 5 (message, position vector, "
                    "parent GUID, message, message). DS1 has no BroadcastNewObjective, RIG or RAS fields.",
        3: ("CMD_SetHeaderText", "medium"), 4: ("CMD_SetActiveText", "medium"),
        5: ("CMD_SetInactiveText", "medium"), 6: ("CMD_SetCompletedText", "medium"),
        7: ("CMD_SetInvalidText", "low"),
        8: ("CMD_SetObjectivePriority", "high"), 9: ("CMD_SetSubobjectiveCount", "high"),
        10: ("CMD_SetActiveColor", "high"), 11: ("CMD_SetInactiveColor", "high"),
        12: ("CMD_SetInvalidColor", "high"), 13: ("CMD_SetCompletedColor", "high"),
        14: ("CMD_SetPersistent", "high"), 15: ("CMD_SetActualObjectivePriority", "high"),
        16: None, 17: None, 18: None, 19: None, 20: None,
        21: ("MSG_RcvNewObjective", "high"), 22: ("MSG_SetObjectiveActive", "high"),
        23: ("MSG_SetObjectiveInactive", "high"), 24: ("MSG_SetObjectiveInvalid", "medium"),
        25: ("MSG_ForceCompleteObjective", "high"), 26: ("MSG_RcvSilentObjective", "high"),
        27: ("MSG_SilentInvalidMsg", "low"), 28: ("MSG_SilentActiveMsg", "low"), 29: ("MSG_SilentInactiveMsg", "low"),
        130: ("MSG_ObjectiveComplete", "high"), 131: ("MSG_SubObjectiveComplete", "high"),
        132: ("MSG_NewObjective", "high")},
        **{30 + 5 * k: ("MSG_Subobjective%dComplete" % (k + 1), "medium") for k in range(20)},
        **{31 + 5 * k: ("CMD_SetSubobjective%dPosition" % (k + 1), "high") for k in range(20)},
        **{32 + 5 * k: ("CMD_SetParentEntity%d" % (k + 1), "medium") for k in range(20)},
        **{33 + 5 * k: ("MSG_AttachSub%d" % (k + 1), "medium") for k in range(20)},
        **{34 + 5 * k: ("MSG_DetachSub%d" % (k + 1), "medium") for k in range(20)}},
    "AwarenessComponent": {
        "evidence": "Same 20 declarations in both games; 13/14 GroupPlayer/TeamCivilian (DS2 retail tracking group "
                    "texts), 17/18 floats 50.0/0.25 (retail ThreatDecayRate 0.15), 19 the bone name.",
        13: ("CMD_SetTrackingGroup1", "high"), 14: ("CMD_SetTrackingGroup2", "high"),
        15: ("CMD_SetTrackingGroup3", "medium"), 16: ("CMD_SetTrackingGroup4", "medium"),
        17: ("CMD_SetThreatScoreModifier", "medium"), 18: ("CMD_SetThreatDecayRate", "medium"),
        19: ("CMD_SetVisionRayCastBone", "medium"),
    },
    "KeyItem": {
        "evidence": "ch01 values: 1 a model id, 2/3 effect ids; DS2 declares SetModel and the two notify VFX first, "
                    "the teleport fields are DS2 only. 0 (mm_data_board_installed) has no KeyItem field in DS2.",
        0: None, 1: ("CMD_SetModel", "medium"),
        2: ("CMD_InventoryUnhighlightedNotifyVFX", "medium"), 3: ("CMD_InventoryHighlightedNotifyVFX", "medium"),
    },
    "ScriptedEventSequence": {
        "evidence": "ch01 values: 5 *_complete names, 6 m_pelvis (cutscenes/tools/ds1_scene_stream.py FIXES).",
        2: ("CMD_SetPrimeMessage", "derived"),
        5: ("CMD_SetPrimeCompleteMessage", "derived"), 6: ("CMD_SetEmitterBone", "derived"),
    },
}

DEFAULT_FLAGS = {"message": 17, "guid": 12, "enum": 1, "enum8": 5, "float": 0, "number": 0, "int": 2,
                 "bool": 7, "string": 10, "hstring": 16, "variant": 12, "vector": 14, "matrix": 15,
                 "color": 8}


def sdbm(text: str) -> int:
    h = 0
    for c in text.lower().encode("latin-1"):
        h = (c + (h << 6) + (h << 16) - h) & 0xFFFFFFFF
    return h


def refuse_game_folder(path: Path):
    p = Path(path).resolve()
    for g in GAME_DIRS:
        try:
            p.relative_to(g.resolve())
        except ValueError:
            continue
        raise SystemExit("refusing to write into the game folder: %s" % path)


def write_json(path: Path, obj):
    refuse_game_folder(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(json.dumps(obj, indent=1).encode("utf-8"))


# ---------------------------------------------------------------- DS2 exe

class PE:
    def __init__(self, path):
        d = self.d = Path(path).read_bytes()
        pe = struct.unpack_from("<I", d, 0x3C)[0]
        nsec = struct.unpack_from("<H", d, pe + 6)[0]
        opt = struct.unpack_from("<H", d, pe + 20)[0]
        self.base = struct.unpack_from("<I", d, pe + 24 + 28)[0]
        self.secs = []
        for k in range(nsec):
            o = pe + 24 + opt + 40 * k
            vs, va, rs, ra = struct.unpack_from("<IIII", d, o + 8)
            self.secs.append((d[o:o + 8].rstrip(b"\0"), va, vs, ra, rs))

    def f2v(self, off):
        for _, va, _, ra, rs in self.secs:
            if ra <= off < ra + rs:
                return self.base + va + off - ra
        return None

    def v2f(self, v):
        for _, va, _, ra, rs in self.secs:
            if self.base + va <= v < self.base + va + rs:
                return v - self.base - va + ra
        return None

    def cstr(self, v):
        o = self.v2f(v) if isinstance(v, int) else None
        if o is None:
            return None
        e = self.d.find(b"\0", o, o + 256)
        if e <= o:
            return None
        try:
            s = self.d[o:e].decode("ascii")
        except UnicodeDecodeError:
            return None
        return s if s.isprintable() else None


def analyze_ds2_exe(exe: Path, cmd_only=False):
    """{class: {"desc", "init", "levels": [{"func", "attrs": [...]}]}}, {enum desc: {name: value}}."""
    import capstone
    p = PE(exe)
    _, va, _, ra, rs = [s for s in p.secs if s[0] == b".text"][0]
    code = p.d[ra:ra + rs]
    tb = p.base + va
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)

    # MSG_* names are declared through the same message decl and take a DS1 property index too;
    # leaving them out shifted every later field of classes like Switch, Mover and ObjectiveEntry
    cmd = {}
    names = rb"CMD_[A-Za-z0-9_]+\x00" if cmd_only else rb"(?:CMD|MSG)_[A-Za-z0-9_]+\x00"
    for m in re.finditer(names, p.d):
        v = p.f2v(m.start())
        if v:
            cmd[v] = m.group()[:-1].decode()

    def imm(op):
        op = op.strip()
        try:
            return int(op, 16) if op.startswith("0x") else int(op)
        except ValueError:
            return None

    def insns(v, limit=0x6000):
        o = v - tb
        if not 0 <= o < len(code):
            return
        for ins in md.disasm(code[o:o + limit], v):
            yield ins
            if ins.mnemonic == "ret":
                return

    def walk(v, depth, seen):
        out = []
        if v in seen or depth > 5:
            return out
        seen.add(v)
        pushes = []
        for ins in insns(v):
            if ins.mnemonic == "push":
                pushes.append(imm(ins.op_str))
            elif ins.mnemonic == "call":
                t = imm(ins.op_str)
                names = [x for x in pushes if x in cmd]
                if names and t in DECL_TYPES:
                    k = pushes.index(names[0])
                    out.append({"name": cmd[names[0]], "decl": t, "func": v,
                                "packet_offset": pushes[k - 1] if k > 0 else None,
                                "enum_desc": pushes[-1] if DECL_TYPES[t] in ("enum", "enum8", "number") else None})
                elif names:
                    out.append({"name": cmd[names[0]], "decl": t, "func": v, "packet_offset": None,
                                "enum_desc": None})
                elif t is not None and t != CLASSDESC_CTOR and t not in DECL_TYPES:
                    out.extend(walk(t, depth + 1, seen))
                pushes = []
            elif ins.mnemonic == "jmp":
                t = imm(ins.op_str)
                if t is not None and not v <= t < v + 0x6000:
                    out.extend(walk(t, depth + 1, seen))
                    break
        return out

    # ClassDesc(name, kind, size, packet size, align, init) with ecx = the static desc
    classes = {}
    for m in re.finditer(rb"\xe8", code):
        o = m.start()
        if o + 5 > len(code) or tb + o + 5 + struct.unpack_from("<i", code, o + 1)[0] != CLASSDESC_CTOR:
            continue
        seq = None
        for back in range(0x40, 0x10, -1):
            cand = list(md.disasm(code[o - back:o + 5], tb + o - back))
            if not cand or cand[-1].address != tb + o or cand[-1].mnemonic != "call":
                continue
            tail = []
            for i in cand:
                tail.append(i)
                if i.mnemonic in ("ret", "int3", "call") and i is not cand[-1]:
                    tail = []
            if sum(1 for i in tail if i.mnemonic == "push") >= 6:
                seq = tail
                break
        if not seq:
            continue
        pushes = [imm(i.op_str) for i in seq if i.mnemonic == "push"]
        name = p.cstr(pushes[-1])
        if not name or name in classes:
            continue
        ecx = [imm(i.op_str.split(",")[1]) for i in seq if i.mnemonic == "mov" and i.op_str.startswith("ecx")]
        classes[name] = {"desc": ecx[-1] if ecx else None, "init": pushes[-6], "args": pushes[-5:-1]}

    for name, c in classes.items():
        attrs = walk(c["init"], 0, set()) if c["init"] else []
        levels = []
        for a in attrs:
            if not levels or levels[-1]["func"] != a["func"]:
                levels.append({"func": a["func"], "attrs": []})
            levels[-1]["attrs"].append({"name": a["name"], "type": DECL_TYPES.get(a["decl"], "unknown"),
                                        "decl": a["decl"], "packet_offset": a["packet_offset"],
                                        "enum_desc": a["enum_desc"]})
        c["levels"] = levels

    # level function -> declaring class: the classes with that level last and the fewest attributes.
    # Several classes can tie (they add no commands of their own); all of them are kept as aliases.
    owner = {}
    for name, c in classes.items():
        if not c["levels"]:
            continue
        f = c["levels"][-1]["func"]
        total = sum(len(l["attrs"]) for l in c["levels"])
        if f not in owner or total < owner[f][1]:
            owner[f] = ([name], total)
        elif total == owner[f][1]:
            owner[f][0].append(name)
    for c in classes.values():
        for l in c["levels"]:
            names = sorted(owner.get(l["func"], (["?"],))[0], key=lambda n: (len(n), n))
            l["class"] = names[0]
            l["aliases"] = names

    # enum tables: push &tmp; push name; mov ecx, desc; mov [esp+x], value; call EnumDesc::Add
    enums = collections.defaultdict(dict)
    for m in re.finditer(rb"\x68(....)\xb9(....)\xc7\x44\x24.(....)\xe8(....)", code, re.S):
        name_v, desc, value, rel = struct.unpack("<IIiI", m.group(1) + m.group(2) + m.group(3) + m.group(4))
        if tb + m.start() + len(m.group()) + struct.unpack("<i", struct.pack("<I", rel))[0] != ENUM_ADD:
            continue
        s = p.cstr(name_v)
        if s:
            enums[desc][s] = value
    return classes, enums


# ---------------------------------------------------------------- DS1 side

def load_ds1_kinds(path: Path):
    """{class hash: {"name", "props": {index: {"kind", "decoder", "message"}}}}"""
    import csv
    out = {}
    with path.open(newline="", encoding="utf-8") as fh:
        for row in csv.DictReader(fh, delimiter="\t"):
            h = int(row["class_hash"], 16)
            c = out.setdefault(h, {"name": row["class"], "props": {}})
            dec = (row.get("decoder") or "").split(" @")[0].strip()
            c["props"][int(row["property"])] = {"kind": row["kind"], "decoder": dec,
                                                "message": row.get("message") == "yes",
                                                "data": row.get("data", "")}
    return out


def ds1_type(prop):
    """Best DS1 type for one property: the decoder read first, the observed kind second."""
    if prop is None:
        return "unknown"
    dec, kind = prop["decoder"], prop["kind"]
    if dec in ("string", "guid", "float", "vector"):
        return dec
    if dec == "pointer":
        # pointer reads see 16 byte pool items: vectors (shown as guid) or names
        return {"guid": "vector", "string": "string", "float": "float", "int": "int"}.get(kind, "pointer")
    if dec == "value":
        return {"float": "float", "string": "string", "guid": "guid"}.get(kind, "int")
    if dec == "unused":
        return "unused:" + kind if kind else "unused"
    return kind or "unknown"


GROUP = {"message": "S", "string": "S", "hstring": "S", "guid": "G", "int": "N", "enum": "N", "enum8": "N",
         "bool": "N", "number": "NF", "float": "F", "vector": "V", "matrix": "V", "color": "V", "variant": "X"}


def compat(t1: str, t2: str) -> int:
    """Alignment score of a DS1 type against a DS2 decl type."""
    g = GROUP.get(t2, "X")
    if t1.startswith("unused") or t1 in ("unknown", ""):
        t1 = t1.split(":")[1] if ":" in t1 else ""
        if not t1:
            return 0
        return max(0, compat(t1, t2) - 1)
    if g == "X":
        return 1
    if t1 == "string":
        return 3 if g == "S" else -3
    if t1 == "guid":
        return 3 if g == "G" else (1 if g == "V" else -3)
    if t1 == "vector":
        return 3 if g == "V" else -3
    if t1 == "pointer":
        return 2 if g in ("V", "G") else (0 if g == "S" else -2)
    if t1 == "float":
        return 3 if "F" in g else (-1 if g == "N" else -3)
    if t1 == "int":
        return 2 if "N" in g else (-1 if g == "F" else -3)
    if t1 == "number":
        return 2 if "N" in g else (0 if g == "F" else -3)
    return 0


def dir_score(d1, a2):
    """Bonus for a DS1 message direction against a DS2 decl (message direction 2 = listened, 1 = sent)."""
    if not d1:
        return 0
    if a2["type"] != "message":
        return -2 if a2["type"] in ("string", "hstring") else 0
    d2 = {2: "recv", 1: "send"}.get(a2.get("packet_offset"))
    if not d2:
        return 0
    return 2 if d1 == d2 else -5


def pair_score(t1, d1, a2):
    return compat(t1, a2["type"]) + dir_score(d1, a2)


def align(t1, t2, prefer_diag_first=True, gap=-1, d1=None, a2=None):
    """Needleman-Wunsch; returns list of (i or None, j or None)."""
    n, m = len(t1), len(t2)
    if d1 is None:
        d1 = [None] * n
    if a2 is None:
        a2 = [{"type": t} for t in t2]

    def sc(i, j):
        return pair_score(t1[i], d1[i], a2[j])
    S = [[0] * (m + 1) for _ in range(n + 1)]
    for i in range(1, n + 1):
        S[i][0] = i * gap
    for j in range(1, m + 1):
        S[0][j] = j * gap
    for i in range(1, n + 1):
        for j in range(1, m + 1):
            S[i][j] = max(S[i - 1][j - 1] + sc(i - 1, j - 1), S[i - 1][j] + gap, S[i][j - 1] + gap)
    i, j, path = n, m, []
    while i or j:
        diag = i and j and S[i][j] == S[i - 1][j - 1] + sc(i - 1, j - 1)
        up = i and S[i][j] == S[i - 1][j] + gap
        left = j and S[i][j] == S[i][j - 1] + gap
        order = (("d", diag), ("u", up), ("l", left)) if prefer_diag_first else (("u", up), ("l", left), ("d", diag))
        for k, ok in order:
            if ok:
                break
        if k == "d":
            path.append((i - 1, j - 1)); i -= 1; j -= 1
        elif k == "u":
            path.append((i - 1, None)); i -= 1
        else:
            path.append((None, j - 1)); j -= 1
    return path[::-1]


def build_table(h, ds1c, count, level, owner_class, catalog_flags, dirs=None):
    """Index table of one DS1 record class against one DS2 level."""
    n = max([count or 0] + [k + 1 for k in ds1c["props"]]) if ds1c else (count or 0)
    t1 = [ds1_type(ds1c["props"].get(i)) if ds1c else "unknown" for i in range(n)]
    d1 = [(dirs or {}).get((h, i)) for i in range(n)]
    attrs = []
    for a in level["attrs"]:
        fl = catalog_flags.get((owner_class, a["name"]))
        if fl is None and a["type"] in ("variant", "number", "int"):
            fl = catalog_flags.get((None, a["name"]))
        a = dict(a)
        if fl in FLAG_TYPES and a["type"] != "message" and FLAG_TYPES[fl] != a["type"]:
            a["decl_type"] = a["type"]
            a["type"] = FLAG_TYPES[fl]
        attrs.append(a)
    t2 = [a["type"] for a in attrs]
    ident_ok = n <= len(t2) and all(pair_score(a, d, b) >= 0 for a, d, b in zip(t1, d1, attrs))
    strong = sum(1 for a, b in zip(t1, t2) if compat(a, b) >= 2)
    if ident_ok:
        pairs = [(i, i) for i in range(n)]
        stable = set(pairs)
        method = "identity" if n == len(t2) else "identity_prefix"
    else:
        # numbered series grow at the end in DS2, so the primary alignment puts gaps late
        a1 = align(t1, t2, False, d1=d1, a2=attrs)
        a2 = align(t1, t2, True, d1=d1, a2=attrs)
        pairs = [(i, j) for i, j in a1 if i is not None and j is not None]
        stable = set((i, j) for i, j in a2 if i is not None and j is not None) & set(pairs)
        method = "aligned"
    rows = []
    used = set()
    for i, j in pairs:
        a = attrs[j]
        sc = pair_score(t1[i], d1[i], a)
        if sc < 0:
            continue
        if method != "aligned":
            conf = "high" if (strong >= max(1, min(n, 3) // 2) and sc >= 1) or sc >= 2 else "medium"
            if t1[i] in ("unknown", "") or t1[i].startswith("unused"):
                conf = "medium" if method == "identity" else "low"
        else:
            conf = "medium" if (i, j) in stable and sc >= 2 else "low"
        used.add(j)
        flags = catalog_flags.get((owner_class, a["name"])) or catalog_flags.get((None, a["name"]))
        rows.append({"index": i, "ds1_type": t1[i], "ds1_dir": d1[i], "cmd": a["name"], "field_id": "%08X" % sdbm(a["name"]),
                     "ds2_type": a["type"], "ds2_flags": flags if flags is not None else DEFAULT_FLAGS.get(a["type"]),
                     "ds2_dir": {2: "recv", 1: "send"}.get(a["packet_offset"]) if a["type"] == "message" else None,
                     "packet_offset": a["packet_offset"] if a["type"] != "message" else None,
                     "enum_desc": "%08X" % a["enum_desc"] if a.get("enum_desc") else None,
                     "confidence": conf, "score": sc})
    ov = OVERRIDES.get(ds1c["name"] if ds1c else None, {})
    if ov:
        by_name = {a["name"]: (j, a) for j, a in enumerate(attrs)}
        for i, fix in ov.items():
            if not isinstance(i, int):
                continue
            rows = [r for r in rows if r["index"] != i and not (fix and r["cmd"] == fix[0])]
            if fix is None or fix[0] not in by_name:
                continue
            j, a = by_name[fix[0]]
            flags = catalog_flags.get((owner_class, a["name"])) or catalog_flags.get((None, a["name"]))
            rows.append({"index": i, "ds1_type": t1[i] if i < n else "unknown", "ds1_dir": d1[i] if i < n else None,
                         "cmd": a["name"], "field_id": "%08X" % sdbm(a["name"]), "ds2_type": a["type"],
                         "ds2_flags": flags if flags is not None else DEFAULT_FLAGS.get(a["type"]),
                         "ds2_dir": {2: "recv", 1: "send"}.get(a["packet_offset"]) if a["type"] == "message" else None,
                         "packet_offset": a["packet_offset"] if a["type"] != "message" else None,
                         "enum_desc": "%08X" % a["enum_desc"] if a.get("enum_desc") else None,
                         "confidence": fix[1], "score": None, "override": True})
        rows.sort(key=lambda r: r["index"])
        used = {next(j for j, a in enumerate(attrs) if a["name"] == r["cmd"]) for r in rows}
        method += "+override"
    mapped = {r["index"] for r in rows}
    return {
        "ds1_class": ds1c["name"] if ds1c else "%08X" % h, "ds1_hash": "%08X" % h,
        "ds2_level": level["class"], "ds2_level_func": "%08X" % level["func"],
        "ds1_count": n, "ds2_count": len(attrs), "method": method,
        "ds1_types": t1, "ds1_dirs": d1, "ds2_cmds": [a["name"] for a in attrs],
        "ds2_types": [a["type"] for a in attrs],
        "override_evidence": ov.get("evidence") if ov else None,
        "map": rows,
        "ds1_unmapped": [{"index": i, "ds1_type": t1[i]} for i in range(n) if i not in mapped],
        "ds2_unmapped": [attrs[j]["name"] for j in range(len(attrs)) if j not in used],
    }


def ds1_code_directions(exe: Path, decoders: Path):
    """{(class hash, index): "recv" | "send" | "hash"} from the DS1 HandleAttributes jump tables."""
    import capstone
    if not exe.is_file() or not decoders.is_file():
        return {}, {}
    p = PE(exe)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)

    def ins_at(pc):
        o = p.v2f(pc)
        return None if o is None else next(md.disasm(p.d[o:o + 16], pc), None)

    def trace(t, stop, limit=40):
        calls, seen, pc = [], [], t
        while len(seen) < limit and pc not in stop and pc not in seen:
            seen.append(pc)
            ins = ins_at(pc)
            if ins is None:
                break
            if ins.mnemonic == "call":
                try:
                    calls.append(int(ins.op_str, 16))
                except ValueError:
                    pass
            if ins.mnemonic == "jmp":
                try:
                    pc = int(ins.op_str, 16)
                    continue
                except ValueError:
                    break
            if ins.mnemonic == "ret":
                break
            pc = ins.address + ins.size
        return calls, seen

    out, info = {}, {}
    for line in decoders.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"ok\s+0x[0-9A-F]+\s+(\S+)::HandleAttributes\s+pc (0x[0-9A-F]+)", line)
        if not m:
            continue
        cls, func = m.group(1).split("::")[-1], int(m.group(2), 16)
        o = p.v2f(func)
        table = None
        prev = []
        for ins in md.disasm(p.d[o:o + 0x1800], func):
            if ins.mnemonic == "jmp" and "*4 + 0x" in ins.op_str:
                n = None
                for q in prev[-3:]:
                    if q.mnemonic == "cmp" and "," in q.op_str:
                        try:
                            n = int(q.op_str.split(",")[1], 16) + 1
                        except ValueError:
                            pass
                if n:
                    table = (int(ins.op_str.split("+ 0x")[1].rstrip("]"), 16), n)
                    break
            prev.append(ins)
            if ins.mnemonic == "ret":
                break
        if not table:
            continue
        base, n = table
        targets = [struct.unpack_from("<I", p.d, p.v2f(base) + 4 * k)[0] for k in range(n)]
        # code reached by several cases is the loop tail, stop there
        hits = collections.Counter()
        for t in set(targets):
            hits.update(set(trace(t, set(), 25)[1]))
        stop = {a for a, c in hits.items() if c >= max(5, (len(set(targets)) + 1) // 2)}
        h = sdbm(cls)
        info[cls] = {"func": "%08X" % func, "cases": n}
        for k, t in enumerate(targets):
            calls = trace(t, stop - {t})[0]
            if DS1_LISTEN in calls:
                out[(h, k)] = "recv"
            elif DS1_MSGID in calls:
                out[(h, k)] = "msg"
            elif DS1_HASH in calls:
                out[(h, k)] = "hash"
    return out, info


def infer_directions(tables, strings, rounds=4):
    """DS1 message direction per (class hash, index).

    Seeds: identity mapped string properties take the DS2 direction.  Then a
    string property whose names are sent by known senders listens, one whose
    names reach known listeners sends."""
    dirs = {}
    for t in tables.values():
        if t.get("method") not in ("identity", "identity_prefix"):
            continue
        h = int(t["ds1_hash"], 16)
        for r in t["map"]:
            if r["ds2_type"] == "message" and r["confidence"] == "high" and r["ds1_type"] == "string" \
                    and r.get("ds2_dir"):
                dirs[(h, r["index"])] = r["ds2_dir"]
    for _ in range(rounds):
        sent, heard = set(), set()
        for k, d in dirs.items():
            (sent if d == "send" else heard).update(strings.get(k, ()))
        new = {}
        for k, vals in strings.items():
            if k in dirs:
                continue
            a, b = len(vals & sent), len(vals & heard)
            if a > b and a >= 2 * b:
                new[k] = "recv"
            elif b > a and b >= 2 * a:
                new[k] = "send"
        if not new:
            break
        dirs.update(new)
    return dirs


def value_ok(v, row, enums):
    """Does one DS1 sample value fit the DS2 type of its mapping?  None when it says nothing."""
    t = row["ds2_type"]
    if "string" in v:
        return t in ("message", "string", "hstring", "variant")
    if "id" in v or "matrix" in v:
        return t in ("guid", "vector", "matrix", "color", "variant")
    raw = v.get("int", 0)
    floaty = raw != 0 and 0x30000000 < (raw & 0x7FFFFFFF) < 0x4B000000
    if t == "float":
        return raw == 0 or floaty
    if t == "bool":
        return raw in (0, 1)
    if t in ("enum", "enum8"):
        tab = enums.get(row.get("enum_desc") or "")
        if not tab:
            return None
        return enum_names(raw, tab) is not None
    if t == "int":
        return not floaty or abs(raw) < 0x10000
    if t in ("message", "string", "hstring", "guid", "vector", "matrix", "color"):
        return False
    return None


def validate_values(tables, samples, enums):
    """Check every mapping against the shipped DS1 values; failures drop to low confidence."""
    for key, t in tables.items():
        if not t.get("map"):
            continue
        h = int(key, 16)
        for r in t["map"]:
            vals = samples.get((h, r["index"]), [])
            res = [value_ok(v, r, enums) for v in vals]
            res = [x for x in res if x is not None]
            if not res:
                r["value_check"] = "no samples" if not vals else "untested"
                continue
            ok = sum(res) / len(res)
            r["value_check"] = "%d/%d" % (sum(res), len(res))
            if ok < 0.5:
                r["confidence"] = "low"
                r["value_check"] += " FAIL"
            elif r["confidence"] == "medium" and r["ds2_type"] in ("enum", "enum8") and len(res) >= 3 and ok == 1:
                r["confidence"] = "high"
                r["value_check"] += " (enum names resolve)"


def catalog_field_flags(path: Path):
    """{(class, CMD name): majority flags} and {(None, name): majority} from the DS2 entity catalog."""
    counts = collections.defaultdict(collections.Counter)
    if not path.is_file():
        return {}
    with path.open(encoding="utf-8") as fh:
        for line in fh:
            if '"name"' not in line:
                continue
            e = json.loads(line)
            for im in e["images"]:
                for f in im["fields"]:
                    n = f.get("name")
                    if n:
                        counts[(im["class"], n)][f["flags"]] += 1
                        counts[(None, n)][f["flags"]] += 1
    return {k: c.most_common(1)[0][0] for k, c in counts.items()}


def cmd_tables(args):
    out = Path(args.out)
    refuse_game_folder(out)
    print("analysing", args.exe)
    classes, enums = analyze_ds2_exe(Path(args.exe), args.cmd_only)
    print("DS2 classes with ClassDesc:", len(classes), "enum tables:", len(enums))
    kinds = load_ds1_kinds(Path(args.kinds))
    print("DS1 record classes in kinds TSV:", len(kinds))
    counts = {}
    strings = collections.defaultdict(set)
    samples = collections.defaultdict(list)
    for f in args.dumps or []:
        d = json.loads(Path(f).read_text(encoding="utf-8"))
        for g in d.get("files", [d]):
            for e in g["entity_list"]:
                for r in e.get("records", []):
                    if "class_hash" in r:
                        h = int(r["class_hash"], 16)
                        counts[h] = max(counts.get(h, 0), r.get("properties", 0))
                        for v in r.get("values", []):
                            if "string" in v:
                                strings[(h, v["i"])].add(v["string"])
                            if len(samples[(h, v["i"])]) < 400:
                                samples[(h, v["i"])].append(v)
    print("reading catalog field flags")
    flags = catalog_field_flags(Path(args.catalog))

    # DS2 levels by class hash
    levels = {}
    for name, c in classes.items():
        for l in c["levels"]:
            for alias in l.get("aliases", [l["class"]]):
                if alias != "?":
                    levels.setdefault(sdbm(alias), dict(l, class_=alias))
    for name, c in classes.items():
        if not c["levels"]:
            levels.setdefault(sdbm(name), {"class": name, "func": 0, "attrs": []})

    def build_all(dirs):
        tables = {}
        for h in sorted(set(kinds) | set(counts)):
            ds1c = kinds.get(h)
            lvl = levels.get(h)
            if lvl is None:
                tables["%08X" % h] = {"ds1_class": ds1c["name"] if ds1c else "%08X" % h, "ds1_hash": "%08X" % h,
                                      "ds2_level": None, "ds1_count": counts.get(h)}
                continue
            lvl = dict(lvl, **{"class": lvl.get("class_", lvl["class"])})
            tables["%08X" % h] = build_table(h, ds1c, counts.get(h), lvl, lvl["class"], flags, dirs)
        return tables

    code_dirs, code_info = ds1_code_directions(Path(args.ds1_exe), Path(args.decoders))
    print("DS1 decoder jump tables: %d classes, %d properties with a message or hash helper"
          % (len(code_info), len(code_dirs)))
    code_recv = {k: v for k, v in code_dirs.items() if v == "recv"}
    tables = build_all(code_recv)
    dirs = infer_directions(tables, strings)
    dirs.update(code_recv)
    hashed = {k for k, v in code_dirs.items() if v == "hash"}
    for k in hashed:
        dirs.pop(k, None)
    print("message directions: %d DS1 properties (decoder code first, then data)" % len(dirs))
    tables = build_all(dirs)
    for t in tables.values():
        if t.get("map") is not None:
            h = int(t["ds1_hash"], 16)
            t["ds1_dir_source"] = {str(i): ("code" if code_dirs.get((h, i)) == "recv" else "data")
                                   for i, d in enumerate(t["ds1_dirs"]) if d}
            t["ds1_hashed_names"] = [i for i in range(t["ds1_count"]) if (h, i) in hashed]
    write_json(out / "ds1_decoder_cases.json", {"classes": code_info,
                                                "properties": ["%08X[%d] %s" % (h, i, d)
                                                               for (h, i), d in sorted(code_dirs.items())]})
    write_json(out / "ds1_message_directions.json",
               ["%08X[%d] %s" % (h, i, d) for (h, i), d in sorted(dirs.items())])

    ds2 = {name: {"desc": "%08X" % (c["desc"] or 0), "init": "%08X" % (c["init"] or 0), "args": c["args"],
                  "levels": [{"class": l["class"], "aliases": l.get("aliases"), "func": "%08X" % l["func"],
                              "attrs": [dict(a, decl="%08X" % a["decl"] if a["decl"] else None,
                                             enum_desc="%08X" % a["enum_desc"] if a["enum_desc"] else None,
                                             field_id="%08X" % sdbm(a["name"])) for a in l["attrs"]]}
                             for l in c["levels"]]}
           for name, c in classes.items()}
    validate_values(tables, samples, {"%08X" % k: v for k, v in enums.items()})
    write_json(out / "ds2_class_attributes.json", ds2)
    write_json(out / "ds2_enums.json", {"%08X" % k: v for k, v in enums.items()})
    write_json(out / "ds1_index_tables.json", tables)
    for key, t in tables.items():
        if t.get("ds2_level"):
            write_json(out / "classes" / ("%s.json" % re.sub(r"[^A-Za-z0-9_]", "_", t["ds1_class"])), t)
    n_ok = sum(1 for t in tables.values() if t.get("ds2_level"))
    print("tables: %d DS1 record classes, %d with a DS2 level" % (len(tables), n_ok))


# ---------------------------------------------------------------- translation

def words_to_floats(guid_text):
    return [struct.unpack("<f", struct.pack("<I", int(w, 16)))[0] for w in guid_text.split("-")]


def enum_names(value, table):
    if not table:
        return None
    for k, v in table.items():
        if v == value:
            return k
    # flag sets: every set bit must be a known single-bit value
    bits = {v: k for k, v in table.items() if v and v & (v - 1) == 0}
    if value and all((1 << b) in bits for b in range(32) if value >> b & 1):
        return "|".join(bits[1 << b] for b in range(32) if value >> b & 1)
    return None


def convert(v, row, enums):
    """DS1 value dict -> (DS2 value, note or None)."""
    t = row["ds2_type"]
    if "string" in v:
        if t in ("message", "string", "hstring", "variant"):
            return v["string"], None
        return v["string"], "string into %s" % t
    if "matrix" in v:
        return v["matrix"], None if t in ("matrix", "variant") else "matrix into %s" % t
    if "id" in v:
        if t in ("vector", "color"):
            f = words_to_floats(v["id"])
            return f[:3] if t == "vector" else f, None
        note = None
        if "entity" in v:
            note = "entity reference (DS1 GUID kept)"
        elif "resource" in v:
            note = "resource id needs DS2 remap: %s" % v["resource"]
        return v["id"], note
    raw = v.get("int", 0)
    if t in ("float",):
        return v.get("float", struct.unpack("<f", struct.pack("<i", raw))[0]), None
    if t == "number":
        tab = enums.get(row.get("enum_desc") or "")
        if tab:
            n = enum_names(raw, tab)
            return (n, None) if n else (raw, "enum value %d not in DS2 table" % raw)
        return v.get("float") if "float" in v else raw, None
    if t == "bool":
        return 1 if raw else 0, None if raw in (0, 1) else "bool from %d" % raw
    if t in ("enum", "enum8"):
        tab = enums.get(row.get("enum_desc") or "")
        n = enum_names(raw, tab)
        if n:
            return n, None
        return raw, "enum value %d has no DS2 name%s" % (raw, "" if tab else " (no table)")
    if t in ("message", "string", "hstring"):
        return raw, "number into %s" % t
    return raw, None


def load_scene(path: Path, cache: Path):
    sys.path.insert(0, str(DS1_TOOLS))
    import ds1_level_scene as s
    files = s.groups_in(path, cache)
    roots = sorted({r for r in (s.archive_root(f) for f in files) if r is not None})
    res = s.resource_index(roots) if roots else {}
    return [(f, s.Group(f.read_bytes(), res).scene(with_records=True)) for f in files]


def entity_name(e):
    for r in e.get("records", []):
        if r.get("class") == "Entity":
            for v in r.get("values", []):
                if v.get("i") == 2 and "string" in v:
                    return v["string"]
    return e.get("name")


def field(cmd, value, ds2_type, conf="derived", note=None):
    f = {"cmd": cmd, "field_id": "%08X" % sdbm(cmd), "ds2_type": ds2_type, "flags": DEFAULT_FLAGS[ds2_type],
         "value": value, "confidence": conf}
    if note:
        f["note"] = note
    return f


def trigger_physical(comps):
    """TriggerPhysical fields for a DS1 TriggerBox (DS2 data never uses TriggerBox, only the exe still has it).

    TriggerBase/TriggerFilter values move to the TriggerPhysical commands with the same job; what has
    no counterpart is listed in "dropped"."""
    got = {}
    for c in comps:
        for f in c["fields"]:
            got[f["cmd"]] = f["value"]
    out, dropped = [], []
    shape = {"BOX": "Box", "SPHERE": "Sphere"}.get(got.get("CMD_SetPrimitive", "BOX"))
    if shape:
        out.append(field("CMD_SetFieldShape", shape, "enum"))
    flt = got.get("CMD_SetFilter")
    if isinstance(flt, str) and flt != "NONE":
        names = {"PLAYER": "Players", "NPCS": "NPCs"}
        out.append(field("CMD_SetTypeFilter", "|".join(names[x] for x in flt.split("|") if x in names), "enum"))
    if "CMD_SetActive" in got:
        out.append(field("CMD_SetActivateMessage", got["CMD_SetActive"], "message"))
    if "CMD_SetInactive" in got:
        out.append(field("CMD_SetDeactivateMessage", got["CMD_SetInactive"], "message"))
    opts = str(got.get("CMD_SetTriggerOptions", ""))
    out.append(field("CMD_SetInitiallyActive", 1 if "ACTIVE" in opts.split("|") else 0, "bool"))
    if "PERSIST" in opts.split("|"):
        out.append(field("CMD_SetEnablePersist", 1, "bool"))
    on_exit = got.get("CMD_SetTriggerMode") == "ON_EXIT"
    n = 1
    for key, cond in (("CMD_SetTarget", "Exit" if on_exit else "Enter"),
                      ("CMD_SetReverseTarget", "Enter" if on_exit else "Exit")):
        if key not in got:
            continue
        out.append(field("CMD_SetBroadcast%dMessage" % n, got[key], "message"))
        out.append(field("CMD_SetBroadcast%dCondition" % n, cond, "enum"))
        count = got.get("CMD_SetCount")
        if isinstance(count, int):
            out.append(field("CMD_SetBroadcast%dLimit" % n, max(count, 0), "int",
                             note="DS1 count -1 written as 0 (assumed unlimited)" if count < 0 else None))
        if "CMD_SetDelay" in got:
            out.append(field("CMD_SetBroadcast%dLatency" % n, got["CMD_SetDelay"], "float"))
        n += 1
    for key in ("CMD_SetTargetName", "CMD_SetWait", "CMD_SetSpeed", "CMD_SetVolumeTrigger", "CMD_SetGroupFilter"):
        if key in got:
            dropped.append({"cmd": key, "value": got[key]})
    return {"ds1_record": "(TriggerBox chain)", "ds1_hash": None, "ds2_level": "TriggerPhysical",
            "synthesized": True, "fields": out, "unmapped": [], "dropped": dropped}


def translate_scene(scene, tables, enums, ds2_classes, zone, to_trigger_physical=False):
    ents = []
    for e in scene["entity_list"]:
        top = e["class"]
        ds2_class = top if top in ds2_classes else None
        comps = []
        for r in e.get("records", []):
            if "class_hash" not in r:
                continue
            t = tables.get(r["class_hash"])
            comp = {"ds1_record": r["class"], "ds1_hash": r["class_hash"],
                    "ds2_level": t.get("ds2_level") if t else None, "fields": [], "unmapped": []}
            rows = {m["index"]: m for m in t.get("map", [])} if t else {}
            if r["class_hash"] == PLACEMENT_HASH:
                comp["ds2_level"] = "(entity transform)"
                comps.append(comp)
                continue
            for v in r.get("values", []):
                row = rows.get(v["i"])
                if row is None:
                    comp["unmapped"].append({"index": v["i"], "value": describe(v),
                                             "reason": "no DS2 level" if not comp["ds2_level"] else "index not mapped"})
                    continue
                val, note = convert(v, row, enums)
                f = {"index": v["i"], "cmd": row["cmd"], "field_id": row["field_id"], "ds2_type": row["ds2_type"],
                     "flags": row["ds2_flags"], "value": val, "confidence": row["confidence"]}
                if note:
                    f["note"] = note
                comp["fields"].append(f)
            comps.append(comp)
        if to_trigger_physical and top == "TriggerBox":
            comps.append(trigger_physical(comps))
            ds2_class = "TriggerPhysical"
        ents.append({"index": e["index"], "guid": e["guid"], "ds1_class": top, "ds2_class": ds2_class,
                     "name": entity_name(e), "transform": e.get("transform"),
                     "resources": e.get("resources"), "components": comps})
    return {"zone": zone, "group_id": scene.get("group_id"), "entities": ents}


def describe(v):
    for k in ("string", "resource", "matrix", "id", "float", "int"):
        if k in v:
            return v[k]
    return None


def cmd_translate(args):
    tdir = Path(args.tables)
    tables = json.loads((tdir / "ds1_index_tables.json").read_text(encoding="utf-8"))
    enums = json.loads((tdir / "ds2_enums.json").read_text(encoding="utf-8"))
    ds2_classes = json.loads((tdir / "ds2_class_attributes.json").read_text(encoding="utf-8"))
    out = Path(args.out)
    refuse_game_folder(out)
    cache = Path(args.cache) if args.cache else out / "_cache"
    refuse_game_folder(cache)
    for src in args.sources:
        src = Path(src)
        if src.name.lower().startswith("le_"):
            print("skip custom level", src.name)
            continue
        for f, scene in load_scene(src, cache):
            zone = src.stem if src.suffix.lower() == ".str" else f.stem
            res = translate_scene(scene, tables, enums, ds2_classes, zone, args.trigger_physical)
            res["source"] = str(src)
            res["simgroup"] = str(f)
            dest = out / ("%s__%s.json" % (zone, f.name.split(".")[0])) if f.name.split(".")[0] != zone \
                else out / ("%s.json" % zone)
            write_json(dest, res)
            nf = sum(len(c["fields"]) for e in res["entities"] for c in e["components"])
            nu = sum(len(c["unmapped"]) for e in res["entities"] for c in e["components"])
            print("%-40s %4d entities  %5d fields mapped  %5d unmapped -> %s"
                  % (zone, len(res["entities"]), nf, nu, dest.name))


def cmd_coverage(args):
    per_class = collections.defaultdict(lambda: collections.Counter())
    per_record = collections.defaultdict(lambda: collections.Counter())
    unm = collections.defaultdict(collections.Counter)
    for f in args.files:
        d = json.loads(Path(f).read_text(encoding="utf-8"))
        for e in d["entities"]:
            c = per_class[e["ds1_class"]]
            c["entities"] += 1
            c["ds2_class_known"] += 1 if e["ds2_class"] else 0
            for comp in e["components"]:
                if comp.get("synthesized"):
                    c["synthesized_fields"] += len(comp["fields"])
                    continue
                r = per_record[comp["ds1_record"]]
                r["records"] += 1
                r["has_level"] += 1 if comp["ds2_level"] else 0
                for fl in comp["fields"]:
                    c["mapped"] += 1; r["mapped"] += 1
                    c["conf_" + fl["confidence"]] += 1; r["conf_" + fl["confidence"]] += 1
                    if "note" in fl:
                        c["noted"] += 1; r["noted"] += 1
                for u in comp["unmapped"]:
                    c["unmapped"] += 1; r["unmapped"] += 1
                    unm[comp["ds1_record"]]["%d:%s" % (u["index"], u["reason"])] += 1
    res = {"entity_classes": {k: dict(v) for k, v in sorted(per_class.items(), key=lambda x: -x[1]["entities"])},
           "record_classes": {k: dict(v) for k, v in sorted(per_record.items(), key=lambda x: -x[1]["records"])},
           "unmapped_by_record": {k: dict(v.most_common()) for k, v in unm.items()}}
    if args.output:
        write_json(Path(args.output), res)
    for k, v in res["entity_classes"].items():
        tot = v.get("mapped", 0) + v.get("unmapped", 0)
        print("%-28s %5d ents  ds2=%-3s mapped %5d/%-5d  high %5d med %5d low %5d"
              % (k, v["entities"], "yes" if v.get("ds2_class_known") else "no", v.get("mapped", 0), tot,
                 v.get("conf_high", 0), v.get("conf_medium", 0), v.get("conf_low", 0)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("tables")
    p.add_argument("--exe", default=str(DS2_EXE))
    p.add_argument("--kinds", default=str(DS1_KINDS))
    p.add_argument("--ds1-exe", default=str(DS1_EXE))
    p.add_argument("--decoders", default=str(DS1_DECODERS))
    p.add_argument("--catalog", default=str(CATALOG_FIELDS))
    p.add_argument("--dumps", nargs="*", help="ds1_level_scene dump JSONs, for record property counts")
    p.add_argument("--out", required=True)
    p.add_argument("--cmd-only", action="store_true", help="old tables without the MSG_* declarations")
    p = sub.add_parser("translate")
    p.add_argument("sources", nargs="+")
    p.add_argument("--tables", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--cache")
    p.add_argument("--trigger-physical", action="store_true",
                   help="also write a TriggerPhysical component for every TriggerBox and use that class")
    p = sub.add_parser("coverage")
    p.add_argument("files", nargs="+")
    p.add_argument("-o", "--output")
    args = ap.parse_args()
    {"tables": cmd_tables, "translate": cmd_translate, "coverage": cmd_coverage}[args.cmd](args)


if __name__ == "__main__":
    main()
