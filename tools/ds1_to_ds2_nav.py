"""Dead Space 2 (PC) NavPower nav collections for Dead Space 1 zones, generated from the zone collision.

DS1 has no NavPower data (its AI walks an authored waypoint Graph), so the mesh is built here from the walkable
collision, the way NavPower's own builder would, with the retail DS2 build parameters: agent radius 0.5 m,
height 1.6 m, voxel 0.15 m.

Format: the DS2 NAV layout (analysis/NAVPOWER_FORMAT_2026-10-20.md) is the DS3 one with older versions, so the
reader, writer and KD tree builder of tools/ds3_navpower.py are reused; 815 retail DS2 payloads rebuild byte for
byte through them, KD tree, bbox and checksum recomputed. Differences to DS3 that this tool applies:
  NavSet and NavGraph version 0x1B (DS3 0x22), NavGraphHeader +0x3C is 0 (DS3 up axis 1), same 252-byte pad;
  area flags0 = edges | island 0xFFFF << 7, flags1 = 0x1100 | bit 26 on areas with a portal edge,
  flags2 = basis vertex << 24; edge cost ceil(1000 x centre distance) on linked edges, as in DS3.

Mesh generation (world space, Y up, DS1 coordinates unchanged unless --translate):
  1. every collision triangle of the zone and of the zones around it (context, so seams are not eroded);
  2. floor candidates per grid cell from near-horizontal triangles, refused when any surface sits between
     climb and agent height above them;
  3. cells link to neighbours within the climb height; erosion keeps cells at least the agent radius away
     from any missing or blocked cell;
  4. only cells on this zone's own floor are output; at a seam with another zone the last row is dropped on
     both sides (a 2-cell gap, inside the 2.0 m join distance) and the facing edges become portal edges;
  5. regions without a DS1 waypoint are dropped (tops of crates and ceilings), unless --keep-all;
  6. cell quads share corners, so the mesh is conforming; neighbouring quads merge into convex polygons.

  python -I tools/ds1_to_ds2_nav.py zone DS1_ZONE.str OUT_DIR [--cell 0.25] [--translate X Y Z]
  python -I tools/ds1_to_ds2_nav.py chapter DS1_LEVEL_DIR OUT_ROOT [--zones a b ...] [--collision]
  python -I tools/ds1_to_ds2_nav.py check NAV...            DS2 rules on a collection
  python -I tools/ds1_to_ds2_nav.py rebuild-retail DIR      rebuild retail DS2 graphs from their polygons

Never writes into a game folder.
"""
import argparse
import hashlib
import json
import math
import re
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
ROOT = REPO.parent
sys.path[:0] = [str(HERE), str(ROOT / "tools"), str(REPO / "dist" / "NecroPlayable_Kit" / "modding_tools")]

import ds1_havok as hk  # noqa: E402
import ds3_navpower as nv  # noqa: E402
import ds1_to_ds2_collision as col  # noqa: E402

DS2_VERSION = 0x1B
FLAGS0_ISLAND = 0xFFFF << 7
FLAGS1_COSTS = 0x1100
FLAGS1_PORTAL = 1 << 26
AGENT_RADIUS, AGENT_HEIGHT, CLIMB = 0.5, 1.6, 0.3
WALKABLE_NY = math.cos(math.radians(46))
# retail DS2 areas have at most 18 edges; the format allows 127, the runtime is untested beyond retail sizes
MAX_AREA_EDGES = 16
MIN_REGION_M2 = 4.0
VENT_GRAPH = 0x100          # DS1 graph mask bit of vent networks; vents are not NavPower floor


def log(msg, *args):
    print("[ds1_to_ds2_nav] " + (msg % args if args else msg), flush=True)


# ---------------------------------------------------------------- DS1 input

def zone_triangles(stream):
    """World triangles (n, 3, 3) of a DS1 zone's collision; convex pieces are triangulated."""
    out = []
    for meta, data in col.zone_collision_assets(stream):
        for b in col.ds1_bodies(data):
            v, t = b["verts"], b["tris"]
            if len(t):
                out.append(v[t])
            for s in b["convex"]:
                m = hk.shape_mesh(s)
                if m is not None:
                    out.append(m[0][m[1]])
    return np.concatenate(out).astype(np.float64) if out else np.zeros((0, 3, 3))


def zone_waypoints(stream):
    import ds1_nav_graph as dg
    pts, edges = [], []
    for meta, data in col.str_assets(stream, lambda m: m["type"] == "Graph"):
        g = dg.read_graph(data)
        if g["mask"] & VENT_GRAPH:
            continue
        base = len(pts)
        p = dg.node_positions(g)
        pts += [tuple(map(float, x)) for x in p]
        for i, n in enumerate(g["nodes"]):
            for e in n["edges"]:
                edges.append((base + i, base + e["to"]))
    return np.array(pts, np.float64).reshape(-1, 3), edges


def load_zone(stream, cache_dir=None):
    """Triangles and waypoints of a zone, cached by the stream's size and date."""
    stream = Path(stream)
    if cache_dir:
        st = stream.stat()
        key = hashlib.sha1(("%s|%d|%d|v3" % (stream, st.st_size, st.st_mtime_ns)).encode()).hexdigest()[:16]
        f = Path(cache_dir) / ("%s_%s.npz" % (stream.stem, key))
        if f.exists():
            z = np.load(f)
            return {"tris": z["tris"], "nodes": z["nodes"], "edges": [tuple(e) for e in z["edges"]]}
    tris = zone_triangles(stream)
    nodes, edges = zone_waypoints(stream)
    if cache_dir:
        Path(cache_dir).mkdir(parents=True, exist_ok=True)
        np.savez(f, tris=tris, nodes=nodes, edges=np.array(edges, np.int64).reshape(-1, 2))
    return {"tris": tris, "nodes": nodes, "edges": edges}


# ---------------------------------------------------------------- heightfield

def floor_hits(tris, owner, cell):
    """(ix, iz, y, owner) of every cell centre lying on a near-horizontal triangle."""
    out = []
    v0, v1, v2 = tris[:, 0], tris[:, 1], tris[:, 2]
    n = np.cross(v1 - v0, v2 - v0)
    ln = np.linalg.norm(n, axis=1)
    ok = (ln > 1e-9) & (np.abs(n[:, 1]) >= WALKABLE_NY * np.maximum(ln, 1e-12))
    for i in np.nonzero(ok)[0]:
        t = tris[i]
        x0, z0 = t[:, 0].min(), t[:, 2].min()
        x1, z1 = t[:, 0].max(), t[:, 2].max()
        ixs = np.arange(math.ceil(x0 / cell - 0.5), math.floor(x1 / cell - 0.5) + 1)
        izs = np.arange(math.ceil(z0 / cell - 0.5), math.floor(z1 / cell - 0.5) + 1)
        if not len(ixs) or not len(izs):
            continue
        gx, gz = np.meshgrid((ixs + 0.5) * cell, (izs + 0.5) * cell, indexing="ij")
        px, pz = gx.ravel(), gz.ravel()
        a, b, c = t[0], t[1], t[2]
        d = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2])
        if abs(d) < 1e-12:
            continue
        l1 = ((b[2] - c[2]) * (px - c[0]) + (c[0] - b[0]) * (pz - c[2])) / d
        l2 = ((c[2] - a[2]) * (px - c[0]) + (a[0] - c[0]) * (pz - c[2])) / d
        l3 = 1 - l1 - l2
        inside = (l1 >= -1e-6) & (l2 >= -1e-6) & (l3 >= -1e-6)
        if not inside.any():
            continue
        y = l1 * a[1] + l2 * b[1] + l3 * c[1]
        sel = np.nonzero(inside)[0]
        ii = np.round(px[sel] / cell - 0.5).astype(np.int64)
        kk = np.round(pz[sel] / cell - 0.5).astype(np.int64)
        out.append(np.stack([ii, kk, y[sel], np.full(len(sel), owner[i])], 1))
    return np.concatenate(out) if out else np.zeros((0, 4))


