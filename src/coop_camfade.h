// Dead Space 2 United by Richard Hafer.
#pragma once
// Players in the way of the camera ([Coop] FadeBlockingPlayers, runtime_coop_bot.inc): pure
// geometry, no game memory. Another player (a partner's ghost, a bot) is in the way when his
// body, taken as an upright capsule from his ankles to the top of his head, comes within
// `radius` of the line from the camera to the local Isaac's chest, short of Isaac himself, or
// stands right against the camera. The game's own camera fade then fades him on this screen.
#include <cmath>

namespace coop_camfade {

constexpr float kBodyLow = 0.2f, kBodyHigh = 1.9f;   // the capsule over his feet (metres)
constexpr float kTargetHeight = 1.4f;                // the local Isaac's chest
constexpr float kDefaultRadius = 0.55f;
constexpr float kCloseFactor = 1.8f;                 // nearer the camera than radius x this: faded however he stands

struct V3 { float x, y, z; };
inline V3 Sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 Add(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 Mul(V3 a, float k) { return {a.x * k, a.y * k, a.z * k}; }
inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Clamp01(float t) { return t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t; }

// The shortest distance between the segments p0-p1 and q0-q1.
inline float SegmentDistance(V3 p0, V3 p1, V3 q0, V3 q1) {
    const V3 d1 = Sub(p1, p0), d2 = Sub(q1, q0), r = Sub(p0, q0);
    const float a = Dot(d1, d1), e = Dot(d2, d2), f = Dot(d2, r);
    float s = 0.0f, t = 0.0f;
    if (a <= 1e-8f && e <= 1e-8f) return std::sqrt(Dot(r, r));
    if (a <= 1e-8f) {
        t = Clamp01(f / e);
    } else {
        const float c = Dot(d1, r);
        if (e <= 1e-8f) {
            s = Clamp01(-c / a);
        } else {
            const float b = Dot(d1, d2), denom = a * e - b * b;
            s = denom > 1e-8f ? Clamp01((b * f - c * e) / denom) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0.0f) { t = 0.0f; s = Clamp01(-c / a); }
            else if (t > 1.0f) { t = 1.0f; s = Clamp01((b - c) / a); }
        }
    }
    const V3 diff = Sub(Add(p0, Mul(d1, s)), Add(q0, Mul(d2, t)));
    return std::sqrt(Dot(diff, diff));
}

inline bool Finite(const float* p) { return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]); }

// cam: the camera; isaac: the local Isaac's feet; other: the other player's feet.
inline bool Blocks(const float* cam, const float* isaac, const float* other, float radius = kDefaultRadius) {
    if (!cam || !isaac || !other || !Finite(cam) || !Finite(isaac) || !Finite(other) || !(radius > 0.0f)) return false;
    const V3 c{cam[0], cam[1], cam[2]};
    const V3 target{isaac[0], isaac[1] + kTargetHeight, isaac[2]};
    const V3 low{other[0], other[1] + kBodyLow, other[2]}, high{other[0], other[1] + kBodyHigh, other[2]};
    // right against the camera
    if (SegmentDistance(c, c, low, high) < radius * kCloseFactor) return true;
    // on the line of sight, short of Isaac (the last 0.4 m are his own body: a partner behind him never counts)
    const V3 toTarget = Sub(target, c);
    const float length = std::sqrt(Dot(toTarget, toTarget));
    if (length < 0.5f) return false;
    const V3 end = Add(c, Mul(toTarget, (length - 0.4f) / length));
    return SegmentDistance(c, end, low, high) < radius;
}

}  // namespace coop_camfade
