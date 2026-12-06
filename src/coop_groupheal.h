// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cmath>
#include <cstdint>

// Group healing: a med pack used by one player heals the others nearby, as in the
// multiplayer. PowerUp::GiftHealth does this natively only on MP levels: the allies get
// m_humanHealingCoeff (0.7) of the user's full heal, BonusHealth * (1 + suit bonus), within
// m_humanHealingRadius (5 m, 3D). No game memory here; runtime_coop_groupheal.inc reads the
// world and calls these.
namespace coop_groupheal {

constexpr float kNativeRadius = 5.0f, kNativeShare = 0.7f;

struct Config {
    bool enabled = false;
    float radius = kNativeRadius;
    float share = kNativeShare;
};
inline float Clamp(float v, float lo, float hi) { return !(v >= lo) ? lo : v > hi ? hi : v; }
inline Config Sanitized(Config c) {
    c.radius = std::isfinite(c.radius) ? Clamp(c.radius, 0.5f, 50.0f) : kNativeRadius;
    c.share = std::isfinite(c.share) ? Clamp(c.share, 0.0f, 2.0f) : kNativeShare;
    return c;
}

// What each ally gets: the user's full heal before it was capped at his own missing health.
inline float AllyAmount(float bonusHealth, float suitBonus, float share) {
    if (!std::isfinite(bonusHealth) || !(bonusHealth > 0.0f) || !std::isfinite(share) || !(share > 0.0f)) return 0.0f;
    if (!std::isfinite(suitBonus) || suitBonus < 0.0f || suitBonus > 10.0f) suitBonus = 0.0f;
    const float a = bonusHealth * (1.0f + suitBonus) * share;
    return a > 1000.0f ? 1000.0f : a;
}

inline bool Finite3(const float* p) { return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]); }
inline bool InRange(const float* a, const float* b, float radius, float* distance = nullptr) {
    if (!Finite3(a) || !Finite3(b) || !(radius > 0.0f)) return false;
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (distance) *distance = d;
    return d < radius;
}

enum class Refuse : uint8_t { None = 0, Source, NoHealth, Dead, Downed, Full, TooFar, NoPosition, SetHealthFailed, Count };
inline const char* RefuseName(Refuse r) {
    static const char* const kNames[] = {"healed", "the user", "no health component", "dead", "downed", "full health", "too far", "no position", "SetHealth failed"};
    const unsigned i = static_cast<unsigned>(r);
    return i < static_cast<unsigned>(Refuse::Count) ? kNames[i] : "?";
}

struct Target {
    bool source = false, hasHealth = false, dead = false, downed = false, hasPos = false;
    float health = 0.0f, max = 0.0f, distance = 0.0f;
};
// HealthComponent flags +0xC4: bit 1 dead, bit 0 alive at zero (the same rule SetHealth uses).
inline bool DeadByFlags(uint8_t flags, float health) { return (flags & 2) || (!(health > 0.0f) && !(flags & 1)); }
inline Refuse Decide(const Target& t, float radius) {
    if (t.source) return Refuse::Source;
    if (!t.hasHealth || !(t.max > 0.0f) || !std::isfinite(t.health)) return Refuse::NoHealth;
    if (t.dead || !(t.health > 0.0f)) return Refuse::Dead;
    if (t.downed) return Refuse::Downed;   // revived by holding use, never by a med pack
    if (!t.hasPos) return Refuse::NoPosition;
    if (!(t.distance < radius)) return Refuse::TooFar;
    if (!(t.health < t.max)) return Refuse::Full;
    return Refuse::None;
}
inline float NewHealth(float health, float max, float amount) {
    const float n = health + (amount > 0.0f ? amount : 0.0f);
    return n > max ? max : n;
}

// One heal for the other machines: each heals only what it owns (its Isaac, the host its bots).
constexpr uint32_t kMagic = 0x4C454847u;   // 'GHEL'
constexpr uint8_t kVersion = 1;
#pragma pack(push, 1)
struct Packet {
    uint32_t magic;
    uint8_t version, source;   // source: machine index, or 0xF0 + n for the host's bot n
    uint16_t reserved;
    uint32_t token, seq;
    float pos[3];
    float amount, radius;
    uint16_t pad;
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 38, "group heal packet size");
inline bool Valid(const Packet& p) {
    return p.magic == kMagic && p.version == kVersion && p.token && Finite3(p.pos) && std::isfinite(p.amount) && p.amount > 0.0f &&
           p.amount <= 1000.0f && std::isfinite(p.radius) && p.radius >= 0.5f && p.radius <= 50.0f;
}
// Late and out-of-order copies of one source's heals are dropped (the host relays clients' packets).
inline bool Newer(uint32_t seq, uint32_t last) { return static_cast<int32_t>(seq - last) > 0; }

}  // namespace coop_groupheal