def surface_samples(tris, cell):
    """Points spread over every triangle (spacing half a cell) as sorted keys for the head room test."""
    step = cell * 0.5
    keys, ys = [], []
    e = np.stack([np.linalg.norm(tris[:, 1] - tris[:, 0], axis=1), np.linalg.norm(tris[:, 2] - tris[:, 1], axis=1),
                  np.linalg.norm(tris[:, 0] - tris[:, 2], axis=1)], 1).max(1)
    cache = {}
    for i, t in enumerate(tris):
        n = max(1, int(math.ceil(e[i] / step)))
        if n not in cache:
            ij = np.array([(a, b) for a in range(n + 1) for b in range(n + 1 - a)], np.float64) / n
            cache[n] = ij
        ij = cache[n]
        p = t[0] + ij[:, :1] * (t[1] - t[0]) + ij[:, 1:] * (t[2] - t[0])
        ix = np.floor(p[:, 0] / cell).astype(np.int64)
        iz = np.floor(p[:, 2] / cell).astype(np.int64)
        keys.append(cell_key(ix, iz))
        ys.append(p[:, 1])
    k = np.concatenate(keys) if keys else np.zeros(0, np.int64)
    y = np.concatenate(ys) if ys else np.zeros(0)
    comp = k.astype(np.float64) * 1e4 + (y + 5000.0)
    comp.sort()
    return comp


def cell_key(ix, iz):
    return (np.asarray(ix, np.int64) + 50000) * 100000 + (np.asarray(iz, np.int64) + 50000)


def head_room_blocked(hits, comp):
    k = cell_key(hits[:, 0].astype(np.int64), hits[:, 1].astype(np.int64)).astype(np.float64) * 1e4
    lo = np.searchsorted(comp, k + hits[:, 2] + CLIMB + 5000.0)
    hi = np.searchsorted(comp, k + hits[:, 2] + AGENT_HEIGHT + 5000.0)
    return hi > lo


# ---------------------------------------------------------------- cells

class Cells:
    """Open floor cells: ix, iz, y, owner, plus links to the 8 neighbours within the climb height."""

    def __init__(self, hits, prefer):
        # one candidate per distinct floor height in a cell; a shared floor goes to the preferred owner
        order = np.lexsort((hits[:, 2], hits[:, 1], hits[:, 0]))
        hits = hits[order]
        rows = []
        for h in hits:
            if rows and rows[-1][0] == h[0] and rows[-1][1] == h[1] and abs(rows[-1][2] - h[2]) <= CLIMB:
                if prefer(int(h[3]), rows[-1][3], h):
                    rows[-1][3] = int(h[3])
                rows[-1][2] = max(rows[-1][2], h[2])
                continue
            rows.append([int(h[0]), int(h[1]), float(h[2]), int(h[3])])
        self.ix = np.array([r[0] for r in rows], np.int64)
        self.iz = np.array([r[1] for r in rows], np.int64)
        # heights on a 5 mm grid, so flat floors give identical corners
        self.y = np.round(np.array([r[2] for r in rows], np.float64) / 0.005) * 0.005
        self.owner = np.array([r[3] for r in rows], np.int64)
        self.at = defaultdict(list)
        for i, r in enumerate(rows):
            self.at[(r[0], r[1])].append(i)
        self.nb = [[None] * 8 for _ in rows]
        for i, r in enumerate(rows):
            for d, (dx, dz) in enumerate(DIRS8):
                best = None
                for j in self.at.get((r[0] + dx, r[1] + dz), ()):
                    dy = abs(self.y[j] - r[2])
                    if dy <= CLIMB and (best is None or dy < abs(self.y[best] - r[2])):
                        best = j
                self.nb[i][d] = best

    def __len__(self):
        return len(self.y)


DIRS8 = [(1, 0), (0, 1), (-1, 0), (0, -1), (1, 1), (-1, 1), (-1, -1), (1, -1)]


def erode(cells, alive, radius_cells):
    """Distance in cells (8-neighbour chamfer) from any open cell to the nearest missing neighbour."""
    import heapq
    n = len(cells)
    dist = np.full(n, np.inf)
    heap = []
    for i in range(n):
        if not alive[i]:
            continue
        if any(j is None or not alive[j] for j in cells.nb[i]):
            dist[i] = 1.0
            heap.append((1.0, i))
    heapq.heapify(heap)
    while heap:
        d, i = heapq.heappop(heap)
        if d > dist[i] or d > radius_cells + 2:
            continue
        for k, j in enumerate(cells.nb[i]):
            if j is None or not alive[j]:
                continue
            nd = d + (1.0 if k < 4 else math.sqrt(2))
            if nd < dist[j]:
                dist[j] = nd
                heapq.heappush(heap, (nd, j))
    return dist


def components(cells, keep, owner=None):
    """Connected regions over 4-neighbour links; with owner, links stay inside one zone."""
    comp = np.full(len(cells), -1, np.int64)
    c = 0
    for s in range(len(cells)):
        if not keep[s] or comp[s] >= 0:
            continue
        comp[s] = c
        stack = [s]
        while stack:
            i = stack.pop()
            for j in cells.nb[i][:4]:
                if j is not None and keep[j] and comp[j] < 0 and (owner is None or owner[j] == owner[i]):
                    comp[j] = c
                    stack.append(j)
        c += 1
    return comp, c


def kept_regions(cells, comp, mask, nodes, zl, zh, cell, keep_all=False):
    """Regions of one zone that stay: those a DS1 waypoint stands on; with no waypoint over the zone at all, every
    region of MIN_REGION_M2. A zone whose waypoints all stand on prop collision (the Kellion) keeps nothing."""
    regions = set(comp[mask].tolist())
    if keep_all:
        return regions, "all", 0
    kept, hits = set(), 0
    for p in nodes:
        ix, iz = int(math.floor(p[0] / cell)), int(math.floor(p[2] / cell))
        best = None
        for dx in (-2, -1, 0, 1, 2):
            for dz in (-2, -1, 0, 1, 2):
                for j in cells.at.get((ix + dx, iz + dz), ()):
                    if mask[j] and -0.5 <= p[1] - cells.y[j] <= 2.0:
                        dd = abs(p[1] - cells.y[j]) + 0.1 * (abs(dx) + abs(dz))
                        if best is None or dd < best[0]:
                            best = (dd, j)
        if best is not None:
            kept.add(int(comp[best[1]]))
            hits += 1
    if hits:
        return kept, "waypoints", hits
    over = len(nodes) and bool(((nodes[:, 0] >= zl[0]) & (nodes[:, 0] <= zh[0]) & (nodes[:, 1] >= zl[1]) &
                                (nodes[:, 1] <= zh[1]) & (nodes[:, 2] >= zl[2]) & (nodes[:, 2] <= zh[2])).any())
    if over:
        return set(), "waypoints", 0
    sizes = Counter(comp[mask].tolist())
    return {c for c, n in sizes.items() if n * cell * cell >= MIN_REGION_M2}, "area >= 4 m2", 0


