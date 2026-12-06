"""Build the mod's own animation banks from ds2anim.v1 clips.

    python -I tools/build_anim_banks.py [--no-emotes] [--public] [--jobs N]

--public leaves out every third-party clip (emotes, downed, revive): the release pool.

<emote sources>/emotes.tsv (ds2_paths.EMOTE_SOURCES, DS2_EMOTE_SOURCES overrides it)
    The emote library. Every row with library=1 goes into the pool; its clips are
    <emote sources>/library/coop_emote_<state>.json, made by the converter from the same
    manifest. mode decides the states and the loop flag:
      once        coop_emote_<name>, plays once
      loop        coop_emote_<name>_loop, looping
      intro+loop  coop_emote_<name>_intro (once) and coop_emote_<name>_loop (looping)
    The emote states fill banks ds2coop_emotes_NN.bnk of at most BANK_LIMIT bytes, a row's
    states always in one bank. Without the manifest (or with --no-emotes) no emote bank is
    built; variants/anims/partner/coop_emote_*.json are then read the old way (a name ending
    in _loop loops).
variants/anims/partner/<state>.json
    New player clips, all in one bank (ds2coop_partner.bnk). The file name is the state
    name and must start with coop_; the cutscene partner plays coop_partner_<Isaac's clip>
    in sync with that scene part ([ScenePartner]).
variants/anims/scenes/<retail bank>/<action>.json
    Edits of a retail cutscene clip, e.g. scenes/igc_03_03_player/
    igc_03_03_player_010.json with only m_camera in it: the bank is copied, the
    action gets the edited clip (the bones and the FOV the document leaves out
    stay as they are) and priority 1, so it wins over the retail state of the
    same name whatever loads first.

Emote clips are packed in the 'segments' mode of ds2_bnk (retail style) within a joint error
budget, decoded again and checked by forward kinematics against the clip: a clip whose worst
joint moves VERIFY_LIMIT_CM or more is packed again with half the budget, and as u16 runs
when that fails too.

Writes variants/build/anims/*.bnk, manifest.json and emote_report.tsv; variant_pack.py build
puts the banks into the pool stream with GUIDs of their own. No clips, no banks.
"""
import hashlib
import json
import os
import struct
import sys
import zlib
from multiprocessing import Pool
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))
import ds2_anim_json as aj  # noqa: E402
import ds2_bnk as bnk  # noqa: E402
from ds2_paths import EMOTE_SOURCES, MODDING_TOOLS, WORK  # noqa: E402

SOURCE = ROOT / "variants" / "anims"
OUT = ROOT / "variants" / "build" / "anims"
RETAIL = OUT / "retail"
CACHE = OUT / "cache"
RIG = ("player.rcb", r"ds2dat10\global_assets\global_assets.str")
PARTNER_BANK = "ds2coop_partner"
# third-party motion data: never in a public pool (make_release_package.py refuses it too)
PRIVATE_PREFIXES = ("coop_emote_", "coop_down_", "coop_revive_")
EMOTE_BANK = "ds2coop_emotes_%02d"
BANK_LIMIT = 4 * 1024 * 1024
PATHS_FILE = "ds2coop_partner_paths.bin"   # the partner clips' m_root per frame ([ScenePartner] SyncedPlacement=path)
JOINT_BUDGET_M = 0.0003                    # per bone, before it adds up along a chain
VERIFY_LIMIT_CM = 0.1
ENCODER = "segments-1"                     # part of the cache key


