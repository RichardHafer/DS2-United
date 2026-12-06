"""Lying aim grid for two-handed guns: the coop_down_aim_grid_2h body with Dead Space 2's own rifle hold.

    python -I tools/build_aimgrid_rifle.py [--out variants/anims/partner/coop_down_aim_grid_2h_rifle.json]
                                           [--report frames.tsv] [--params cache.txt] [--no-tune]
    python -I tools/build_aimgrid_rifle.py --check <clip.json> [<clip.json> ...]

Inputs (all in the repo or extracted by the repo's tools):
  variants/anims/partner/coop_down_aim_grid_2h.json   the lying torso, legs and head, 441 frames
  variants/build/anims/retail/rifle.bnk               action rifle_s_aim_idle, frame 0: the hold
  variants/build/anims/retail/player.rcb              Isaac's rig
rifle.bnk is player_cct/player_bnk.str in ds2dat10\\global_assets (analysis/catalog/assets.jsonl);
build_anim_banks.retail_assets pulls it out of the game streams when it is not cached yet.
The same pose as JSON: python -I tools/ds2_anim_json.py export variants/build/anims/retail/rifle.bnk
variants/build/anims/retail/player.rcb rifle_s_aim_idle <out.json>.

Per grid frame (frame = pitch_row * 49 + yaw_col, same order as the 2h grid):
  1. The clavicle and shoulder blade subtrees take the DS2 locals (the hold relative to the chest);
     both clavicles then turn by half of the rotation from that barrel to the target.
  2. Target barrel = the 2h grid's own aim direction (shoulder midpoint to wrist midpoint, the
     k2h rule of src/coop_aimgrid.h). The gun frame is barrel = target, weapon +Y = model up.
  3. Gun position = shoulder midpoint + the DS2 stock offset, plus a tuned offset and cant.
     When a grip is out of reach the gun slides toward that shoulder.
  4. Two-bone IK puts both wrists exactly on the DS2 grips. The elbow swing about the
     shoulder-wrist axis and the forearm roll are searched together for the smallest wrist bend
     against the DS2 hold, with the elbow kept off the floor and the roll limited.
  5. If the muzzle would go below the floor estimate the barrel tilts up in 1 degree steps.
Tuning (step 3, off with --no-tune) searches cant (up to 30 deg) and gun offset (up to 15 cm per
axis) per frame for less wrist bend and more room between the rifle and the hips and legs, then
smooths them over the grid so that neighbouring frames stay close for SeekBlend. It runs in a
few worker processes at below normal priority, about a minute. --check prints the same
measurements for any 441-frame clip (e.g. an older version) without writing anything.

The barrel of the written clip (r_weapon +Z) is the k2hRifle table of src/coop_aimgrid.h;
tools/gen_aimgrid_table.py regenerates it.
"""
from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path

import numpy as np

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))
import ds2_anim_json as aj  # noqa: E402
import ds2_bnk as bnk  # noqa: E402

RETAIL = ROOT / "variants" / "build" / "anims" / "retail"
GRID_2H = ROOT / "variants" / "anims" / "partner" / "coop_down_aim_grid_2h.json"
OUT = ROOT / "variants" / "anims" / "partner" / "coop_down_aim_grid_2h_rifle.json"
SOURCE_ACTION = "rifle_s_aim_idle"
FRAMES = 441
GRID_YAW = [-180.0 + 7.5 * i for i in range(49)]
GRID_PITCH = [-45.0 + 11.25 * i for i in range(9)]
GUN_LEN_M = 0.65          # r_weapon to muzzle, about a Pulse Rifle
CLAV_SHARE = 0.5
REACH = 0.98              # of upper arm + forearm
ELBOW_FLOOR_M = 0.04      # elbows stay this far above the floor estimate
ROLL_LIMIT = 60.0         # forearm roll away from the DS2 twist, degrees
BODY_CLEAR_M = 0.12       # rifle to hip, knee and pelvis joints
LEG_CLEAR_M = 0.14        # rifle axis to the thigh and shin segments
CANT_LIMIT = 30.0
OFFSET_LIMIT_M = 0.15
BODY = ("m_pelvis", "m_lumbar", "m_thoracic", "l_hip", "r_hip", "l_knee", "r_knee", "l_ankle", "r_ankle", "l_ball", "r_ball")
CLEAR_JOINTS = ("m_pelvis", "m_lumbar", "m_thoracic", "l_hip", "r_hip", "l_knee", "r_knee", "l_ankle", "r_ankle", "l_ball", "r_ball")
LEG_SEGMENTS = (("l_hip", "l_knee"), ("l_knee", "l_ankle"), ("r_hip", "r_knee"), ("r_knee", "r_ankle"), ("m_pelvis", "l_hip"), ("m_pelvis", "r_hip"))


# ---------------------------------------------------------------- math