# ---------------------------------------------------------------- polygons

def merge_convex(polys, keep=frozenset(), max_tilt=0.02, max_edges=None):
    """ds3_navpower.merge_convex with vertices that must survive (portal ends) and an edge cap."""
    max_edges = max_edges or MAX_AREA_EDGES
    polys = [list(p) for p in polys]
    changed = True
    while changed:
        changed = False
        uses, edge_at = {}, {}
        for pi, p in enumerate(polys):
            for i in range(len(p)):
                edge_at[(p[i], p[(i + 1) % len(p)])] = (pi, i)
                uses[p[i]] = uses.get(p[i], 0) + 1
        touched = set()
        for (a, b), (pi, i) in sorted(edge_at.items(), key=lambda kv: kv[1]):
            back = edge_at.get((b, a))
            if back is None or back[0] == pi or pi in touched or back[0] in touched:
                continue
            p, q = polys[pi], polys[back[0]]
            j = back[1]
            merged = [p[(i + 1 + k) % len(p)] for k in range(len(p))]
            merged += [q[(j + 2 + k) % len(q)] for k in range(len(q) - 2)]
            merged = nv.drop_collinear(merged, keep={v for v in merged if v in keep
                                                      or uses[v] > (v in p) + (v in q)})
            if (len(merged) < 3 or nv.dot(nv.newell(p), nv.newell(q)) < 1 - max_tilt or len(merged) > max_edges
                    or len(set(merged)) != len(merged) or not nv.convex(merged, nv.newell(merged), spikes=True)):
                continue
            polys[pi], polys[back[0]] = merged, None
            touched |= {pi, back[0]}
            changed = True
        polys = [p for p in polys if p is not None]
    return polys


def cell_polygons(cells, out_cells, comp, portal_sides, cell):
    """Quads of the output cells with shared corners, merged; returns polygons and portal unit edges."""
    corner_y = defaultdict(list)
    corners_of = {}
    for i in out_cells:
        ix, iz = int(cells.ix[i]), int(cells.iz[i])
        cs = [(ix, iz), (ix, iz + 1), (ix + 1, iz + 1), (ix + 1, iz)]   # counterclockwise from +Y
        corners_of[i] = cs
        for c in cs:
            corner_y[(c, comp[i])].append((cells.y[i], i))
    vert = {}
    for (c, k), lst in corner_y.items():
        lst.sort()
        group, groups = [lst[0]], []
        for item in lst[1:]:
            if item[0] - group[-1][0] > 0.6:
                groups.append(group)
                group = []
            group.append(item)
        groups.append(group)
        for g in groups:
            vals = [v for v, _ in g]
            y = nv.f32(vals[0] if max(vals) - min(vals) < 1e-6 else sum(vals) / len(vals))
            p = (nv.f32(c[0] * cell), y, nv.f32(c[1] * cell))
            for _, i in g:
                vert[(c, i)] = p
    grid_of, portal_units = {}, set()
    for i in out_cells:
        cs = corners_of[i]
        pts = [vert[(c, i)] for c in cs]
        for c, p in zip(cs, pts):
            grid_of[p] = c
        for side in portal_sides.get(i, ()):
            portal_units.add((pts[side], pts[(side + 1) % 4]))
    # flat cells (all corners at one height) of a component merge into rectangles, the rest stay quads
    flat = defaultdict(dict)
    rest = []
    for i in out_cells:
        ys = [vert[(c, i)][1] for c in corners_of[i]]
        if max(ys) == min(ys):
            flat[(comp[i], ys[0])][(int(cells.ix[i]), int(cells.iz[i]))] = i
        else:
            rest.append(i)
    rects = []
    for key, grid in flat.items():
        used = set()
        for (ix, iz) in sorted(grid, key=lambda g: (g[1], g[0])):
            if (ix, iz) in used:
                continue
            x1 = ix
            while (x1 + 1, iz) in grid and (x1 + 1, iz) not in used:
                x1 += 1
            z1 = iz
            while all((x, z1 + 1) in grid and (x, z1 + 1) not in used for x in range(ix, x1 + 1)):
                z1 += 1
            for x in range(ix, x1 + 1):
                for z in range(iz, z1 + 1):
                    used.add((x, z))
            rects.append((grid, ix, x1 + 1, iz, z1 + 1))
    keep = {p for e in portal_units for p in e}
    for _ in range(12):
        polys = [rect_ring(r, vert) for r in rects] + [[vert[(c, i)] for c in corners_of[i]] for i in rest]
        used = {p for poly in polys for p in poly} | keep
        polys = [insert_used(poly, used, grid_of, r, vert) for poly, r in zip(polys, rects + [None] * len(rest))]
        too_big = [k for k, poly in enumerate(polys[:len(rects)]) if len(poly) > MAX_AREA_EDGES]
        if not too_big:
            break
        for k in sorted(too_big, reverse=True):
            g, x0, x1, z0, z1 = rects.pop(k)
            if x1 - x0 >= z1 - z0:
                m = (x0 + x1) // 2
                rects += [(g, x0, m, z0, z1), (g, m, x1, z0, z1)]
            else:
                m = (z0 + z1) // 2
                rects += [(g, x0, x1, z0, m), (g, x0, x1, m, z1)]
    merged = single_shared_edges(merge_convex(polys, keep))
    return merged, portal_units, grid_of


def single_shared_edges(polys):
    """Collapse every run of several edges between the same two polygons into one edge.

    The DS2 obstacle cutter twins a linked edge with the first edge of the neighbour that links back (0x0058B580),
    so a second shared edge leaves a vertex ring that never closes and CreateObstacle spins forever. Retail meshes
    never share more than one edge per pair. The inner vertices of such a run are collinear in the floor plane
    (two convex polygons meet along a straight line), so dropping them keeps both polygons convex.
    """
    polys, changed = [list(p) for p in polys], set()
    for _ in range(64):
        owner = {}
        for pi, p in enumerate(polys):
            for i in range(len(p)):
                owner[(p[i], p[(i + 1) % len(p)])] = pi
        runs = defaultdict(list)
        for pi, p in enumerate(polys):
            n = len(p)
            for i in range(n):
                q = owner.get((p[(i + 1) % n], p[i]))
                if q is not None and q != pi:
                    runs[(pi, q)].append(i)
        drop = defaultdict(set)
        for (pi, q), idx in runs.items():
            if len(idx) < 2 or pi > q:
                continue
            p, n, inside = polys[pi], len(polys[pi]), set(idx)
            starts = [i for i in idx if (i - 1) % n not in inside]
            if len(starts) != 1:
                raise ValueError("polygons %d and %d share %d edges in %d runs" % (pi, q, len(idx), len(starts)))
            inner = {p[(starts[0] + k) % n] for k in range(1, len(idx))}
            drop[pi] |= inner
            drop[q] |= inner
        if not drop:
            break
        polys = [[v for v in p if v not in drop[pi]] if pi in drop else p for pi, p in enumerate(polys)]
        changed |= set(drop)
    else:
        raise ValueError("shared edge runs do not settle")
    # on a bumpy floor a dropped vertex can twist the polygon out of its plane; split those into flat pieces
    out = []
    for pi, p in enumerate(polys):
        if pi in changed and not nv.convex(p, nv.newell(p)):
            out += merge_convex(clip_ears(p), keep=frozenset(p))
        else:
            out.append(p)
    return out