def retail_assets(names):
    """Retail banks and the rig by asset name, pulled out of their streams once."""
    RETAIL.mkdir(parents=True, exist_ok=True)
    wanted = {name: None for name in names if not (RETAIL / name).exists()}
    if wanted:
        with (ROOT / "analysis" / "catalog" / "assets.jsonl").open(encoding="utf-8") as f:
            for line in f:
                if not any(name in line for name in wanted):
                    continue
                row = json.loads(line)
                if row["name"] in wanted and wanted[row["name"]] is None:
                    wanted[row["name"]] = row["archive"]
        if RIG[0] in wanted:
            wanted[RIG[0]] = RIG[1]
        sys.path.insert(0, str(MODDING_TOOLS))
        import ds2str
        from ds2_assets import assets
        by_archive = {}
        for name, archive in wanted.items():
            if archive is None:
                raise SystemExit("%s is in no stream of the catalog" % name)
            by_archive.setdefault(archive, set()).add(name)
        for archive, left in by_archive.items():
            stream = ds2str.StreamSet(str(WORK / archive))
            for meta, chunks in assets(stream):
                if meta.get("name") in left:
                    (RETAIL / meta["name"]).write_bytes(stream.asset_payload(chunks, meta["size"]))
                    left.discard(meta["name"])
            if left:
                raise SystemExit("not found in %s: %s" % (archive, ", ".join(sorted(left))))
    return {name: (RETAIL / name).read_bytes() for name in names}


def resource_guid(name):
    """Four words in the retail pattern (id, id, id, check), ids of our own namespace."""
    seed = ("ds2coop/anims/" + name).encode()
    rid = zlib.crc32(seed) & 0xFFFFFFFF
    check = zlib.crc32(seed[::-1]) & 0xFFFFFFFF
    return [rid, rid, rid, check]


def root_path(clip, rig, rig_data):
    """Per frame, where the entity stands when the clip's m_root motion is taken out of the
    pose (as the game does for Isaac): m_root's level matrix against its bind, rows right,
    up, forward, position in world units (rig units times the rig's base scale)."""
    import export_scene as es
    m_root = rig.bone_hashes.index(bnk.sdbm("m_root"))
    parent = rig.parents[m_root]
    scale = aj.rig_scale(rig_data)
    bind = aj.local_bind(rig)
    chain, b = [], parent
    while b >= 0:
        chain.append(b)
        b = rig.parents[b]
    above = [[float(i == j) for j in range(4)] for i in range(4)]
    for b in reversed(chain):
        above = es.mul(above, es.mat_from_tq([v * scale for v in bind[b][0]], bind[b][1]))
    rest = es.inverse_rigid(es.mat_from_tq([v * scale for v in bind[m_root][0]], bind[m_root][1]))
    rows = []
    for frame in range(clip.frames):
        t, q, _s = bnk.pose(clip, m_root, frame) if m_root in clip.bones else (bind[m_root][0], bind[m_root][1], None)
        m = es.mul(es.mul(above, es.mat_from_tq([v * scale for v in t], q)), rest)
        # an entity matrix: its rows are the column-vector matrix's columns
        rows.extend(m[r][c] for c in range(4) for r in range(4))
    return rows


# ---------------------------------------------------------------- emote manifest

def read_manifest(path):
    rows, header = [], None
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.strip():
            continue
        if line.startswith("#"):
            if header is None and "\t" in line:
                header = [c.strip() for c in line.lstrip("#").split("\t")]
            continue
        if header is None:
            raise SystemExit("%s: no header line" % path)
        cells = line.split("\t")
        rows.append({k: (cells[i].strip() if i < len(cells) else "") for i, k in enumerate(header)})
    return rows


def row_states(row):
    """(state, looping) for a manifest row."""
    name, mode = row["name"], row["mode"]
    if mode == "once":
        return [("coop_emote_" + name, False)]
    if mode == "loop":
        return [("coop_emote_%s_loop" % name, True)]
    if mode == "intro+loop":
        return [("coop_emote_%s_intro" % name, False), ("coop_emote_%s_loop" % name, True)]
    raise SystemExit("emotes.tsv: %s has mode %r (once, loop or intro+loop)" % (name, mode))


# ---------------------------------------------------------------- packing and checking

_rig = None


def _worker_init():
    try:
        import ctypes
        ctypes.windll.kernel32.SetPriorityClass(ctypes.windll.kernel32.GetCurrentProcess(), 0x40)   # idle
    except Exception:
        pass