def unit(v):
    return v / np.linalg.norm(v)


def angle_deg(a, b):
    return float(np.degrees(np.arccos(np.clip(np.dot(unit(a), unit(b)), -1.0, 1.0))))


def qmat(q):
    w, x, y, z = q
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
                     [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
                     [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)]])


def axis_angle(axis, ang):
    axis = unit(axis)
    k = np.array([[0, -axis[2], axis[1]], [axis[2], 0, -axis[0]], [-axis[1], axis[0], 0]])
    return np.eye(3) + np.sin(ang) * k + (1 - np.cos(ang)) * k @ k


def axis_angles(axis, angs):
    """Stack of rotations about one axis."""
    axis = unit(axis)
    k = np.array([[0, -axis[2], axis[1]], [axis[2], 0, -axis[0]], [-axis[1], axis[0], 0]])
    s, c = np.sin(angs)[:, None, None], np.cos(angs)[:, None, None]
    return np.eye(3)[None] + s * k[None] + (1 - c) * (k @ k)[None]


def rot_angle(R):
    return float(np.degrees(np.arccos(np.clip((np.trace(R) - 1) / 2, -1, 1))))


def rot_between(a, b):
    a, b = unit(a), unit(b)
    v = np.cross(a, b)
    c = float(np.dot(a, b))
    if c < -0.999999:
        return axis_angle(unit(np.cross(a, [1, 0, 0]) if abs(a[0]) < 0.9 else np.cross(a, [0, 1, 0])), np.pi)
    vx = np.array([[0, -v[2], v[1]], [v[2], 0, -v[0]], [-v[1], v[0], 0]])
    return np.eye(3) + vx + vx @ vx / (1 + c)


def scaled(R, s):
    ang = np.radians(rot_angle(R))
    if ang < 1e-9:
        return np.eye(3)
    axis = np.array([R[2, 1] - R[1, 2], R[0, 2] - R[2, 0], R[1, 0] - R[0, 1]])
    if np.linalg.norm(axis) < 1e-9:
        w, v = np.linalg.eigh((R + R.T) / 2)
        axis = v[:, np.argmax(w)]
    return axis_angle(axis, ang * s)


def gun_frame(barrel, cant_deg=0.0):
    z = unit(barrel)
    up = np.array([0.0, 1.0, 0.0])
    y = up - z * np.dot(up, z)
    if np.linalg.norm(y) < 1e-4:
        y = np.array([0.0, 0.0, 1.0]) - z * z[2]
    y = unit(y)
    F = np.stack([np.cross(y, z), y, z], 1)
    return F if not cant_deg else axis_angle(z, np.radians(cant_deg)) @ F


def seg_dist(p, a, b):
    ab = b - a
    t = np.clip(np.dot(p - a, ab) / max(np.dot(ab, ab), 1e-12), 0, 1)
    return float(np.linalg.norm(p - (a + ab * t)))


# ---------------------------------------------------------------- rig and clips

class Rig:
    def __init__(self, data):
        self.data = data
        self.rig = bnk.read_rig(data)
        self.parents = list(self.rig.parents)
        self.hashes = list(self.rig.bone_hashes)
        self.n = len(self.parents)
        bind = aj.local_bind(self.rig)
        self.bind_R = np.array([qmat(q) for _t, q in bind])
        self.bind_T = np.array([t for t, _q in bind], float)
        self.scale = aj.rig_scale(data)
        self.by_hash = {h: i for i, h in enumerate(self.hashes)}

    def index(self, name):
        return self.by_hash[bnk.sdbm(name)]

    def subtree(self, i):
        out, stack = [], [i]
        while stack:
            b = stack.pop()
            out.append(b)
            stack.extend(c for c, p in enumerate(self.parents) if p == b)
        return out

    def ancestors(self, i):
        out = []
        while i >= 0:
            out.append(i)
            i = self.parents[i]
        return out[::-1]


def fk(rig, R, T):
    WR = np.empty_like(R)
    WT = np.empty_like(T)
    for i, p in enumerate(rig.parents):
        if p < 0:
            WR[i], WT[i] = R[i], T[i]
        else:
            WR[i] = WR[p] @ R[i]
            WT[i] = WR[p] @ T[i] + WT[p]
    return WR, WT


def fk_chain(rig, R, T, WR, WT, chain):
    """Recompute the world transforms of `chain` (topological order) in place."""
    for i in chain:
        p = rig.parents[i]
        WR[i] = WR[p] @ R[i]
        WT[i] = WR[p] @ T[i] + WT[p]