def clip_ears(poly):
    """Triangles of a polygon that is convex seen from above; collinear corners are never clipped."""
    ring, tris = list(poly), []

    def turn(a, b, c):
        return (b[2] - a[2]) * (c[0] - b[0]) - (b[0] - a[0]) * (c[2] - b[2])
    def has_ear(r):
        return any(turn(r[k - 1], r[k], r[(k + 1) % len(r)]) > 1e-9 for k in range(len(r)))
    while len(ring) > 3:
        n = len(ring)
        # an ear whose removal would leave only collinear corners is the last one, keep it for later
        k = next((k for k in range(n) if turn(ring[k - 1], ring[k], ring[(k + 1) % n]) > 1e-9
                  and has_ear(ring[:k] + ring[k + 1:])), None)
        if k is None:
            raise ValueError("polygon without an ear")
        tris.append([ring[k - 1], ring[k], ring[(k + 1) % n]])
        del ring[k]
    return tris + [ring]


def rect_ring(r, vert):
    g, x0, x1, z0, z1 = r

    def at(cx, cz):
        return vert[((cx, cz), g[(min(cx, x1 - 1), min(cz, z1 - 1))])]
    return [at(x0, z0), at(x0, z1), at(x1, z1), at(x1, z0)]


def insert_used(poly, used, grid_of, r, vert):
    """Put every corner another polygon uses that lies on one of this polygon's edges into that edge."""
    if r is None:
        return poly
    g, x0, x1, z0, z1 = r
    out = []
    n = len(poly)
    for k in range(n):
        a, b = poly[k], poly[(k + 1) % n]
        out.append(a)
        ga, gb = grid_of[a], grid_of[b]
        steps = max(abs(gb[0] - ga[0]), abs(gb[1] - ga[1]))
        dx, dz = (gb[0] - ga[0]) // steps, (gb[1] - ga[1]) // steps
        for s_ in range(1, steps):
            cx, cz = ga[0] + dx * s_, ga[1] + dz * s_
            p = vert[((cx, cz), g[(min(cx, x1 - 1), min(cz, z1 - 1))])]
            if p in used:
                out.append(p)
    return out


def portal_edges_of(poly, portal_units, grid_of, vert_at):
    """Indices of polygon edges made only of portal unit edges."""
    out = set()
    n = len(poly)
    for i in range(n):
        a, b = poly[i], poly[(i + 1) % n]
        ga, gb = grid_of.get(a), grid_of.get(b)
        if ga is None or gb is None or (ga[0] != gb[0] and ga[1] != gb[1]):
            continue
        steps = max(abs(gb[0] - ga[0]), abs(gb[1] - ga[1]))
        dx, dz = (gb[0] - ga[0]) // steps, (gb[1] - ga[1]) // steps
        ok = True
        prev = a
        for s in range(1, steps + 1):
            g = (ga[0] + dx * s, ga[1] + dz * s)
            cur = b if s == steps else vert_at.get((g, prev))
            if cur is None or (prev, cur) not in portal_units:
                ok = False
                break
            prev = cur
        if ok:
            out.add(i)
    return out


# ---------------------------------------------------------------- DS2 collection

def ds2_area(verts, portal_edges=()):
    vs = [tuple(nv.f32(x) for x in v) for v in verts]
    pos = nv.centroid(vs)
    edges = [nv.Edge(None, v, nv.EDGE_PORTAL if i in portal_edges else nv.EDGE_NORMAL, 0) for i, v in enumerate(vs)]
    flags = [len(vs) | FLAGS0_ISLAND, FLAGS1_COSTS | (FLAGS1_PORTAL if portal_edges else 0),
             nv.basis_vertex(vs) << 24]
    return nv.Area(pos, nv.area_radius(pos, vs), edges, flags)


def ds2_collection(areas):
    g = nv.Graph()
    g.version, g.up_axis, g.pad = DS2_VERSION, 0, nv.PAD
    g.areas = areas
    nv.link_areas(g.areas)
    g.bbox = nv.graph_bbox(g)
    g.kd_bbox = g.bbox
    g.kd = nv.build_kdtree(g)
    return nv.Collection([nv.Resource(nv.Image([nv.Section(version=DS2_VERSION, graphs=[g])]))])


def check_ds2(blob):
    """DS2 loader rules plus the generator's own: returns a list of problems."""
    p = []
    c = nv.read_collection(blob)
    p += c.problems
    if nv.write_collection(c) != blob:
        p.append("rewrite differs")
    if nv.write_collection(nv.read_collection(blob), rebuild=True) != blob:
        p.append("KD tree or bbox not as the retail rule builds them")
    for r in c.resources:
        if r.space or r.flags:
            p.append("resource space/flags not the level space")
        for s in (r.image.sections if r.image else ()):
            if s.id != nv.SECTION_NAVGRAPHS or s.pointer_size or s.version != DS2_VERSION:
                p.append("section %X version %X" % (s.id, s.version))
            for g in s.graphs:
                if g.version != DS2_VERSION or g.layer or g.up_axis or g.pad != nv.PAD:
                    p.append("graph header")
                for ai, a in enumerate(g.areas):
                    n = len(a.edges)
                    portal = any(e.portal for e in a.edges)
                    if a.flags[0] != (n | FLAGS0_ISLAND) or a.flags[1] != (FLAGS1_COSTS | (FLAGS1_PORTAL if portal else 0)):
                        p.append("area %d flags" % ai)
                    b = (a.flags[2] >> 24) & 0x7F
                    if b < 2 or b >= n or a.flags[2] & 0x80FFFFFF:
                        p.append("area %d basis" % ai)
                    if not nv.convex(a.verts, nv.newell(a.verts)):
                        p.append("area %d not convex" % ai)
                    if nv.newell(a.verts)[1] < 0.3:
                        p.append("area %d not a floor" % ai)
                    for ei, e in enumerate(a.edges):
                        if e.adj is not None:
                            o = g.areas[e.adj]
                            back = [x for x in o.edges if x.adj == ai]
                            if not back or e.portal:
                                p.append("area %d edge %d link not mutual" % (ai, ei))
                            if e.flags2 != nv.edge_cost(a, o):
                                p.append("area %d edge %d cost" % (ai, ei))
                p += obstacle_mesh_problems(g)
    return p


