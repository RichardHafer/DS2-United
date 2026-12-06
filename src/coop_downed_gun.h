// Dead Space 2 United by Richard Hafer.
#pragma once
// Pure rules of shooting while downed ([Downed] Shooting, runtime_coop_downed_gun.inc): which
// weapons may fire from the floor and how, the behaviour bits the module owns, shots seen in the
// clip, the lying pose and the aim error between the crosshair and the gun. No game memory here.
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace coop_downed_gun {
// Same order as coop_bot::Gun (runtime_coop_bot.inc GunKind).
enum class Weapon : uint8_t { None = 0, PlasmaCutter, LineGun, Javelin, PulseRifle, Ripper, Detonator, SeekerRifle, Flamethrower, ForceGun, ContactBeam, RivetGun, Other, Count };
inline const char* WeaponName(Weapon w) {
    static const char* const kNames[] = {"none", "plasma cutter", "line gun", "javelin gun", "pulse rifle", "ripper", "detonator", "seeker rifle",
                                         "flamethrower", "force gun", "contact beam", "rivet gun", "other item"};
    const unsigned i = static_cast<unsigned>(w);
    return i < static_cast<unsigned>(Weapon::Count) ? kNames[i] : "?";
}
// The module fires the gun's own Item::Use once per press (automatic: again while held and ready).
// Weapons whose fire is a held stream or a held blade need StopFire or a release the game's fire
// state sends; called without it they keep firing or hang, so they do not fire from the floor.
struct FirePolicy { bool allowed = false, automatic = false, twoHanded = false; const char* why = ""; };
inline FirePolicy PolicyFor(Weapon w) {
    FirePolicy p;
    switch (w) {
        case Weapon::PlasmaCutter: case Weapon::RivetGun: p.allowed = true; break;
        case Weapon::LineGun: case Weapon::Javelin: case Weapon::Detonator: case Weapon::SeekerRifle: case Weapon::ForceGun:
            p.allowed = true; p.twoHanded = true; break;
        case Weapon::PulseRifle: p.allowed = true; p.automatic = true; p.twoHanded = true; break;
        case Weapon::Flamethrower: p.why = "a held stream that only the fire state stops"; p.twoHanded = true; break;
        case Weapon::Ripper: p.why = "a held blade that only the fire state releases"; break;
        case Weapon::ContactBeam: p.why = "a charge that only the fire state builds"; p.twoHanded = true; break;
        case Weapon::None: p.why = "no gun in hand"; break;
        default: p.why = "not a known gun (flashlight, an unknown weapon)"; break;
    }
    return p;
}
// Fire now? Single shots on the press, automatic ones while held; the gun's own rate gate decides.
inline bool WantsShot(const FirePolicy& p, bool pressed, bool held, bool gunReady) {
    if (!p.allowed || !gunReady) return false;
    return pressed || (p.automatic && held);
}

// The hit that downs Isaac starts PlayerPainSM (ctor 0x00880930), which switches the upper-body
// bits & 0xEF off and leaves only once the clip on the body is done.
constexpr uint32_t kSwitchBit = 8;
inline bool PainHolds(uint32_t upperBits) { return (upperBits & kSwitchBit) == 0; }

// Behaviour bits (PlayerUpperBodyInfo, PlayerLogicalInfo, PlayerLowerBodyInfo): only bits that
// were enabled when the module disabled them are its own, and only those are enabled again.
inline uint32_t OwnedBits(uint32_t wanted, uint32_t enabledNow) { return wanted & enabledNow; }
// Bits of ours the game switched back on since: disabled again.
inline uint32_t Reasserted(uint32_t owned, uint32_t enabledNow) { return owned & enabledNow; }

// Shots from the clip count of the gun in hand.
struct ClipWatch {
    int last = -1;
    uint32_t shots = 0, refills = 0;
    // +n rounds fired, -1 the clip grew, 0 nothing.
    int Feed(int clip) {
        if (clip < 0 || clip > 1000) return 0;
        const int before = last;
        last = clip;
        if (before < 0 || clip == before) return 0;
        if (clip < before) { shots += static_cast<uint32_t>(before - clip); return before - clip; }
        ++refills;
        return -1;
    }
    void Reset() { last = -1; }
};

// What the lying body shows while the gun is ready.
enum class Pose : uint8_t { Idle = 0, Aim, Fire, Count };
inline const char* PoseName(Pose p) { return p == Pose::Aim ? "aim" : p == Pose::Fire ? "fire" : p == Pose::Idle ? "idle" : "?"; }
// A shot's clip runs its time out; then the aim button decides.
inline Pose PickPose(bool aiming, uint32_t sinceShotMs, uint32_t fireMs, bool shotSeen) {
    if (shotSeen && sinceShotMs < fireMs) return Pose::Fire;
    return aiming ? Pose::Aim : Pose::Idle;
}

// --- aim error ---
inline float Length(const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
inline bool Normalize(float* v) {
    const float l = Length(v);
    if (!(l > 1e-6f) || !std::isfinite(l)) return false;
    v[0] /= l; v[1] /= l; v[2] /= l;
    return true;
}
inline float AngleDeg(const float* a, const float* b) {
    const float la = Length(a), lb = Length(b);
    if (!(la > 1e-6f) || !(lb > 1e-6f)) return 180.0f;
    float d = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);
    d = d > 1.0f ? 1.0f : d < -1.0f ? -1.0f : d;
    return std::acos(d) * 57.29578f;
}
// Distance of a point from a ray (origin, unit direction); a point behind the origin is far away.
inline float RayDistance(const float* origin, const float* dir, const float* p) {
    const float d[3] = {p[0] - origin[0], p[1] - origin[1], p[2] - origin[2]};
    const float along = d[0] * dir[0] + d[1] * dir[1] + d[2] * dir[2];
    if (along < 0.0f) return 1e9f;
    const float q[3] = {d[0] - dir[0] * along, d[1] - dir[1] * along, d[2] - dir[2] * along};
    return Length(q);
}
// Axis 0..5: +row0, -row0, +row1, -row1, +row2, -row2 of a row-major 4x4 entity matrix.
inline void AxisOf(const float* m, int axis, float* out) {
    const int row = (axis >> 1) & 3;
    const float s = (axis & 1) ? -1.0f : 1.0f;
    for (int k = 0; k < 3; ++k) out[k] = m[row * 4 + k] * s;
}
// Yaw of the camera against the body's facing, flat, 0..180 degrees.
inline float RelativeYawDeg(const float* bodyForward, const float* cameraForward) {
    const float a[3] = {bodyForward[0], 0.0f, bodyForward[2]}, b[3] = {cameraForward[0], 0.0f, cameraForward[2]};
    return AngleDeg(a, b);
}
inline float PitchDeg(const float* forward) {
    const float l = Length(forward);
    if (!(l > 1e-6f)) return 0.0f;
    float s = forward[1] / l;
    s = s > 1.0f ? 1.0f : s < -1.0f ? -1.0f : s;
    return std::asin(s) * 57.29578f;
}
// Error by how far the camera looks away from the body's facing: where the lying aim follows.
struct AimStats {
    static constexpr int kBins = 5;
    static int Bin(float relYaw) { return relYaw < 30.0f ? 0 : relYaw < 60.0f ? 1 : relYaw < 90.0f ? 2 : relYaw < 135.0f ? 3 : 4; }
    static const char* BinName(int b) {
        static const char* const kNames[kBins] = {"0-30", "30-60", "60-90", "90-135", "135-180"};
        return b >= 0 && b < kBins ? kNames[b] : "?";
    }
    double sum[kBins]{};
    float worst[kBins]{};
    uint32_t frames[kBins]{};
    void Feed(float relYaw, float error) {
        const int b = Bin(relYaw);
        sum[b] += error;
        if (error > worst[b]) worst[b] = error;
        ++frames[b];
    }
    float Mean(int b) const { return frames[b] ? static_cast<float>(sum[b] / frames[b]) : 0.0f; }
    uint32_t Total() const {
        uint32_t n = 0;
        for (uint32_t f : frames) n += f;
        return n;
    }
    void Format(char* out, size_t size) const {
        size_t used = 0;
        out[0] = 0;
        for (int b = 0; b < kBins; ++b) {
            if (!frames[b]) continue;
            const int n = std::snprintf(out + used, size - used, "%s%s: %.1f/%.1f (%u)", used ? ", " : "", BinName(b), Mean(b), worst[b], frames[b]);
            if (n <= 0 || used + static_cast<size_t>(n) >= size) break;
            used += static_cast<size_t>(n);
        }
    }
};
}  // namespace coop_downed_gun