def doc_locals(rig, doc):
    """Per frame local (R, T) arrays of a ds2anim.v1 native document; missing bones keep bind."""
    frames = int(doc["frames"])
    R = np.repeat(rig.bind_R[None], frames, 0)
    T = np.repeat(rig.bind_T[None], frames, 0)
    for b in doc["bones"]:
        i = rig.by_hash[aj.bone_hash(b)]
        q = np.asarray(b["rotations"], float)
        q /= np.linalg.norm(q, axis=1, keepdims=True)
        w, x, y, z = q.T
        R[:, i] = np.stack([np.stack([1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)], -1),
                            np.stack([2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)], -1),
                            np.stack([2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)], -1)], -2)
        T[:, i] = np.asarray(b["translations"], float)
    return R, T


def clip_locals(rig, clip, frame):
    R, T = rig.bind_R.copy(), rig.bind_T.copy()
    for bone in clip.bones:
        t, q, _s = bnk.pose(clip, bone, frame)
        R[bone], T[bone] = qmat(q), t
    return R, T


def load_source(rig, action=SOURCE_ACTION, frame=0):
    sys.path.insert(0, str(TOOLS))
    import build_anim_banks as bab
    data = bab.retail_assets(["rifle.bnk"])["rifle.bnk"]
    bank = bnk.read_bank(data)
    clip = bnk.decode_owner(bank, bank.action(action).leaves[0].owner, rig.rig)
    return clip_locals(rig, clip, frame)


def aim_2h(rig, WT):
    """The k2h rule: shoulder midpoint to wrist midpoint."""
    ix = rig.index
    return unit((WT[ix("r_wrist")] + WT[ix("l_wrist")]) - (WT[ix("r_shoulder")] + WT[ix("l_shoulder")]))


def write_doc(path, grid, rig, frames_RT, source):
    bones = []
    for b in grid["bones"]:
        i = rig.by_hash[aj.bone_hash(b)]
        rots, trans, prev = [], [], None
        for R, T in frames_RT:
            q = np.array(aj._quaternion([list(r) for r in R[i]]))
            if prev is not None and np.dot(q, prev) < 0:
                q = -q
            prev = q
            rots.append([round(float(v), 8) for v in q])
            trans.append([round(float(v), 7) for v in T[i]])
        bones.append(dict(name=b["name"], hash=b["hash"], index=i, translations=trans, rotations=rots))
    doc = {k: v for k, v in grid.items() if k != "bones"}
    doc.update(frames=len(frames_RT), source=source, bones=bones)
    Path(path).write_bytes(json.dumps(doc, separators=(",", ":")).encode("utf-8"))


# ---------------------------------------------------------------- solver