def obstacle_mesh_problems(g, cap=4096):
    """Replay of the half-edge build the DS2 obstacle cutter runs over a graph; returns its failures.

    Per area 0x005A7860 makes one half-edge per edge (+0xC twin, +0x14 next, +0x18 prev) and twins a linked edge
    with the first edge of the neighbour that links back. 0x005A76F0 then closes open edges with boundary
    half-edges, and the vertex pass at 0x005A7BE3 walks e = e->twin->next until it is back at the start, with no
    limit. Every retail DS2 graph passes; a failure here is a game hang when an obstacle is cut into the mesh.
    """
    areas, problems = g.areas, []
    for ai, a in enumerate(areas):
        per = Counter(e.adj for e in a.edges if e.adj is not None)
        for nb, k in sorted(per.items()):
            if k > 1:
                problems.append("area %d shares %d edges with area %d" % (ai, k, nb))
    he = []     # [area, edge, twin, next, prev]
    of = {}
    for ai, a in enumerate(areas):
        base, n = len(he), len(a.edges)
        for ei, e in enumerate(a.edges):
            h = len(he)
            he.append([ai, ei, None, None, None])
            of[(ai, ei)] = h
            if e.adj is not None and 0 <= e.adj < len(areas):
                k = next((k for k, x in enumerate(areas[e.adj].edges) if x.adj == ai), None)
                t = of.get((e.adj, k))
                if t is not None:
                    he[t][2], he[h][2] = h, t
        for j in range(n):
            he[base + j][3] = base + (j + 1) % n
            he[base + (j + 1) % n][4] = base + j
    real = len(he)

    def where(h):
        return "area %d edge %d" % (he[h][0], he[h][1])
    for h0 in range(real):
        if he[h0][2] is not None:
            continue
        stop, steps = he[h0][4], 0
        while stop is not None and he[stop][2] is not None and steps <= cap:
            stop, steps = he[he[stop][2]][4], steps + 1
        if stop is None or steps > cap:
            problems.append("%s: boundary start never found" % where(h0))
            continue
        edi, prev_b, first_b, steps = h0, None, None, 0
        while True:
            b = len(he)
            he.append([None, None, edi, prev_b, None])
            he[edi][2] = b
            if prev_b is not None:
                he[prev_b][4] = b
            first_b = b if first_b is None else first_b
            if edi == stop:
                he[first_b][3], he[b][4] = b, first_b
                break
            edi, s2 = he[edi][3], 0
            while edi is not None and he[edi][2] is not None and s2 <= cap:
                edi, s2 = he[he[edi][2]][3], s2 + 1
            prev_b, steps = b, steps + 1
            if edi is None or s2 > cap or steps > cap:
                problems.append("%s: boundary loop never closes" % where(h0))
                break
    done = [False] * len(he)
    for h in range(real):
        if done[h]:
            continue
        e, steps = h, 0
        while True:
            done[e] = True
            t = he[e][2]
            if t is None or he[t][3] is None:
                problems.append("%s: vertex ring runs into a missing link" % where(h))
                break
            e, steps = he[t][3], steps + 1
            if e == h:
                break
            if steps > cap:
                problems.append("%s: vertex ring never closes" % where(h))
                break
    return problems


def obstacle_mesh_scan(paths):
    """obstacle_mesh_problems over every NAV in files, .str streams or folders; one row per graph."""
    rows = []
    for name, blob in nv.payloads(paths):
        for gi, g in enumerate(nv.read_collection(blob).graphs()):
            p = obstacle_mesh_problems(g)
            rows.append({"nav": name, "graph": gi, "areas": len(g.areas),
                         "shared_edge_runs": sum(1 for x in p if " shares " in x),
                         "ring_failures": sum(1 for x in p if "ring" in x or "boundary" in x),
                         "problems": p[:6]})
    return rows


# ---------------------------------------------------------------- zone build

def zone_name_rank(name):
    return name.lower()