def _rig_state():
    global _rig
    if _rig is None:
        import numpy as np
        data = (RETAIL / RIG[0]).read_bytes()
        rig = bnk.read_rig(data)
        bind = aj.local_bind(rig)
        scale = aj.rig_scale(data)
        n = len(rig.parents)
        rest = _fk(rig, bind, {}, 1, scale)[0]
        lever = np.zeros(n)
        for d in range(n):
            b = rig.parents[d]
            while b >= 0:
                lever[b] = max(lever[b], float(np.linalg.norm(rest[d] - rest[b])))
                b = rig.parents[b]
        _rig = (data, rig, bind, scale, lever)
    return _rig


def _fk(rig, bind, channels, frames, scale):
    """Joint positions in metres per frame from qlog channels (bone -> 7 lists); bones left
    out keep their bind pose."""
    import numpy as np

    def matrices(q):
        w, x, y, z = q[:, 0], q[:, 1], q[:, 2], q[:, 3]
        return np.stack([np.stack([1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)], -1),
                         np.stack([2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)], -1),
                         np.stack([2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)], -1)], -2)

    n = len(rig.parents)
    R, T = np.zeros((frames, n, 3, 3)), np.zeros((frames, n, 3))
    for i, p in enumerate(rig.parents):
        if i in channels:
            ch = channels[i]
            v = np.stack([np.asarray(ch[0], float), np.asarray(ch[1], float), np.asarray(ch[2], float)], -1)
            a = np.linalg.norm(v, axis=-1, keepdims=True)
            s = np.where(a > 1e-12, np.sin(a) / np.maximum(a, 1e-12), 1.0)
            q = np.concatenate([np.cos(a), v * s], -1)
            t = np.stack([np.asarray(ch[k], float) for k in (4, 5, 6)], -1)
        else:
            q = np.tile(np.asarray(bind[i][1], float), (frames, 1))
            t = np.tile(np.asarray(bind[i][0], float), (frames, 1))
        r = matrices(q)
        if p < 0:
            R[:, i], T[:, i] = r, t
        else:
            R[:, i] = R[:, p] @ r
            T[:, i] = np.einsum("fij,fj->fi", R[:, p], t) + T[:, p]
    return T * scale


def _tolerances(lever, scale, budget):
    out = {}
    for b, length in enumerate(lever):
        # a quaternion log component off by e turns the bone by up to ~3.5 e
        out[b] = (min(0.0009, budget / (3.5 * max(float(length), 0.02))), budget / scale)
    return out


def _decode_stream(stream, clip, rig):
    bones = rig.masks[clip.mask]
    cursor, out = 0, {}
    for bone in bones:
        out[bone] = []
        for _ in range(7):
            values, cursor, _family = bnk.decode_channel(stream, cursor, clip.frames, bnk.PRELUDE[clip.layout])
            out[bone].append(values)
    for _ in clip.extras:
        _values, cursor, _family = bnk.decode_channel(stream, cursor, clip.frames, bnk.PRELUDE[clip.layout])
    if cursor != len(stream):
        raise bnk.BankError("stream has %d bytes left over" % (len(stream) - cursor))
    return out