class Solver:
    def __init__(self, rig, grid, SR, ST):
        self.rig, self.grid = rig, grid
        self.SR, self.ST = SR, ST
        ix = self.ix = {n: rig.index(n) for n in (
            "l_clav", "r_clav", "l_exeoshoulderblade", "r_exeoshoulderblade", "l_shoulder", "r_shoulder",
            "l_elbow", "r_elbow", "l_elbowtwist", "r_elbowtwist", "l_wrist", "r_wrist", "r_weapon") + BODY}
        self.graft = sorted(set(sum((rig.subtree(ix[n]) for n in ("l_clav", "r_clav", "l_exeoshoulderblade", "r_exeoshoulderblade")), [])))
        self.GR, self.GT = doc_locals(rig, grid)
        self.base_W = [fk(rig, self.GR[f], self.GT[f]) for f in range(FRAMES)]
        self.targets = np.array([aim_2h(rig, self.base_W[f][1]) for f in range(FRAMES)])
        chain = set()
        for n in ("l_wrist", "r_weapon"):
            chain.update(b for b in rig.ancestors(ix[n]) if b in self.graft)
        self.chain = sorted(chain, key=lambda b: len(rig.ancestors(b)))
        self.arm_chain = {s: [b for b in self.chain if b in set(rig.subtree(ix[s + "_shoulder"]))] for s in "lr"}
        WR, WT = fk(rig, SR, ST)
        G = WR[ix["r_weapon"]]
        mid = (WT[ix["l_shoulder"]] + WT[ix["r_shoulder"]]) / 2
        self.gun_off = G.T @ (WT[ix["r_weapon"]] - mid)
        self.grip = {s: (G.T @ WR[ix[s + "_wrist"]], G.T @ (WT[ix[s + "_wrist"]] - WT[ix["r_weapon"]])) for s in "lr"}
        self.elbow_in_gun = {s: G.T @ (WT[ix[s + "_elbow"]] - WT[ix["r_weapon"]]) for s in "lr"}
        self.hold_bend = {s: self._bend(WT, s) for s in "lr"}
        self.floor = []
        for f in range(FRAMES):
            WTb = self.base_W[f][1]
            self.floor.append(min(WTb[ix[b]][1] for b in BODY) - 0.05 / rig.scale)

    def _bend(self, WT, s):
        ix = self.ix
        a, b = WT[ix[s + "_shoulder"]] - WT[ix[s + "_elbow"]], WT[ix[s + "_wrist"]] - WT[ix[s + "_elbow"]]
        return 180 - angle_deg(a, b)

    def base(self, f):
        R, T = self.GR[f].copy(), self.GT[f].copy()
        R[self.graft], T[self.graft] = self.SR[self.graft], self.ST[self.graft]
        WR, WT = self.base_W[f][0].copy(), self.base_W[f][1].copy()
        fk_chain(self.rig, R, T, WR, WT, self.chain)
        return R, T, WR, WT

    def two_bone(self, R, T, WR, WT, side, goal_t, pole):
        rig, ix = self.rig, self.ix
        sh, el, wr = ix[side + "_shoulder"], ix[side + "_elbow"], ix[side + "_wrist"]
        chain = self.arm_chain[side]
        s, e, w = WT[sh], WT[el], WT[wr]
        a, b = np.linalg.norm(e - s), np.linalg.norm(w - e)
        d = np.clip(np.linalg.norm(goal_t - s), abs(a - b) + 1e-6, (a + b) * 0.9999)
        axis = np.cross(e - s, w - e)
        axis = unit(axis) if np.linalg.norm(axis) > 1e-6 else unit(np.cross(e - s, pole - s))
        cur = np.arccos(np.clip(np.dot(unit(s - e), unit(w - e)), -1, 1))
        new = np.arccos(np.clip((a * a + b * b - d * d) / (2 * a * b), -1, 1))
        R[el] = WR[rig.parents[el]].T @ axis_angle(axis, cur - new) @ WR[el]
        fk_chain(rig, R, T, WR, WT, chain)
        R[sh] = WR[rig.parents[sh]].T @ rot_between(WT[wr] - s, goal_t - s) @ WR[sh]
        fk_chain(rig, R, T, WR, WT, chain)
        n = unit(goal_t - s)
        pe = (WT[el] - s) - n * np.dot(WT[el] - s, n)
        pp = (pole - s) - n * np.dot(pole - s, n)
        if np.linalg.norm(pe) > 1e-6 and np.linalg.norm(pp) > 1e-6:
            ang = np.arctan2(np.dot(np.cross(pe, pp), n), np.dot(pe, pp))
            R[sh] = WR[rig.parents[sh]].T @ axis_angle(n, ang) @ WR[sh]
            fk_chain(rig, R, T, WR, WT, chain)

    def swing_and_roll(self, R, T, WR, WT, side, goal_R, floor_y, pole):
        """Elbow swing phi about the shoulder-wrist axis and forearm roll rho, searched together
        for the smallest wrist bend; returns (wrist deviation, phi, rho, elbow height margin)."""
        rig, ix = self.rig, self.ix
        sh, el, tw, wr = (ix[side + n] for n in ("_shoulder", "_elbow", "_elbowtwist", "_wrist"))
        chain = self.arm_chain[side]
        s, e, w = WT[sh], WT[el], WT[wr]
        n = unit(w - s)
        a0 = unit(w - e)
        phis = np.radians(np.arange(-180.0, 180.0, 4.0))
        rhos = np.radians(np.arange(-ROLL_LIMIT, ROLL_LIMIT + 0.1, 3.0))
        Rn = axis_angles(n, phis)                       # (P,3,3)
        Ra = axis_angles(a0, rhos)                      # (Q,3,3)
        elbows = s[None] + np.einsum("pij,j->pi", Rn, e - s)
        ok = elbows[:, 1] >= floor_y
        # wrist local = WR_tw0^T Ra^T Rn^T goal; compare with the DS2 local
        A = self.SR[wr].T @ WR[tw].T                    # (3,3)
        B = Rn.transpose(0, 2, 1) @ goal_R              # Rn^T goal  (P,3,3)
        AR = A[None] @ Ra.transpose(0, 2, 1)            # A Ra^T     (Q,3,3)
        tr = np.clip((np.einsum("qij,pji->pq", AR, B, optimize=True) - 1) / 2, -1, 1)
        dev = np.degrees(np.arccos(tr))
        # keep near the pole swing and a small roll so poses stay continuous and natural
        pe = (e - s) - n * np.dot(e - s, n)
        pp = (pole - s) - n * np.dot(pole - s, n)
        pole_phi = np.arctan2(np.dot(np.cross(pe, pp), n), np.dot(pe, pp)) if np.linalg.norm(pp) > 1e-6 else 0.0
        dphi = np.degrees(np.abs((phis - pole_phi + np.pi) % (2 * np.pi) - np.pi))
        cost = dev + 0.08 * dphi[:, None] + 0.05 * np.abs(np.degrees(rhos))[None]
        if ok.any():
            cost = np.where(ok[:, None], cost, 1e6)
        else:
            cost = cost - 1e3 * elbows[:, 1:2]          # cannot clear: highest elbow
        p, q = np.unravel_index(np.argmin(cost), cost.shape)
        phi, rho = phis[p], rhos[q]
        R[sh] = WR[rig.parents[sh]].T @ axis_angle(n, phi) @ WR[sh]
        fk_chain(rig, R, T, WR, WT, chain)
        axis = unit(WT[wr] - WT[el])
        half = axis_angle(axis, rho / 2)
        tw_goal = axis_angle(axis, rho) @ WR[tw]
        R[el] = WR[rig.parents[el]].T @ half @ WR[el]
        fk_chain(rig, R, T, WR, WT, chain)
        R[tw] = WR[rig.parents[tw]].T @ tw_goal
        fk_chain(rig, R, T, WR, WT, chain)
        R[wr] = WR[rig.parents[wr]].T @ goal_R
        fk_chain(rig, R, T, WR, WT, chain)
        return float(dev[p, q]), float(np.degrees(phi)), float(np.degrees(rho)), float(elbows[p, 1] - floor_y)

    def solve(self, f, cant=0.0, offset=(0.0, 0.0, 0.0)):
        rig, ix = self.rig, self.ix
        target = self.targets[f]
        R, T, WR, WT = self.base(f)
        graft_err = angle_deg(WR[ix["r_weapon"]][:, 2], target)
        C = scaled(rot_between(WR[ix["r_weapon"]][:, 2], target), CLAV_SHARE)
        for c in ("l_clav", "r_clav"):
            i = ix[c]
            R[i] = WR[rig.parents[i]].T @ C @ WR[i]
        fk_chain(rig, R, T, WR, WT, self.chain)
        mid = (WT[ix["l_shoulder"]] + WT[ix["r_shoulder"]]) / 2
        floor = self.floor[f]
        off = np.asarray(offset, float) / rig.scale
        L = GUN_LEN_M / rig.scale
        F = gun_frame(target, cant)
        pos = mid + F @ (self.gun_off + off)
        raised = 0
        while (pos + F[:, 2] * L)[1] < floor + 0.03 / rig.scale and raised < 60:
            side = np.cross(F[:, 2], [0.0, 1.0, 0.0])
            if np.linalg.norm(side) < 1e-6:
                break
            a = axis_angle(side, np.radians(1.0)) @ F[:, 2]
            b = axis_angle(side, np.radians(-1.0)) @ F[:, 2]
            F = gun_frame(a if a[1] > b[1] else b, cant)
            pos = mid + F @ (self.gun_off + off)
            raised += 1
        reach = {}
        for s in "lr":
            reach[s] = REACH * (np.linalg.norm(WT[ix[s + "_elbow"]] - WT[ix[s + "_shoulder"]]) +
                                np.linalg.norm(WT[ix[s + "_wrist"]] - WT[ix[s + "_elbow"]]))
        slide = 0.0
        for _ in range(20):
            moved = False
            for s in "lr":
                sh = WT[ix[s + "_shoulder"]]
                g = pos + F @ self.grip[s][1]
                d = np.linalg.norm(g - sh)
                if d > reach[s]:
                    step = (d - reach[s]) * unit(sh - g)
                    pos, slide, moved = pos + step, slide + np.linalg.norm(step), True
            if not moved:
                break
        info = dict(frame=f, yaw=GRID_YAW[f % 49], pitch=GRID_PITCH[f // 49], graft_err_deg=graft_err,
                    muzzle_raise_deg=float(raised), slide_m=slide * rig.scale, cant_deg=cant,
                    offset_m=[float(v) for v in offset])
        for s in "rl":
            pole = pos + F @ self.elbow_in_gun[s]
            goal_t, goal_R = pos + F @ self.grip[s][1], F @ self.grip[s][0]
            self.two_bone(R, T, WR, WT, s, goal_t, pole)
            dev, phi, rho, margin = self.swing_and_roll(R, T, WR, WT, s, goal_R, floor + ELBOW_FLOOR_M / rig.scale, pole)
            info.update({s + "_wrist_dev_deg": dev, s + "_swing_deg": phi, s + "_roll_deg": rho,
                         s + "_miss_mm": float(np.linalg.norm(WT[ix[s + "_wrist"]] - goal_t) * rig.scale * 1000),
                         s + "_elbow_bend": self._bend(WT, s)})
        info["barrel"] = WR[ix["r_weapon"]][:, 2].copy()
        info["final_err_deg"] = angle_deg(info["barrel"], F[:, 2])
        info["vs_k2h_deg"] = angle_deg(info["barrel"], target)
        return R, T, WR, WT, info


# ---------------------------------------------------------------- checks

def measure(solver, f, R, WR, WT):
    """Checks of one finished frame, the same for any clip (prototype or this tool)."""
    rig, ix, sc = solver.rig, solver.ix, solver.rig.scale
    GT = solver.base_W[f][1]
    floor = solver.floor[f] * sc
    barrel = unit(WR[ix["r_weapon"]][:, 2])
    gun0 = WT[ix["r_weapon"]] * sc
    seg = [gun0 + barrel * GUN_LEN_M * t for t in np.linspace(0.15, 1.0, 12)]
    joint_clear = min((float(np.linalg.norm(p - GT[ix[n]] * sc)), n) for p in seg for n in CLEAR_JOINTS)
    leg_clear = min((seg_dist(p, GT[ix[a]] * sc, GT[ix[b]] * sc), a + "-" + b) for p in seg for a, b in LEG_SEGMENTS)
    pts = {"muzzle": gun0 + barrel * GUN_LEN_M, "r_weapon": gun0}
    for n in ("l_wrist", "l_elbow", "r_wrist", "r_elbow"):
        pts[n] = WT[ix[n]] * sc
    low = min(pts, key=lambda k: pts[k][1])
    out = dict(frame=f, barrel=barrel, joint_clear_m=joint_clear[0], joint_nearest=joint_clear[1],
               leg_clear_m=leg_clear[0], leg_nearest=leg_clear[1], lowest=low, lowest_above_floor_m=float(pts[low][1] - floor),
               vs_k2h_deg=angle_deg(barrel, solver.targets[f]), gun_pos=gun0)
    for s in "lr":
        out[s + "_wrist_dev_deg"] = rot_angle(solver.SR[ix[s + "_wrist"]].T @ R[ix[s + "_wrist"]])
        out[s + "_elbow_bend"] = solver._bend(WT, s)
        grip_R, grip_t = solver.grip[s]
        G, g = WR[ix["r_weapon"]], WT[ix["r_weapon"]]
        out[s + "_miss_mm"] = float(np.linalg.norm(WT[ix[s + "_wrist"]] - (g + G @ grip_t)) * sc * 1000)
    return out


def neighbour_steps(rig, solver, worlds):
    """Joint movement between grid neighbours (yaw and pitch) for the arm and gun joints, cm."""
    names = ("l_elbow", "r_elbow", "l_wrist", "r_wrist", "r_weapon")
    P = np.array([[w[1][solver.ix[n]] for n in names] for w in worlds]) * rig.scale * 100
    yaw = [np.linalg.norm(P[r * 49 + c + 1] - P[r * 49 + c], axis=1).max() for r in range(9) for c in range(48)]
    pitch = [np.linalg.norm(P[(r + 1) * 49 + c] - P[r * 49 + c], axis=1).max() for r in range(8) for c in range(49)]
    return np.array(yaw), np.array(pitch)


def summary(rows, steps, title):
    lines = [title]

    def stat(key, label=None):
        v = np.array([r[key] for r in rows], float)
        lines.append("  %-24s mean %7.3f  median %7.3f  p90 %7.3f  max %7.3f  min %7.3f" % (
            label or key, v.mean(), np.median(v), np.percentile(v, 90), v.max(), v.min()))

    for k in ("vs_k2h_deg", "r_wrist_dev_deg", "l_wrist_dev_deg", "r_elbow_bend", "l_elbow_bend", "r_miss_mm", "l_miss_mm",
              "joint_clear_m", "leg_clear_m", "lowest_above_floor_m"):
        stat(k)
    jc = [r for r in rows if r["joint_clear_m"] < BODY_CLEAR_M]
    lc = [r for r in rows if r["leg_clear_m"] < LEG_CLEAR_M]
    lines.append("  rifle within %.2f m of a hip/knee/pelvis joint: %d frames %s" % (
        BODY_CLEAR_M, len(jc), sorted({r["joint_nearest"] for r in jc})))
    lines.append("  rifle axis within %.2f m of a leg segment: %d frames" % (LEG_CLEAR_M, len(lc)))
    lines.append("  below the floor estimate: %d frames" % sum(r["lowest_above_floor_m"] < 0 for r in rows))
    lines.append("  wrist deviation over 45 deg: right %d, left %d frames" % (
        sum(r["r_wrist_dev_deg"] > 45 for r in rows), sum(r["l_wrist_dev_deg"] > 45 for r in rows)))
    lines.append("  grip within 1 mm: %d/%d" % (sum(r["r_miss_mm"] <= 1 and r["l_miss_mm"] <= 1 for r in rows), len(rows)))
    if steps is not None:
        y, p = steps
        lines.append("  neighbour step (arm and gun joints) yaw: median %.1f p99 %.1f max %.1f cm; pitch: median %.1f p99 %.1f max %.1f cm" % (
            np.median(y), np.percentile(y, 99), y.max(), np.median(p), np.percentile(p, 99), p.max()))
    return "\n".join(lines)


def check_clip(solver, path):
    doc = json.loads(Path(path).read_text(encoding="utf-8"))
    if int(doc["frames"]) != FRAMES:
        raise SystemExit("%s has %d frames, the grid has %d" % (path, doc["frames"], FRAMES))
    R, T = doc_locals(solver.rig, doc)
    rows, worlds = [], []
    for f in range(FRAMES):
        WR, WT = fk(solver.rig, R[f], T[f])
        worlds.append((WR, WT))
        rows.append(measure(solver, f, R[f], WR, WT))
    return rows, neighbour_steps(solver.rig, solver, worlds)


# ---------------------------------------------------------------- tuning

def tune_cost(solver, f, x, anchor=None):
    cant, off = x[0], np.asarray(x[1:], float)
    R, T, WR, WT, info = solver.solve(f, cant, off)
    m = measure(solver, f, R, WR, WT)
    cost = info["r_wrist_dev_deg"] + info["l_wrist_dev_deg"]
    cost += 0.25 * abs(cant) + 60.0 * float(np.linalg.norm(off))          # stay close to the DS2 look
    cost += 400.0 * max(0.0, BODY_CLEAR_M + 0.02 - m["joint_clear_m"])    # 4 deg per cm inside the margin
    cost += 400.0 * max(0.0, LEG_CLEAR_M + 0.02 - m["leg_clear_m"])
    cost += 2.0 * info["muzzle_raise_deg"] + 30.0 * info["slide_m"]
    if anchor is not None:                                                 # continuity with the smoothed field
        d = (np.asarray(x, float) - anchor) / TUNE_SCALE
        cost += 2.0 * float(np.dot(d, d))
    return cost


TUNE_SCALE = np.array([5.0, 0.02, 0.02, 0.02])     # 5 deg of cant ~ 2 cm of offset
TUNE_LIMITS = None
_worker_solver = None


def _limits():
    lim = np.array([CANT_LIMIT, OFFSET_LIMIT_M, OFFSET_LIMIT_M, OFFSET_LIMIT_M])
    return list(zip(-lim, lim))


def _tune_init(grid_path, source_frame):
    global _worker_solver
    try:
        import ctypes
        ctypes.windll.kernel32.SetPriorityClass(ctypes.windll.kernel32.GetCurrentProcess(), 0x4000)   # below normal
    except Exception:
        pass
    rig = Rig((RETAIL / "player.rcb").read_bytes())
    grid = json.loads(Path(grid_path).read_text(encoding="utf-8"))
    _worker_solver = Solver(rig, grid, *load_source(rig, SOURCE_ACTION, source_frame))


def _tune_frame(job):
    from scipy.optimize import minimize
    f, start, anchor = job
    s = _worker_solver
    if start is None:
        cands = [np.array([c, 0.0, u, 0.0]) for c in (-30.0, -15.0, 0.0, 15.0, 30.0) for u in (0.0, 0.05, 0.1)]
        start = min(cands, key=lambda x: tune_cost(s, f, x))
    fun = lambda x: tune_cost(s, f, np.clip(x * TUNE_SCALE, [l for l, _ in _limits()], [h for _, h in _limits()]), anchor)
    res = minimize(fun, start / TUNE_SCALE, method="Powell", options={"maxfev": 160 if anchor is None else 80, "xtol": 0.05, "ftol": 0.01})
    x = np.clip(res.x * TUNE_SCALE, [l for l, _ in _limits()], [h for _, h in _limits()])
    return f, x


def smooth_params(params, sigma=(0.8, 1.2)):
    """Gaussian over the grid; yaw wraps (-180 and +180 are the same column)."""
    from scipy.ndimage import gaussian_filter
    grid = params.reshape(9, 49, -1)
    wrapped = np.concatenate([grid[:, -9:-1], grid, grid[:, 1:9]], 1)
    out = np.stack([gaussian_filter(wrapped[..., k], sigma=sigma, mode="nearest") for k in range(grid.shape[2])], -1)[:, 8:-8]
    out[:, 48] = out[:, 0]
    return out.reshape(params.shape)


def tune(grid_path, source_frame, workers, log=print):
    """Per frame: coarse start, Powell search; then the field is smoothed and every frame is
    searched again near the smoothed value so that grid neighbours stay close."""
    from multiprocessing import Pool
    with Pool(workers, initializer=_tune_init, initargs=(str(grid_path), source_frame)) as pool:
        raw = np.zeros((FRAMES, 4))
        for f, x in pool.imap_unordered(_tune_frame, [(f, None, None) for f in range(FRAMES)], chunksize=4):
            raw[f] = x
        log("  pass 1 done (independent frames)")
        anchor = smooth_params(raw)
        refined = np.zeros((FRAMES, 4))
        for f, x in pool.imap_unordered(_tune_frame, [(f, anchor[f], anchor[f]) for f in range(FRAMES)], chunksize=4):
            refined[f] = x
        log("  pass 2 done (near the smoothed field)")
    final = smooth_params(refined, sigma=(0.5, 0.7))
    return raw, final


# ---------------------------------------------------------------- main

def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--grid", type=Path, default=GRID_2H)
    ap.add_argument("--out", type=Path, default=OUT)
    ap.add_argument("--report", type=Path, help="per-frame TSV of the checks")
    ap.add_argument("--params", type=Path, help="cache of the tuned per-frame cant/offset (reused when present)")
    ap.add_argument("--no-tune", action="store_true")
    ap.add_argument("--check", type=Path, nargs="*", help="only measure existing clips")
    ap.add_argument("--source-frame", type=int, default=0)
    args = ap.parse_args(argv)

    rig = Rig((RETAIL / "player.rcb").read_bytes() if (RETAIL / "player.rcb").exists() else _rig_bytes())
    grid = json.loads(args.grid.read_text(encoding="utf-8"))
    if int(grid["frames"]) != FRAMES:
        raise SystemExit("%s has %d frames, expected %d" % (args.grid, grid["frames"], FRAMES))
    SR, ST = load_source(rig, SOURCE_ACTION, args.source_frame)
    solver = Solver(rig, grid, SR, ST)
    print("DS2 hold (%s frame %d): elbow bend right %.1f, left %.1f deg" % (SOURCE_ACTION, args.source_frame, solver.hold_bend["r"], solver.hold_bend["l"]))
    if args.check is not None:
        for path in args.check:
            rows, steps = check_clip(solver, path)
            print(summary(rows, steps, str(path)))
        return 0

    if args.no_tune:
        params = np.zeros((FRAMES, 4))
    elif args.params and args.params.exists():
        params = np.loadtxt(args.params).reshape(FRAMES, 4)
        print("tuning from %s" % args.params)
    else:
        workers = max(1, min(6, (os.cpu_count() or 2) // 2))
        print("tuning cant and gun offset per frame (%d workers)" % workers)
        _raw, params = tune(args.grid, args.source_frame, workers)
        if args.params:
            args.params.write_bytes(("\n".join("%.5f %.5f %.5f %.5f" % tuple(p) for p in params) + "\n").encode())
    frames_RT, infos, rows, worlds = [], [], [], []
    for f in range(FRAMES):
        R, T, WR, WT, info = solver.solve(f, params[f, 0], params[f, 1:])
        frames_RT.append((R, T))
        infos.append(info)
        worlds.append((WR, WT))
        rows.append(measure(solver, f, R, WR, WT))
    print(summary(rows, neighbour_steps(rig, solver, worlds), "built clip (before writing)"))
    print("  muzzle raised in %d frames (max %d deg), grip slide in %d frames (max %.3f m)" % (
        sum(i["muzzle_raise_deg"] > 0 for i in infos), max(i["muzzle_raise_deg"] for i in infos),
        sum(i["slide_m"] > 1e-4 for i in infos), max(i["slide_m"] for i in infos)))
    print("  cant mean |%.1f| max |%.1f| deg, offset mean %.3f max %.3f m, roll r/l mean |%.0f|/|%.0f| deg" % (
        np.abs(params[:, 0]).mean(), np.abs(params[:, 0]).max(), np.linalg.norm(params[:, 1:], axis=1).mean(),
        np.linalg.norm(params[:, 1:], axis=1).max(), np.mean([abs(i["r_roll_deg"]) for i in infos]),
        np.mean([abs(i["l_roll_deg"]) for i in infos])))
    source = "%s + DS2 %s hold (tools/build_aimgrid_rifle.py%s)" % (grid.get("source", args.grid.stem), SOURCE_ACTION, ", untuned" if args.no_tune else "")
    write_doc(args.out, grid, rig, frames_RT, source)
    print("wrote %s (%d frames)" % (args.out, FRAMES))
    if args.report:
        keys = ("frame", "yaw", "pitch", "vs_k2h_deg", "muzzle_raise_deg", "r_wrist_dev_deg", "l_wrist_dev_deg", "r_elbow_bend",
                "l_elbow_bend", "r_roll_deg", "l_roll_deg", "slide_m", "cant_deg", "joint_clear_m", "leg_clear_m", "lowest_above_floor_m")
        out = ["\t".join(keys)]
        for info, row in zip(infos, rows):
            merged = dict(info, **{k: row[k] for k in ("joint_clear_m", "leg_clear_m", "lowest_above_floor_m", "vs_k2h_deg")})
            out.append("\t".join(("%.3f" % merged[k]) if isinstance(merged[k], float) else str(merged[k]) for k in keys))
        args.report.write_bytes(("\n".join(out) + "\n").encode())
        print("wrote %s" % args.report)
    return 0


def _rig_bytes():
    import build_anim_banks as bab
    return bab.retail_assets([bab.RIG[0]])[bab.RIG[0]]


if __name__ == "__main__":
    sys.exit(main())