def build_zone_nav(zone, zones, cell=0.25, keep_all=False, move=None, seeds=None, log_fn=log):
    """NAV payload and report for zones[zone]; zones maps name -> load_zone() result (context included)."""
    me = zones[zone]
    if not len(me["tris"]):
        return None, {"zone": zone, "error": "no collision triangles"}
    lo, hi = me["tris"].reshape(-1, 3).min(0) - 3.0, me["tris"].reshape(-1, 3).max(0) + 3.0
    names = [zone]
    for name, z in zones.items():
        if name == zone or not len(z["tris"]):
            continue
        zl, zh = z["tris"].reshape(-1, 3).min(0), z["tris"].reshape(-1, 3).max(0)
        if (zl <= hi).all() and (zh >= lo).all():
            names.append(name)
    tri_list, owner = [], []
    for k, name in enumerate(names):
        t = zones[name]["tris"]
        if k:
            c = t.reshape(-1, 3, 3)
            m = ((c.max(1) >= lo) & (c.min(1) <= hi)).all(1)
            t = c[m]
        tri_list.append(t)
        owner.append(np.full(len(t), k))
    tris, owner = np.concatenate(tri_list), np.concatenate(owner)
    rank = [zone_name_rank(n) for n in names]
    hits = floor_hits(tris, owner, cell)
    comp_s = surface_samples(tris, cell)
    hits_all = hits
    hits = hits[~head_room_blocked(hits, comp_s)]
    node_sets = [zones[n]["nodes"] for n in names]

    def node_dist(k, h):
        ns = node_sets[k]
        if not len(ns):
            return np.inf
        p = np.array([(h[0] + 0.5) * cell, h[2], (h[1] + 0.5) * cell])
        d = ns - p
        return float(np.min(np.hypot(d[:, 0], d[:, 2]) + 3.0 * np.abs(d[:, 1])))

    def prefer(a, b, h):
        # a floor two zones share goes to the zone with the nearest DS1 waypoint, then by name
        da, db = node_dist(a, h), node_dist(b, h)
        return da < db or (da == db and rank[a] < rank[b])
    cells = Cells(hits, prefer)
    alive = np.ones(len(cells), bool)
    dist = erode(cells, alive, AGENT_RADIUS / cell)
    walk = dist >= AGENT_RADIUS / cell - 1e-6
    owner = cells.owner
    # seam: every zone drops its cells next to another zone's walkable cells, so both sides leave one row
    seam_drop = np.zeros(len(cells), bool)
    for i in np.nonzero(walk)[0]:
        for j in cells.nb[i][:4]:
            if j is not None and walk[j] and owner[j] != owner[i]:
                seam_drop[i] = True
                break
    out_all = walk & ~seam_drop
    comp, ncomp = components(cells, out_all, owner)
    # regions per zone, decided the same way for the neighbours, so portals face only floor they keep
    nodes = me["nodes"] if seeds is None else seeds
    keep_all_comp, rules, hits_by_owner = set(), {}, Counter()
    for k in sorted(set(owner[out_all].tolist())):
        z = zones[names[k]]["tris"].reshape(-1, 3)
        kept, rule, nh = kept_regions(cells, comp, out_all & (owner == k), nodes, z.min(0), z.max(0), cell,
                                      keep_all)
        keep_all_comp |= kept
        rules[k] = rule
        hits_by_owner[k] = nh
    out_mask = out_all & (owner == 0)
    keep_comp = {c for c in keep_all_comp if (comp[out_mask] == c).any()}
    region_rule = rules.get(0, "waypoints")
    node_hits = hits_by_owner[0]
    side_of_dir = {0: 2, 1: 1, 2: 0, 3: 3}   # DIRS8 index -> quad edge (corners ccw: (0,0),(0,1),(1,1),(1,0))
    portal_sides = defaultdict(set)
    seam_with = set()
    for i in np.nonzero(out_mask)[0]:
        if comp[i] not in keep_comp:
            continue
        for d in range(4):
            j = cells.nb[i][d]
            for _ in range(3):
                if j is None or not seam_drop[j]:
                    break
                j = cells.nb[j][d]
                if j is not None and out_all[j] and owner[j] != 0 and comp[j] in keep_all_comp:
                    portal_sides[i].add(side_of_dir[d])
                    seam_with.add(names[int(owner[j])])
                    break
    out_cells = [i for i in np.nonzero(out_mask)[0] if comp[i] in keep_comp]
    if not out_cells:
        return None, {"zone": zone, "error": "no walkable cells kept", "context": names[1:]}
    polys, portal_units, grid_of = cell_polygons(cells, out_cells, comp, portal_sides, cell)
    vert_at = {}
    for (a, b) in portal_units:
        vert_at[(grid_of[b], a)] = b
    areas = []
    for poly in polys:
        pe = portal_edges_of(poly, portal_units, grid_of, vert_at)
        if move is not None:
            poly = [(nv.f32(p[0] + move[0]), nv.f32(p[1] + move[1]), nv.f32(p[2] + move[2])) for p in poly]
        areas.append(ds2_area(poly, pe))
    c = ds2_collection(areas)
    blob = nv.write_collection(c)
    walk_area = len(out_cells) * cell * cell
    report = {"zone": zone, "context": names[1:], "cell": cell, "triangles": int(len(me["tris"])),
              "floor_candidates": int(len(cells)), "walkable_after_erosion": int(walk.sum()),
              "seam_cells_dropped": int((seam_drop & (owner == 0)).sum()),
              "regions": len(set(comp[out_mask].tolist())), "regions_kept": len(keep_comp), "region_rule": region_rule,
              "cells_out": len(out_cells), "walk_area_m2": round(walk_area, 2), "areas": len(areas),
              "portal_edges": sum(1 for a in areas for e in a.edges if e.portal),
              "portal_areas": sum(1 for a in areas if a.flags[1] & FLAGS1_PORTAL), "bytes": len(blob),
              "waypoints": int(len(nodes)), "waypoints_on_kept_regions": node_hits,
              "seam_neighbours": sorted(seam_with)}
    report["waypoint_cells"] = node_reasons(me["nodes"], cells, walk, seam_drop, out_mask, comp, keep_comp, names,
                                            hits_all, cell)
    report["coverage"] = waypoint_coverage(c.graphs()[0], me["nodes"], me["edges"], move)
    return blob, report


def node_reasons(nodes, cells, walk, seam_drop, out_mask, comp, keep_comp, names, hits_all, cell):
    """Why each of this zone's waypoints is or is not on the output: the cell under it, best match first."""
    out = Counter()
    for p in nodes:
        ix, iz = int(math.floor(p[0] / cell)), int(math.floor(p[2] / cell))
        best = None
        for j in cells.at.get((ix, iz), ()):
            dy = p[1] - cells.y[j]
            if -0.5 <= dy <= 2.0 and (best is None or abs(dy) < abs(p[1] - cells.y[best])):
                best = j
        if best is None:
            m = (hits_all[:, 0] == ix) & (hits_all[:, 1] == iz) & (p[1] - hits_all[:, 2] >= -0.5) &                 (p[1] - hits_all[:, 2] <= 2.0)
            out["head_room_blocked" if m.any() else "no_floor_under"] += 1
        elif out_mask[best]:
            out["kept" if comp[best] in keep_comp else "region_dropped"] += 1
        elif seam_drop[best]:
            out["seam_gap"] += 1
        elif not walk[best]:
            out["eroded_near_wall"] += 1
        else:
            out["owned_by_" + names[int(cells.owner[best])]] += 1
    return dict(out)


def waypoint_coverage(g, nodes, edges, move=None):
    """How many DS1 waypoints stand on the mesh (within 0.6 m sideways, 2 m above), and how many graph edges join
    two waypoints on the same mesh island."""
    if not len(nodes):
        return {"nodes": 0}
    if move is not None:
        nodes = nodes + np.asarray(move)
    adj = defaultdict(set)
    for ai, a in enumerate(g.areas):
        for e in a.edges:
            if e.adj is not None:
                adj[ai].add(e.adj)
    island = [-1] * len(g.areas)
    k = 0
    for s in range(len(g.areas)):
        if island[s] >= 0:
            continue
        island[s] = k
        stack = [s]
        while stack:
            i = stack.pop()
            for j in adj[i]:
                if island[j] < 0:
                    island[j] = k
                    stack.append(j)
        k += 1
    polys = [np.array(a.verts) for a in g.areas]
    boxes = np.array([np.r_[p.min(0), p.max(0)] for p in polys])

    def locate(p):
        best = None
        cand = np.nonzero((boxes[:, 0] - 0.6 <= p[0]) & (boxes[:, 3] + 0.6 >= p[0]) &
                          (boxes[:, 2] - 0.6 <= p[2]) & (boxes[:, 5] + 0.6 >= p[2]))[0]
        for ai in cand:
            vs = polys[ai]
            d = dist_xz(vs, p)
            y = vs[:, 1].mean()
            if d <= 0.6 and -0.5 <= p[1] - y <= 2.0:
                if best is None or d < best[0]:
                    best = (d, ai)
        return None if best is None else best[1]

    where = [locate(p) for p in nodes]
    on = sum(w is not None for w in where)
    same = sum(1 for a, b in edges if where[a] is not None and where[b] is not None and island[where[a]] == island[where[b]])
    both = sum(1 for a, b in edges if where[a] is not None and where[b] is not None)
    return {"nodes": int(len(nodes)), "on_mesh": int(on), "edges": len(edges), "edges_both_on_mesh": both,
            "edges_same_island": same, "islands": k}


def dist_xz(vs, p):
    """Distance in XZ from p to a convex polygon (0 inside)."""
    q = np.array([p[0], p[2]])
    v = vs[:, [0, 2]]
    n = len(v)
    inside_pos = inside_neg = True
    best = np.inf
    for i in range(n):
        a, b = v[i], v[(i + 1) % n]
        cr = (b[0] - a[0]) * (q[1] - a[1]) - (b[1] - a[1]) * (q[0] - a[0])
        inside_pos &= cr >= -1e-9
        inside_neg &= cr <= 1e-9
        ab = b - a
        t = np.clip(np.dot(q - a, ab) / max(np.dot(ab, ab), 1e-12), 0, 1)
        best = min(best, float(np.linalg.norm(q - (a + t * ab))))
    return 0.0 if (inside_pos or inside_neg) else best


