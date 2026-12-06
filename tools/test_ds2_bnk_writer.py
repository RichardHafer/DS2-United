"""Offline checks of the bank writer's graph layout, no game data needed.

    python -I tools/test_ds2_bnk_writer.py

AnimState::ChangeState refuses a state whose root fails IsHappy (root before
its first child, within 0x200 bytes). The old writer put the root behind its
leaf, so every state it wrote stayed in bind pose. This test builds banks on a
small synthetic rig and checks the root rule, loop flag, timing rule, movement
bone and that the clips read back.
"""
import math
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ds2_bnk as bnk  # noqa: E402

MASK = 0x1234ABCD
RIG = bnk.Rig(skeleton_hash=bnk.sdbm("player"), name="player", parents=[-1, 0, 1], bone_hashes=[1, 2, 3],
              inverse_binds=[], masks={MASK: [0, 1, 2]})
failures = []


def expect(condition, label):
    print("%-58s %s" % (label, "ok" if condition else "FAILED"))
    if not condition:
        failures.append(label)


def clip(frames, phase=0.0):
    bones = {}
    for bone in RIG.masks[MASK]:
        rows = [[0.1 * math.sin(phase + bone + f * 0.2) for f in range(frames)] for _ in range(3)]
        rows += [[0.0] * frames]
        rows += [[0.5 * bone + 0.01 * f for f in range(frames)] for _ in range(3)]
        bones[bone] = rows
    return bnk.Clip(frames, bnk.LAYOUT_QLOG, MASK, bones)


def owner_word(data, action, offset):
    return struct.unpack_from("<I", data, action.leaves[0].owner + offset)[0]


clips = {"coop_emote_arms_up": clip(90), "coop_emote_dance_loop": clip(120, 1.0), "coop_emote_wave": clip(45, 2.0)}
data = bnk.new_bank(clips, RIG, loops={"coop_emote_dance_loop": True})
bank = bnk.read_bank(data)
expect(bnk.check_bank(data) == [], "new_bank passes check_bank")
expect([a.name for a in bank.actions] == list(clips), "new_bank keeps action order")
for action in bank.actions:
    expect(bnk.is_happy(data, action.root) == [], "%s root passes IsHappy" % action.name)
    leaf = action.leaves[0]
    expect(action.root < leaf.node < action.root + 0x200, "%s leaf behind root" % action.name)
    loop = action.name.endswith("_loop")
    frames = clips[action.name].frames
    expect(owner_word(data, action, 0x1C) == (1 if loop else 0), "%s loop flag" % action.name)
    expect(owner_word(data, action, 0x28) == 0, "%s movement bone 0" % action.name)
    end = (frames if loop else frames - 1) * 2.0
    expect(leaf.timing == (0.0, end, 2.0), "%s timing end %.0f" % (action.name, end))
    back = bnk.decode_owner(bank, leaf.owner, RIG)
    expect(back.frames == frames and sorted(back.bones) == RIG.masks[MASK], "%s reads back" % action.name)
expect(bank.owners == sorted(bank.owners) and bank.owners[0] > max(a.leaves[0].node for a in bank.actions),
       "owners follow every graph")

grown = bnk.add_action(data, "coop_emote_bow", clip(60, 3.0), RIG, mode="raw")
expect(bnk.check_bank(grown) == [], "add_action passes check_bank")
grown_bank = bnk.read_bank(grown)
expect(len(grown_bank.actions) == 4 and grown_bank.action("coop_emote_bow").leaves[0].timing[1] == 59 * 2.0,
       "add_action appends a one-shot")
looped = bnk.add_action(data, "coop_emote_sway_loop", clip(30), RIG, loop=True)
la = bnk.read_bank(looped).action("coop_emote_sway_loop")
expect(owner_word(looped, la, 0x1C) == 1 and la.leaves[0].timing[1] == 60.0, "add_action loop flag and timing")
for action in bnk.read_bank(grown).actions[:3]:
    expect(bnk.decode_owner(grown_bank, action.leaves[0].owner, RIG).frames == clips[action.name].frames,
           "add_action keeps %s" % action.name)

replaced = bnk.replace_leaf(data, "coop_emote_dance_loop", clip(80, 4.0), RIG)
ra = bnk.read_bank(replaced).action("coop_emote_dance_loop")
expect(bnk.check_bank(replaced) == [] and owner_word(replaced, ra, 0x1C) == 1 and ra.leaves[0].timing[1] == 160.0,
       "replace_leaf keeps the loop flag")