def pack_clip(job):
    """Worker: one clip file -> (state, frames, stream, worst joint offset cm, budget, mode)."""
    import numpy as np
    state, path, mode = job
    raw = Path(path).read_bytes()
    key = hashlib.sha1(raw + ("|%s|%s|%r|%r" % (ENCODER, mode, JOINT_BUDGET_M, VERIFY_LIMIT_CM)).encode()).hexdigest()
    cached = CACHE / (key + ".bin")
    meta_file = CACHE / (key + ".json")
    if cached.exists() and meta_file.exists():
        meta = json.loads(meta_file.read_text(encoding="utf-8"))
        return state, meta["frames"], cached.read_bytes(), meta["worst_cm"], meta["budget"], meta["mode"], meta["extras"], meta["mask"]
    data, rig, bind, scale, lever = _rig_state()
    clip = aj.document_to_clip(json.loads(raw.decode("utf-8")), rig, data)
    if mode != "segments":
        stream = bnk.encode_stream(clip, rig, mode)
        worst, budget, used = -1.0, 0.0, mode
    else:
        truth = _fk(rig, bind, clip.bones, clip.frames, scale)
        budget, stream, worst, used = JOINT_BUDGET_M, None, None, "segments"
        for _attempt in range(3):
            stream = bnk.encode_stream(clip, rig, "segments", _tolerances(lever, scale, budget))
            back = _fk(rig, bind, _decode_stream(stream, clip, rig), clip.frames, scale)
            worst = float(np.linalg.norm(back - truth, axis=-1).max()) * 100.0
            if worst < VERIFY_LIMIT_CM:
                break
            budget /= 2.0
        else:
            stream = bnk.encode_stream(clip, rig, "quantized")
            back = _fk(rig, bind, _decode_stream(stream, clip, rig), clip.frames, scale)
            worst, used = float(np.linalg.norm(back - truth, axis=-1).max()) * 100.0, "quantized"
    CACHE.mkdir(parents=True, exist_ok=True)
    cached.write_bytes(stream)
    meta_file.write_text(json.dumps({"frames": clip.frames, "worst_cm": worst, "budget": budget, "mode": used,
                                     "extras": len(clip.extras), "mask": clip.mask}), encoding="utf-8")
    return state, clip.frames, stream, worst, budget, used, len(clip.extras), clip.mask


def pack_all(jobs, workers):
    if workers > 1 and len(jobs) > 4:
        with Pool(workers, initializer=_worker_init) as pool:
            return list(pool.imap(pack_clip, jobs, chunksize=2))
    return [pack_clip(job) for job in jobs]


def stub_clip(frames, extras, mask):
    """What the bank writer needs of a clip whose stream is already packed."""
    return bnk.Clip(frames, bnk.LAYOUT_QLOG, mask, {}, [[0.0] * frames for _ in range(extras)])


def write_bank(name, states, packed, loops, rig):
    clips = {s: stub_clip(packed[s][0], packed[s][5], packed[s][6]) for s in states}
    data = bnk.new_bank(clips, rig, mode="segments", loops={s: loops.get(s, False) for s in states},
                        streams={s: packed[s][1] for s in states})
    problems = bnk.check_bank(data)
    if problems:
        raise SystemExit("%s fails the engine's checks: %s" % (name, "; ".join(problems[:5])))
    check = bnk.read_bank(data)
    for state in states:
        action = check.action(state)
        leaf = action.leaves[0]
        info = bnk.owner_info(data, leaf.owner)
        stream = packed[state][1]
        if info.frames != packed[state][0] or data[info.stream:info.stream + len(stream)] != stream:
            raise SystemExit("%s: %s did not read back" % (name, state))
        if struct.unpack_from("<I", data, leaf.owner + 0x1C)[0] != (1 if loops.get(state) else 0):
            raise SystemExit("%s: %s loop flag" % (name, state))
    return data