# ---------------------------------------------------------------- chapter

ZONE_RE = re.compile(r".+_z\d\d$", re.I)


def chapter_zones(level_dir):
    out = {}
    for p in sorted(Path(level_dir).rglob("*.str")):
        if p.stem.lower().startswith(("le_", "se_")) or not ZONE_RE.match(p.stem):
            continue
        out[p.stem] = p
    return out


def nav_name(zone, key=None):
    """<zone>_0x<key>.navcollection.xml.win. In DS2 the key is the zone SimGroup's group key (+0x2C, checked on
    chase_hall_z01: 0x8d9e88d5); without one from the streaming side the name's hash stands in."""
    if key is not None:
        return "%s_0x%x.navcollection.xml.win" % (zone, key)
    h = 0
    for ch in zone.lower():
        h = (h * 0x1003F + ord(ch)) & 0xFFFFFFFF
    return "%s_0x%x.navcollection.xml.win" % (zone, h)


def run_zones(level_dir, out_root, only=None, cell=0.25, keep_all=False, collision=False, cache=None,
              level="ch01_flt", move=None, zone_keys=None):
    col.refuse_game_folder(out_root)
    zones_paths = chapter_zones(level_dir)
    log("%d zone streams in %s", len(zones_paths), level_dir)
    zones = {}
    for name, p in zones_paths.items():
        try:
            zones[name] = load_zone(p, cache)
        except Exception as ex:
            log("%s: cannot read (%s: %s)", name, type(ex).__name__, ex)
            zones[name] = {"tris": np.zeros((0, 3, 3)), "nodes": np.zeros((0, 3)), "edges": [], "error": str(ex)}
    seeds = chapter_waypoints(Path(level_dir).parent, cache)
    log("%d DS1 waypoints in the chapter", len(seeds["nodes"]))
    rows = []
    tpl = None
    for name in (only or zones_paths):
        out_dir = Path(out_root) / name
        out_dir.mkdir(parents=True, exist_ok=True)
        for stale in list(out_dir.glob("*.navcollection.xml.win")) + (
                list(out_dir.glob("opt_collision*.hka.win")) if collision else []):
            stale.unlink()
        row = {"zone": name}
        if collision:
            try:
                if tpl is None:
                    tpl = col.Templates(col.load_donors())
                ok, rows_c = col.convert_zone(zones_paths[name], out_dir, tpl, {}, move)
                files = [{"file": c["file"], "ok": c["ok"], "bodies": len(c["bodies"]), "bytes": c["bytes"],
                          "geometry": c["validation"]["geometry"], "problems": c["validation"]["problems"],
                          "ds1_assets": c["ds1_assets"],
                          "lost": sorted({x for r in c["bodies"] for x in r.get("lost", [])}),
                          "ds2_shdr": c["ds2_shdr"]} for c in rows_c]
                row["collision"] = files
            except Exception as ex:
                row["collision_error"] = "%s: %s" % (type(ex).__name__, ex)
        try:
            blob, rep = build_zone_nav(name, zones, cell, keep_all, move, seeds["nodes"])
            row["nav"] = rep
            if blob is not None:
                fname = nav_name(name, (zone_keys or {}).get(name))
                (out_dir / fname).write_bytes(blob)
                rep["file"] = fname
                rep["problems"] = check_ds2(blob)
                path = "levels\\%s\\%s\\navinfo\\%s" % (level, level, fname)
                rid = col.engine_hash(path)   # retail NAV ids are the engine hash of the path (hacking_room_z01)
                rep["ds2_shdr"] = {"type": "NAV", "type_id": "%08x" % nv.NAV_TYPE, "rid": "%08x" % rid,
                                   "name": fname, "path": path,
                                   "shdr_words": col.shdr_words(nv.NAV_TYPE, rid, len(blob))}
        except Exception as ex:
            import traceback
            row["nav_error"] = "%s: %s" % (type(ex).__name__, ex)
            row["trace"] = traceback.format_exc()[-800:]
        old_report = out_dir / "nav_report.json"
        if not collision and old_report.exists():
            # a NAV-only run keeps the collision results of an earlier run
            try:
                prev = json.loads(old_report.read_text(encoding="utf-8"))
                for k in ("collision", "collision_error"):
                    if k in prev:
                        row[k] = prev[k]
            except ValueError:
                pass
        (out_dir / "nav_report.json").write_text(json.dumps(row, indent=1, default=float), encoding="utf-8")
        nr = row.get("nav", {})
        log("%s: nav %s areas %s portals %s cov %s problems %s %s", name, nr.get("file", "-"), nr.get("areas"),
            nr.get("portal_edges"), nr.get("coverage"), len(nr.get("problems", [])), row.get("nav_error", ""))
        rows.append(row)
    rows.append({"chapter_coverage": chapter_coverage(out_root, seeds, move)})
    log("chapter waypoint coverage: %s", rows[-1]["chapter_coverage"]["summary"])
    return rows


def chapter_waypoints(chapter_dir, cache=None):
    """Every waypoint of every graph in the chapter's retail streams (le_* skipped)."""
    import ds1_nav_graph as dg
    pts, edges, src = [], [], []
    for p in sorted(Path(chapter_dir).rglob("*.str")):
        if p.stem.lower().startswith("le_"):
            continue
        for meta, data in col.str_assets(p, lambda m: m["type"] == "Graph"):
            g = dg.read_graph(data)
            if g["mask"] & VENT_GRAPH:
                continue
            base = len(pts)
            pts += [tuple(map(float, x)) for x in dg.node_positions(g)]
            src += [p.stem] * len(g["nodes"])
            for i, n in enumerate(g["nodes"]):
                edges += [(base + i, base + e["to"]) for e in n["edges"]]
    return {"nodes": np.array(pts, np.float64).reshape(-1, 3), "edges": edges, "source": src}


def chapter_coverage(out_root, seeds, move=None):
    """Waypoints on any generated zone mesh (within 0.6 m sideways, 2 m above)."""
    meshes = []
    for f in sorted(Path(out_root).glob("*/*.navcollection.xml.win")):
        g = nv.read_collection(f.read_bytes()).graphs()
        if g:
            meshes.append((f.parent.name, [np.array(a.verts) for a in g[0].areas]))
    nodes = seeds["nodes"] if move is None else seeds["nodes"] + np.asarray(move)
    where = []
    for p in nodes:
        hit = None
        for name, polys in meshes:
            for vs in polys:
                lo, hi = vs.min(0), vs.max(0)
                if lo[0] - 0.6 <= p[0] <= hi[0] + 0.6 and lo[2] - 0.6 <= p[2] <= hi[2] + 0.6                         and -0.5 <= p[1] - vs[:, 1].mean() <= 2.0 and dist_xz(vs, p) <= 0.6:
                    hit = name
                    break
            if hit:
                break
        where.append(hit)
    per_src = defaultdict(lambda: [0, 0])
    for s, w in zip(seeds["source"], where):
        per_src[s][0] += 1
        per_src[s][1] += w is not None
    on = sum(w is not None for w in where)
    return {"summary": {"waypoints": len(where), "on_some_mesh": on},
            "by_graph_stream": {k: {"nodes": v[0], "on_mesh": v[1]} for k, v in sorted(per_src.items())},
            "off_mesh": [[round(float(x), 2) for x in nodes[i]] + [seeds["source"][i]]
                         for i, w in enumerate(where) if w is None][:400]}