# the old layout: root written behind its leaf
broken = bytearray(data)
action = bank.actions[0]
struct.pack_into("<I", broken, action.root + 0x0C, action.root - 0x20)
expect(any("not behind" in r for r in bnk.is_happy(bytes(broken), action.root)), "root behind its leaf is refused")
struct.pack_into("<I", broken, action.root + 0x0C, action.root + 0x200)
expect(any("past node" in r for r in bnk.is_happy(bytes(broken), action.root)), "leaf 0x200 away is refused")
broken[action.root + 1] = 0
expect(any("children" in r for r in bnk.is_happy(bytes(broken), action.root)), "root without child is refused")

try:
    bnk.new_bank({"a": clip(4), "A": clip(4)}, RIG)
    failures.append("hash clash accepted")
except bnk.BankError:
    pass

# segments mode: constant channels as one degree 0 record, moving ones as family 5
TOL = 0.0002
for value in (0.123456, -3.75, 1e-6, 0.5):
    record = bnk.encode_channel([value] * 200, "segments", TOL)
    back, end, family = bnk.decode_channel(record, 0, 200, 2)
    ulp = abs(value) * 2.0 ** -23
    expect(len(record) == 5 and family == 0 and end == 5 and max(abs(v - value) for v in back) <= 128 * ulp + 1e-45,
           "constant %g: 5 byte record within 128 ulp" % value)
wave = [0.3 * math.sin(f * 0.05) + 0.05 * math.sin(f * 0.13) for f in range(300)]
record = bnk.encode_channel(wave, "segments", TOL)
back, end, family = bnk.decode_channel(record, 0, 300, 2)
expect(family == 5 and end == len(record), "moving channel packs as family 5")
expect(struct.unpack_from("<H", record, 2)[0] == len(record), "family 5 prelude holds the record size")
expect(max(abs(a - b) for a, b in zip(back, wave)) <= TOL, "family 5 stays within the bound")
expect(len(record) < len(bnk.encode_channel(wave, "quantized")) / 2, "family 5 is under half the u16 run")
cursor, kinds = 4, set()
for _ in range(struct.unpack_from("<H", record, 0)[0] >> 4):
    command = struct.unpack_from("<H", record, cursor)[0]
    kinds.add(command & 0xF)
    cursor += bnk._direct_size(command & 0xF, command >> 4)
expect(kinds <= {0, 1, 2, 3, 6, 7}, "children only use retail child families")
steps = [0.0] * 50 + [0.4] * 50 + [f * 0.01 for f in range(100)]
back, _end, _family = bnk.decode_channel(bnk.encode_channel(steps, "segments", TOL), 0, 200, 2)
expect(max(abs(a - b) for a, b in zip(back, steps)) <= TOL, "a step and a ramp stay within the bound")
seg = bnk.new_bank(clips, RIG, mode="segments", loops={"coop_emote_dance_loop": True})
expect(bnk.check_bank(seg) == [] and len(seg) < len(data), "segments bank passes check_bank and is smaller")
sb = bnk.read_bank(seg)
worst = 0.0
for action in sb.actions:
    back = bnk.decode_owner(sb, action.leaves[0].owner, RIG)
    for bone in back.bones:
        for a, b in zip(back.bones[bone], clips[action.name].bones[bone]):
            worst = max(worst, max(abs(x - y) for x, y in zip(a, b)))
expect(worst <= bnk.DEFAULT_TOLERANCE[0] + 1e-9, "segments bank reads back within the default bound")

# the retail family 5 records: the prelude is the record size, and they pack again within the bound
RETAIL = Path(__file__).resolve().parents[1] / "variants/build/anims/retail"
if (RETAIL / "unarmed.bnk").exists() and (RETAIL / "player.rcb").exists():
    rig = bnk.read_rig((RETAIL / "player.rcb").read_bytes())
    retail = bnk.read_bank((RETAIL / "unarmed.bnk").read_bytes())
    records = sizes_ok = repacked = 0
    for owner in retail.owners:
        info = bnk.owner_info(retail.data, owner)
        if info.mask not in rig.masks:
            continue
        cursor = info.stream
        for _ in range(len(rig.masks[info.mask]) * 7 + info.extra):
            command = struct.unpack_from("<H", retail.data, cursor)[0]
            values, end, family = bnk.decode_channel(retail.data, cursor, info.frames, 2)
            if family == 5:
                records += 1
                sizes_ok += struct.unpack_from("<H", retail.data, cursor + 2)[0] == end - cursor
                if records <= 200:
                    again, _e, _f = bnk.decode_channel(bnk.encode_channel(values, "segments", TOL), 0, info.frames, 2)
                    repacked += max(abs(a - b) for a, b in zip(again, values)) <= TOL
            cursor = end
    expect(records > 0 and sizes_ok == records, "retail unarmed: %d family 5 records, prelude = size" % records)
    expect(repacked == min(records, 200), "retail unarmed: family 5 channels pack again within the bound")
else:
    print("retail banks not extracted: retail family 5 checks skipped")

print("PASS" if not failures else "FAILED (%d)" % len(failures))
sys.exit(1 if failures else 0)
