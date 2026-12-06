// Dead Space 2 United by Richard Hafer.
#pragma once
// Where survival enemies come from (runtime_survival.inc): the way onward out of the
// players' pocket, read from nav mesh walks. Walks from a player to far places of the map
// (vents, spawn points, arena walk samples) mostly leave his room through the same gate
// when he stands in a pocket; that gate is the way onward. Spawn candidates whose walk
// goes through it come from ahead, candidates on the far side of the player are in his
// pocket, and short walks to unseen spots are "just around the corner".
// No game memory is touched here.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "survival.h"

namespace survival_ahead {
using survival::V3;

struct Params {
    float exitMin = 3.0f;        // a corner nearer the player than this is still his own spot
    float straightExit = 6.0f;   // a walk without such a corner leaves him this far along it
    float exitRadius = 3.0f;     // exits this close are one gate
    float farMeters = 20.0f;     // shorter probe walks say nothing about the way onward
    float minShare = 0.55f;      // the main gate must carry this share of the probe weight
    float onwardBonus = 6.0f, pocketPenalty = 6.0f, cornerPenalty = 5.0f, cornerPath = 10.0f;
};

inline float Flat(const V3& a, const V3& b) { return survival::FlatDistance(a, b); }

// Where a walk leaves the walker's surroundings: its first corner at least exitMin away, or
// straightExit along a walk that has no such corner.
inline V3 ExitOf(const V3* path, size_t n, const Params& p) {
    if (n < 2) return n ? path[0] : V3{};
    for (size_t i = 1; i + 1 < n; ++i)
        if (Flat(path[i], path[0]) >= p.exitMin) return path[i];
    float left = p.straightExit;
    for (size_t i = 1; i < n; ++i) {
        const float seg = survival::Distance(path[i - 1], path[i]);
        if (seg > 0.0f && seg >= left) {
            const float t = left / seg;
            return {path[i - 1].x + (path[i].x - path[i - 1].x) * t, path[i - 1].y + (path[i].y - path[i - 1].y) * t,
                    path[i - 1].z + (path[i].z - path[i - 1].z) * t};
        }
        left -= seg;
    }
    return path[n - 1];
}

// One walk to a far place: where it left and how much it counts.
struct Probe { V3 exit; float weight = 0.0f; };
inline bool ProbeOf(const V3* path, size_t n, const Params& p, Probe& out) {
    const float length = survival::PathLength(path, n);
    if (n < 2 || length < p.farMeters) return false;
    out.exit = ExitOf(path, n, p);
    out.weight = std::clamp(length / 40.0f, 0.5f, 2.0f);
    return true;
}

struct Model {
    bool useful = false;   // one gate carries most walks: the player is in a pocket
    V3 anchor, exit, dir;  // dir: flat unit vector from the anchor to the gate
    float share = 0.0f;
    unsigned probes = 0;
};
inline Model BuildModel(const V3& anchor, const std::vector<Probe>& probes, const Params& p) {
    Model m;
    m.anchor = anchor;
    m.probes = static_cast<unsigned>(probes.size());
    float total = 0.0f, best = -1.0f;
    size_t bestIndex = 0;
    for (size_t i = 0; i < probes.size(); ++i) {
        total += probes[i].weight;
        float cluster = 0.0f;
        for (const auto& q : probes)
            if (Flat(q.exit, probes[i].exit) <= p.exitRadius && std::fabs(q.exit.y - probes[i].exit.y) <= survival::kSameFloor) cluster += q.weight;
        if (cluster > best) { best = cluster; bestIndex = i; }
    }
    if (probes.size() < 2 || total <= 0.0f) return m;
    V3 sum;
    float weight = 0.0f;
    for (const auto& q : probes)
        if (Flat(q.exit, probes[bestIndex].exit) <= p.exitRadius && std::fabs(q.exit.y - probes[bestIndex].exit.y) <= survival::kSameFloor) {
            sum.x += q.exit.x * q.weight;
            sum.y += q.exit.y * q.weight;
            sum.z += q.exit.z * q.weight;
            weight += q.weight;
        }
    m.exit = {sum.x / weight, sum.y / weight, sum.z / weight};
    m.share = best / total;
    const float dx = m.exit.x - anchor.x, dz = m.exit.z - anchor.z, len = std::sqrt(dx * dx + dz * dz);
    if (len < 0.5f) return m;
    m.dir = {dx / len, 0.0f, dz / len};
    m.useful = m.share >= p.minShare;
    return m;
}

// Flat distance from q to the segment a-b and how far along it the nearest point lies.
inline float SegmentDistance(const V3& q, const V3& a, const V3& b, float& along) {
    const float vx = b.x - a.x, vz = b.z - a.z, wx = q.x - a.x, wz = q.z - a.z;
    const float l2 = vx * vx + vz * vz;
    float t = l2 > 1e-6f ? (wx * vx + wz * vz) / l2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    along = t * survival::Distance(a, b);
    const float dx = a.x + vx * t - q.x, dz = a.z + vz * t - q.z;
    return std::sqrt(dx * dx + dz * dz);
}
// The walk passes the gate and goes on at least `beyond` metres after it.
inline bool PassesExit(const V3* path, size_t n, const Model& m, const Params& p, float beyond = 2.0f) {
    const float total = survival::PathLength(path, n);
    float walked = 0.0f;
    for (size_t i = 1; i < n; ++i) {
        float along = 0.0f;
        const float d = SegmentDistance(m.exit, path[i - 1], path[i], along);
        const float y = path[i - 1].y + (path[i].y - path[i - 1].y) * (survival::Distance(path[i - 1], path[i]) > 0.0f ? along / survival::Distance(path[i - 1], path[i]) : 0.0f);
        if (d <= p.exitRadius && std::fabs(y - m.exit.y) <= survival::kSameFloor && total - (walked + along) >= beyond) return true;
        walked += survival::Distance(path[i - 1], path[i]);
    }
    return false;
}

enum class Side : uint8_t { Unknown, Onward, Across, Pocket, Count };
inline const char* SideName(Side s) {
    static const char* const names[] = {"unknown", "onward", "side", "pocket"};
    const unsigned i = static_cast<unsigned>(s);
    return i < static_cast<unsigned>(Side::Count) ? names[i] : "?";
}
struct Verdict { Side side = Side::Unknown; bool corner = false; float adjust = 0.0f; };
// A candidate's walk from the anchor: from ahead, from the side, or from inside the pocket,
// and whether it is short enough to be just around the corner.
inline Verdict Classify(const V3* path, size_t n, const Model& m, const Params& p) {
    Verdict v;
    const float length = survival::PathLength(path, n);
    v.corner = n >= 2 && length < p.cornerPath;
    if (m.useful && n >= 2) {
        if (PassesExit(path, n, m, p)) {
            v.side = Side::Onward;
        } else {
            const V3 e = ExitOf(path, n, p);
            const float dx = e.x - path[0].x, dz = e.z - path[0].z, len = std::sqrt(dx * dx + dz * dz);
            const float dot = len > 0.01f ? (dx * m.dir.x + dz * m.dir.z) / len : 0.0f;
            if (Flat(e, m.exit) <= p.exitRadius || Flat(path[n - 1], m.exit) <= p.exitRadius) v.side = Side::Onward;
            else if (dot <= -0.2f) v.side = Side::Pocket;
            else v.side = Side::Across;
        }
    }
    if (v.side == Side::Onward) v.adjust += p.onwardBonus;
    if (v.side == Side::Pocket) v.adjust -= p.pocketPenalty;
    if (v.corner) v.adjust -= p.cornerPenalty * (p.cornerPath - length) / p.cornerPath;
    return v;
}

// The shortest walk a direct spot may have at a relax level: the full minimum while the
// search is strict, 60 % from the first relax, none once the old corner rules apply.
inline float MinPathFor(unsigned relax, float minPath) { return relax == 0 ? minPath : relax == 1 ? minPath * 0.6f : 0.0f; }

// A vent's rank: the side it comes from, then how long it rested, a little noise.
inline float VentScore(const Verdict& v, bool neverUsed, uint32_t restedMs, float roll01) {
    const float rest = neverUsed ? 3.0f : std::min(static_cast<float>(restedMs) / 10000.0f, 3.0f);
    return v.adjust + rest + roll01 * 0.5f;
}

// Packs come out of vents when they can (every vent pack in the logs came out of its vent;
// direct ones were held on their engine's spot, 28.11. mp_gov).
inline bool PrefersVent(const std::string& family, bool packVents, bool hasVent, bool ventsOn) {
    return packVents && hasVent && ventsOn && family == "PackEnemy";
}

// A direct enemy after its placement checks: far from its spot with no run that could have
// carried it there, and either off the nav mesh (in a wall) or put back at least twice.
inline bool Misplaced(float offMeters, float reachMeters, bool offMesh, unsigned replaced) {
    return offMeters > reachMeters && (offMesh || replaced >= 2);
}
}  // namespace survival_ahead