def main(argv):
    workers = int(argv[argv.index("--jobs") + 1]) if "--jobs" in argv else max(1, min(8, (os.cpu_count() or 2) // 2))
    OUT.mkdir(parents=True, exist_ok=True)
    manifest_path = EMOTE_SOURCES / "emotes.tsv"
    public = "--public" in argv
    use_manifest = "--no-emotes" not in argv and not public and manifest_path.exists()
    partner = sorted((SOURCE / "partner").glob("*.json")) if (SOURCE / "partner").exists() else []
    if public:
        private = [p for p in partner if p.stem.startswith(PRIVATE_PREFIXES)]
        partner = [p for p in partner if not p.stem.startswith(PRIVATE_PREFIXES)]
        print("public build: %d third-party clip(s) left out, no emote banks" % len(private))
    if use_manifest:
        skipped = [p for p in partner if p.stem.startswith("coop_emote_")]
        partner = [p for p in partner if not p.stem.startswith("coop_emote_")]
        if skipped:
            print("partner folder: %d coop_emote_ clip(s) left out, the emote manifest decides the emotes" % len(skipped))
    elif "--no-emotes" in argv:
        partner = [p for p in partner if not p.stem.startswith("coop_emote_")]
    scenes = sorted(p for p in (SOURCE / "scenes").glob("*") if p.is_dir()) if (SOURCE / "scenes").exists() else []
    names = [RIG[0]] + ["%s.bnk" % folder.name for folder in scenes]
    files = retail_assets(names)
    rig_data = files[RIG[0]]
    rig = bnk.read_rig(rig_data)
    banks = []
    for old in list(OUT.glob("*.bnk")) + [OUT / PATHS_FILE, OUT / "emote_report.tsv"]:
        if old.exists():
            old.unlink()

    if partner:
        clips = {}
        for path in partner:
            state = path.stem
            if not state.startswith("coop_"):
                raise SystemExit("%s: a partner clip's name must start with coop_" % path.name)
            clips[state] = aj.document_to_clip(json.loads(path.read_text(encoding="utf-8")), rig, rig_data)
        data = bnk.new_bank(clips, rig, loops={state: state.endswith("_loop") for state in clips})
        problems = bnk.check_bank(data)
        if problems:
            raise SystemExit("partner bank fails the engine's checks: %s" % "; ".join(problems))
        check = bnk.read_bank(data)
        for state, clip in clips.items():
            back = bnk.decode_owner(check, check.action(state).leaves[0].owner, rig)
            if back.frames != clip.frames or sorted(back.bones) != sorted(clip.bones):
                raise SystemExit("%s did not read back" % state)
        banks.append((PARTNER_BANK, data, sorted(clips)))
        print("partner bank: %d clips (%d looping), %d bytes" % (len(clips), sum(s.endswith("_loop") for s in clips), len(data)))
        # root paths only for the cutscene partner: emotes stand where Isaac stands
        synced = {s: c for s, c in clips.items() if s.startswith("coop_partner_")}
        paths = bytearray(struct.pack("<4sII", b"PPTH", 1, len(synced)))
        for state, clip in sorted(synced.items()):
            rows = root_path(clip, rig, rig_data)
            paths += struct.pack("<II", bnk.sdbm(state), clip.frames) + struct.pack("<%df" % len(rows), *rows)
        (OUT / PATHS_FILE).write_bytes(bytes(paths))
        print("root paths: %d clips, %d bytes -> %s (install as randomizer\\%s)" % (len(synced), len(paths), OUT / PATHS_FILE, PATHS_FILE))

    if use_manifest:
        rows = [r for r in read_manifest(manifest_path) if r.get("library") == "1"]
        library = EMOTE_SOURCES / "library"
        jobs, loops, groups, seen = [], {}, [], set()
        missing = []
        for row in rows:
            group = []
            for state, looping in row_states(row):
                if state in seen or (state in {p.stem for p in partner}):
                    raise SystemExit("emotes.tsv: state %s twice" % state)
                if len(state) >= 64:
                    raise SystemExit("emotes.tsv: state %s is longer than 63 characters" % state)
                seen.add(state)
                path = library / (state + ".json")
                if not path.exists():
                    missing.append(state)
                    continue
                jobs.append((state, str(path), "segments"))
                loops[state] = looping
                group.append(state)
            if group:
                groups.append(group)
        if missing:
            raise SystemExit("emotes.tsv: %d clip(s) not converted yet, e.g. %s (run convert.py --manifest)" % (len(missing), ", ".join(missing[:5])))
        if len({bnk.sdbm(s) for s in seen}) != len(seen):
            raise SystemExit("emotes.tsv: two states share one hash")
        print("emotes: %d rows, %d clips, packing with %d worker(s)" % (len(rows), len(jobs), workers))
        packed = {}
        report = ["state\tframes\tbytes\tbytes_per_frame\tworst_cm\tbudget_mm\tmode\tbank"]
        for state, frames, stream, worst, budget, used, extras, mask in pack_all(jobs, workers):
            packed[state] = (frames, stream, worst, budget, used, extras, mask)
            if used != "segments":
                print("  %s: packed as %s (segments stayed over %.2f cm)" % (state, used, VERIFY_LIMIT_CM))
            if worst >= VERIFY_LIMIT_CM:
                raise SystemExit("%s: worst joint offset %.3f cm after packing" % (state, worst))
        bank_of, current, size, index = {}, [], 0, 1
        bank_lists = []
        for group in groups:
            cost = sum(len(packed[s][1]) + 0x80 + len(s) for s in group)
            if current and size + cost > BANK_LIMIT:
                bank_lists.append(current)
                current, size = [], 0
            current += group
            size += cost
        if current:
            bank_lists.append(current)
        frames_total = bytes_total = 0
        for i, states in enumerate(bank_lists, 1):
            name = EMOTE_BANK % i
            data = write_bank(name, states, packed, loops, rig)
            banks.append((name, data, sorted(states)))
            for s in states:
                bank_of[s] = name
            print("emote bank %s: %d clips (%d looping), %d bytes" % (name, len(states), sum(loops[s] for s in states), len(data)))
        for state in sorted(packed):
            frames, stream, worst, budget, used, _extras, _mask = packed[state]
            frames_total += frames
            bytes_total += len(stream)
            report.append("%s\t%d\t%d\t%.1f\t%.3f\t%.2f\t%s\t%s" % (state, frames, len(stream), len(stream) / frames, worst,
                                                                  budget * 1000, used, bank_of[state]))
        (OUT / "emote_report.tsv").write_text("\n".join(report) + "\n", encoding="utf-8", newline="\n")
        worst_all = max(p[2] for p in packed.values()) if packed else 0.0
        print("emotes: %d clips, %d frames, %.1f bytes per frame, worst joint offset %.3f cm, %d bank(s) %.2f MB"
              % (len(packed), frames_total, bytes_total / max(frames_total, 1), worst_all, len(bank_lists),
                 sum(len(b[1]) for b in banks if b[0].startswith("ds2coop_emotes_")) / 1048576.0))

    for folder in scenes:
        data = files["%s.bnk" % folder.name]
        bank = bnk.read_bank(data)
        edited = []
        for path in sorted(folder.glob("*.json")):
            action = path.stem
            leaves = bank.action(action).leaves
            if len(leaves) != 1:
                raise SystemExit("%s: %s has %d leaves; one per edited action" % (folder.name, action, len(leaves)))
            base = bnk.decode_owner(bank, leaves[0].owner, rig)
            clip = aj.document_to_clip(json.loads(path.read_text(encoding="utf-8")), rig, rig_data, base=base)
            data = bnk.replace_leaf(data, action, clip, rig, leaf_id=leaves[0].leaf_id)
            data = bnk.set_priority(data, action, 1)
            bank = bnk.read_bank(data)
            edited.append(action)
        if edited:
            banks.append(("ds2coop_" + folder.name, data, edited))
            print("scene bank %s: %s edited, %d bytes" % (folder.name, ", ".join(edited), len(data)))
    manifest = []
    for name, data, states in banks:
        (OUT / (name + ".bnk")).write_bytes(data)
        manifest.append({"name": name + ".bnk", "path": "ds2coop\\anims\\%s.bnk.win" % name, "file": "variants/build/anims/%s.bnk" % name,
                         "guid": ["%08X" % w for w in resource_guid(name)], "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                         "states": states})
    (OUT / "manifest.json").write_text(json.dumps(manifest, indent=1) + "\n", encoding="utf-8", newline="\n")
    print("%d bank(s) for the pool: %s" % (len(manifest), ", ".join(m["name"] for m in manifest) or "none"))


if __name__ == "__main__":
    main(sys.argv[1:])