# ---------------------------------------------------------------- retail rebuild

def rebuild_retail(paths):
    """Rebuild every retail DS2 graph from its polygons and portal flags with this tool's area maker; count which
    derived fields come out bit-identical."""
    stats = Counter()
    for p in paths:
        for f in (Path(p).rglob("*.navcollection*") if Path(p).is_dir() else [Path(p)]):
            blob = f.read_bytes()
            c = nv.read_collection(blob)
            for g in c.graphs():
                if not g.areas:
                    continue
                stats["graphs"] += 1
                areas = [ds2_area(a.verts, {i for i, e in enumerate(a.edges) if e.portal}) for a in g.areas]
                new = nv.Graph()
                new.areas = areas
                nv.link_areas(new.areas)
                for a, b in zip(g.areas, areas):
                    stats["areas"] += 1
                    stats["pos_exact"] += a.pos == b.pos
                    stats["pos_1mm"] += max(abs(x - y) for x, y in zip(a.pos, b.pos)) <= 1e-3
                    stats["radius_exact"] += a.radius == b.radius
                    stats["flags0_exact"] += a.flags[0] == b.flags[0]
                    stats["flags1_exact"] += a.flags[1] == b.flags[1]
                    stats["flags2_exact"] += a.flags[2] == b.flags[2]
                    for ea, eb in zip(a.edges, b.edges):
                        stats["edges"] += 1
                        stats["adj_same"] += ea.adj == eb.adj
                        stats["edge_flags1_same"] += ea.flags1 == eb.flags1
                        stats["edge_cost_same"] += ea.flags2 == eb.flags2
                g2 = nv.Graph()
                g2.areas = g.areas
                stats["kd_same"] += nv.build_kdtree(g2) == g.kd
    return dict(stats)


def summary_table(out_root):
    """Markdown table of every zone report under out_root."""
    lines = ["| zone | collision files (bodies, pieces) | collision ok | NAV areas | m2 | portal edges | seams to |"
             " region rule | own waypoints on mesh | problems |",
             "|---|---|---|---|---|---|---|---|---|---|"]
    for f in sorted(Path(out_root).glob("*/nav_report.json")):
        r = json.loads(f.read_text(encoding="utf-8"))
        cols = r.get("collision", [])
        cs = ", ".join("%s (%d, %d)" % (c["file"].split(".")[0], c["bodies"], c["geometry"]["pieces_out"])
                       for c in cols) or r.get("collision_error", "-")
        cok = "yes" if cols and all(c["ok"] for c in cols) else ("no" if cols else "-")
        n = r.get("nav", {})
        cov = n.get("coverage", {})
        wp = "%d / %d" % (cov.get("on_mesh", 0), cov.get("nodes", 0)) if cov.get("nodes") else "-"
        if "file" in n:
            lines.append("| %s | %s | %s | %d | %.0f | %d | %s | %s | %s | %d |" % (
                r["zone"], cs, cok, n["areas"], n["walk_area_m2"], n["portal_edges"],
                ", ".join(n.get("seam_neighbours", [])) or "-", n.get("region_rule", "-"), wp,
                len(n.get("problems", []))))
        else:
            lines.append("| %s | %s | %s | - | - | - | - | - | %s | %s |" % (
                r["zone"], cs, cok, wp, n.get("error") or r.get("nav_error", "?")))
    return "\n".join(lines)


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("zone", "chapter"):
        p = sub.add_parser(name)
        p.add_argument("source", help="zone .str" if name == "zone" else "DS1 level folder (.../ch01_flt/ch01_flt)")
        p.add_argument("out")
        p.add_argument("--cell", type=float, default=0.25)
        p.add_argument("--keep-all", action="store_true")
        p.add_argument("--translate", type=float, nargs=3)
        p.add_argument("--collision", action="store_true", help="also convert the zone collision")
        p.add_argument("--cache", default=None, help="folder for parsed zone collision")
        p.add_argument("--level", default="ch01_flt")
        p.add_argument("--zone-keys", help="JSON {zone: group key} from the zone SimGroups, for the NAV file names")
        if name == "chapter":
            p.add_argument("--zones", nargs="*")
    p = sub.add_parser("summary")
    p.add_argument("out")
    p = sub.add_parser("check")
    p.add_argument("files", nargs="+")
    p = sub.add_parser("rebuild-retail")
    p.add_argument("paths", nargs="+")
    p = sub.add_parser("rings", help="obstacle cutter half-edge replay on NAV files, .str streams or folders")
    p.add_argument("paths", nargs="+")
    p.add_argument("--json", help="write every row here")
    a = ap.parse_args()
    if a.cmd == "rings":
        rows = obstacle_mesh_scan(a.paths)
        bad = [r for r in rows if r["problems"]]
        for r in bad:
            print("FAIL %s graph %d (%d areas): %d shared edge runs, %d ring failures; %s" % (
                r["nav"], r["graph"], r["areas"], r["shared_edge_runs"], r["ring_failures"], "; ".join(r["problems"][:3])))
        print("%d graphs, %d pass, %d fail" % (len(rows), len(rows) - len(bad), len(bad)))
        if a.json:
            Path(a.json).write_text(json.dumps(rows, indent=1), encoding="utf-8")
        return 1 if bad else 0
    if a.cmd in ("zone", "chapter"):
        if a.cmd == "zone":
            src = Path(a.source)
            level_dir, only = src.parent, [src.stem]
            if level_dir.name.lower() == src.stem.lower():
                level_dir = level_dir.parent
        else:
            level_dir, only = Path(a.source), a.zones
        keys = None
        if a.zone_keys:
            keys = {k: (int(v, 0) if isinstance(v, str) else int(v))
                    for k, v in json.loads(Path(a.zone_keys).read_text()).items()}
        rows = run_zones(level_dir, a.out, only, a.cell, a.keep_all, a.collision, a.cache, a.level, a.translate,
                         keys)
        Path(a.out).mkdir(parents=True, exist_ok=True)
        if a.cmd == "chapter":
            (Path(a.out) / "chapter_report.json").write_text(json.dumps(rows, indent=1, default=float),
                                                             encoding="utf-8")
        return 0 if all("nav_error" not in r and not r.get("nav", {}).get("problems") for r in rows) else 1
    if a.cmd == "summary":
        print(summary_table(a.out))
        return 0
    if a.cmd == "check":
        bad = 0
        for f in a.files:
            p = check_ds2(Path(f).read_bytes())
            bad += bool(p)
            print(json.dumps({"file": f, "problems": p[:20], "count": len(p)}))
        return 1 if bad else 0
    print(json.dumps(rebuild_retail(a.paths), indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
