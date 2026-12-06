// Dead Space 2 United by Richard Hafer.
#pragma once
// Pure rules of the downed state ([Downed], runtime_coop_downed.inc): who goes down instead of
// dying, the bleed pool, the revive hold and its owner arbitration, downs per life, the reach
// check and the wire layout. No game memory is touched here.
#include <cmath>
#include <cstdint>

namespace coop_downed {
constexpr uint32_t kMaxStepMs = 500;            // one tick never counts more (a load, a clock jump)
constexpr uint32_t kMaxScenePauseMs = 180000;   // scenes hold the pool this long per down at most
constexpr float kDownedHp = 1.0f;               // the health a downed body keeps

enum class State : uint8_t { Up = 0, Falling, Downed, Reviving, GettingUp, Dead, Count };
inline const char* StateName(State s) {
    switch (s) {
        case State::Up: return "up";
        case State::Falling: return "falling";
        case State::Downed: return "downed";
        case State::Reviving: return "reviving";
        case State::GettingUp: return "getting up";
        case State::Dead: return "dead";
        default: return "?";
    }
}
// Lying on the floor: hits drain the pool instead of the health.
inline bool Lying(State s) { return s == State::Downed || s == State::Reviving; }
// Any state the module holds the body in (input, animation, damage).
inline bool Held(State s) { return s != State::Up && s != State::Dead && s < State::Count; }

enum class Mode : uint8_t { Campaign = 0, Survival, Arena, Versus };

struct Config {
    bool enabled = false;
    bool campaign = true, survival = true, arenas = true;
    bool soloWithBots = true;
    bool bots = false;   // [Bot] CampaignDowned
    int maxDowns = 2;
    float bleedSeconds = 45.0f;
    float hitBleedFactor = 0.35f;
    // hits on a downed body: none count right after the fall, at most one per gap, each capped
    uint32_t hitGraceMs = 2000, hitGapMs = 600;
    float maxHitShare = 0.15f;
    bool pauseWhileReviving = true;
    float reviveSeconds = 4.0f;
    float reviveDecayPerSecond = 0.5f;   // share of a full bar lost per second after letting go
    float reviveRangeM = 1.6f;
    float reviveAngleDeg = 70.0f;
    int reviveHealthPercent = 30;
    int resetDownsAbovePercent = 0;
    uint32_t BleedMs() const {
        const float s = bleedSeconds < 1.0f ? 1.0f : bleedSeconds > 600.0f ? 600.0f : bleedSeconds;
        return static_cast<uint32_t>(s * 1000.0f + 0.5f);
    }
    uint32_t ReviveMs() const {
        const float s = reviveSeconds < 0.2f ? 0.2f : reviveSeconds > 60.0f ? 60.0f : reviveSeconds;
        return static_cast<uint32_t>(s * 1000.0f + 0.5f);
    }
};

// --- the decision at a lethal hit ---
enum class Kind : uint8_t { Down = 0, Die, Ignore };
enum class Why : uint8_t {
    Down = 0, NotLethal, AlreadyHeld, Off, BotsOff, ModeOff, Versus, Necro, Scene, Busy, ZeroG, NoDownsLeft, NoHelper, Ds1Level, Count
};
inline const char* WhyName(Why w) {
    static const char* const kNames[] = {"goes down", "not lethal", "already held", "[Downed] Enabled=0", "a bot and [Bot] CampaignDowned=0",
                                         "this mode is switched off", "Versus", "a necromorph body", "a scene or scripted sequence",
                                         "busy (grab, drag or another lower body state)", "zero-G", "no downs left this life", "nobody who could revive",
                                         "DS1 level"};
    const unsigned i = static_cast<unsigned>(w);
    return i < static_cast<unsigned>(Why::Count) ? kNames[i] : "?";
}
struct Situation {
    bool lethal = true;
    bool bot = false;
    State state = State::Up;
    Mode mode = Mode::Campaign;
    bool necro = false, scene = false, busy = false, zeroG = false;
    int downsUsed = 0;
    bool helper = false;
};
struct Decision { Kind kind = Kind::Ignore; Why why = Why::NotLethal; };
inline Decision Decide(const Config& c, const Situation& s) {
    if (s.state != State::Up) return {Kind::Ignore, Why::AlreadyHeld};
    if (!s.lethal) return {Kind::Ignore, Why::NotLethal};
    if (!c.enabled) return {Kind::Die, Why::Off};
    if (s.bot && !c.bots) return {Kind::Die, Why::BotsOff};
    if (s.mode == Mode::Versus) return {Kind::Die, Why::Versus};
    if ((s.mode == Mode::Campaign && !c.campaign) || (s.mode == Mode::Survival && !c.survival) || (s.mode == Mode::Arena && !c.arenas))
        return {Kind::Die, Why::ModeOff};
    if (s.necro) return {Kind::Die, Why::Necro};
    if (s.scene) return {Kind::Die, Why::Scene};
    if (s.busy) return {Kind::Die, Why::Busy};
    if (s.zeroG) return {Kind::Die, Why::ZeroG};
    if (s.downsUsed >= c.maxDowns) return {Kind::Die, Why::NoDownsLeft};
    if (!s.helper) return {Kind::Die, Why::NoHelper};
    return {Kind::Down, Why::Down};
}
// The hit amount that leaves exactly kDownedHp (never negative, never more than the hit).
inline float ClampedAmount(float before, float amount) {
    if (!(amount > 0.0f) || !std::isfinite(amount)) return 0.0f;
    const float room = before - kDownedHp;
    if (!(room > 0.0f)) return 0.0f;
    return amount < room ? amount : room;
}
inline bool Lethal(float before, float amount) { return std::isfinite(before) && std::isfinite(amount) && before - amount <= 0.0f; }

// --- the bleed pool, in game milliseconds ---
struct Pool {
    bool running = false;
    uint32_t totalMs = 0, leftMs = 0, sceneMs = 0, lastSim = 0, hitMs = 0, startSim = 0, lastHitSim = 0;
    uint32_t hits = 0, hitsIgnored = 0;
    bool hitSeen = false;
    void Start(uint32_t ms, uint32_t sim) {
        *this = Pool{};
        running = true;
        totalMs = leftMs = ms ? ms : 1;
        lastSim = startSim = sim;
    }
    void Stop() { *this = Pool{}; }
    // The game time this call drained. paused: being revived with PauseWhileReviving.
    uint32_t Advance(uint32_t sim, bool paused, bool scene) {
        if (!running) return 0;
        const int32_t delta = static_cast<int32_t>(sim - lastSim);
        lastSim = sim;
        uint32_t step = delta > 0 ? static_cast<uint32_t>(delta) : 0;
        if (step > kMaxStepMs) step = kMaxStepMs;
        if (scene && sceneMs < kMaxScenePauseMs) { sceneMs += step; return 0; }
        if (paused) return 0;
        if (step > leftMs) step = leftMs;
        leftMs -= step;
        return step;
    }
    // A hit worth `amount` of `maxHealth` drains factor x share of the whole pool.
    uint32_t Hit(float amount, float maxHealth, float factor) {
        if (!running || !(amount > 0.0f) || !(maxHealth > 0.0f) || !(factor > 0.0f) || !std::isfinite(amount)) return 0;
        double share = static_cast<double>(amount) / maxHealth * factor;
        if (share > 1.0) share = 1.0;
        uint32_t ms = static_cast<uint32_t>(share * totalMs + 0.5);
        if (ms > leftMs) ms = leftMs;
        leftMs -= ms;
        hitMs += ms;
        ++hits;
        return ms;
    }
    // The same with the downed hit rules: nothing within graceMs of the start, at most one hit per
    // gapMs (a puker's vomit lands as a stream of small hits), each at most maxShare of the pool.
    uint32_t Hit(float amount, float maxHealth, float factor, uint32_t sim, uint32_t graceMs, uint32_t gapMs, float maxShare) {
        if (!running) return 0;
        if (static_cast<uint32_t>(sim - startSim) < graceMs || (hitSeen && static_cast<uint32_t>(sim - lastHitSim) < gapMs)) {
            ++hitsIgnored;
            return 0;
        }
        if (!(amount > 0.0f) || !(maxHealth > 0.0f) || !std::isfinite(amount)) return 0;
        hitSeen = true;
        lastHitSim = sim;
        if (maxShare > 0.0f && amount / maxHealth * factor > maxShare) amount = maxShare / factor * maxHealth;
        return Hit(amount, maxHealth, factor);
    }
    bool Empty() const { return running && leftMs == 0; }
    float Left01() const { return running && totalMs ? static_cast<float>(leftMs) / static_cast<float>(totalMs) : 0.0f; }
    uint16_t Wire() const { return static_cast<uint16_t>(Left01() * 65535.0f + 0.5f); }
};

// --- the revive hold on the owner's side ---
// One reviver at a time: the first claim wins; a closer one replaces it only within kTieMs of the
// first claim and before any progress. A reviver whose hold packets stop for timeoutMs is dropped.
constexpr uint8_t kNobody = 0xFF;
constexpr uint32_t kTieMs = 100;
enum class Claim : uint8_t { Taken = 0, Refreshed, Replaced, Refused };
inline const char* ClaimName(Claim c) {
    switch (c) {
        case Claim::Taken: return "taken";
        case Claim::Refreshed: return "refreshed";
        case Claim::Replaced: return "taken over (closer, same moment)";
        default: return "refused (someone else revives)";
    }
}
struct Hold {
    uint8_t reviver = kNobody;
    float distance = 0.0f;
    uint32_t claimedAt = 0, lastAt = 0;   // wall clock (packets)
    uint32_t progressMs = 0, lastSim = 0;
    bool holding = false;
    Claim Ask(uint8_t key, float dist, uint32_t now, uint32_t timeoutMs) {
        if (reviver != kNobody && reviver != key && now - lastAt > timeoutMs) Drop();
        if (reviver == kNobody) {
            reviver = key;
            distance = dist;
            claimedAt = lastAt = now;
            holding = true;
            return Claim::Taken;
        }
        if (reviver == key) { lastAt = now; distance = dist; holding = true; return Claim::Refreshed; }
        if (now - claimedAt <= kTieMs && progressMs == 0 && dist < distance) {
            reviver = key;
            distance = dist;
            claimedAt = lastAt = now;
            holding = true;
            return Claim::Replaced;
        }
        return Claim::Refused;
    }
    void Release(uint8_t key) { if (key == reviver) holding = false; }
    void Drop() { reviver = kNobody; holding = false; distance = 0.0f; claimedAt = lastAt = 0; }
    bool TimedOut(uint32_t now, uint32_t timeoutMs) const { return reviver != kNobody && holding && now - lastAt > timeoutMs; }
    // Game time: progress while held, decay after letting go. True when full.
    bool Advance(uint32_t sim, uint32_t needMs, float decayPerSecond) {
        const int32_t delta = static_cast<int32_t>(sim - lastSim);
        lastSim = sim;
        uint32_t step = delta > 0 ? static_cast<uint32_t>(delta) : 0;
        if (step > kMaxStepMs) step = kMaxStepMs;
        if (holding && reviver != kNobody) {
            progressMs += step;
            if (progressMs >= needMs) { progressMs = needMs; return true; }
            return false;
        }
        const uint32_t loss = static_cast<uint32_t>(decayPerSecond * static_cast<float>(needMs) * static_cast<float>(step) / 1000.0f + 0.5f);
        progressMs = loss >= progressMs ? 0 : progressMs - loss;
        return false;
    }
    void Restart(uint32_t sim) { *this = Hold{}; lastSim = sim; }
    uint8_t Wire(uint32_t needMs) const { return needMs ? static_cast<uint8_t>(progressMs * 255u / needMs) : 0; }
};

// --- downs per life ---
struct Downs {
    int used = 0;
    void Reset() { used = 0; }
    void Note() { ++used; }
    int Left(int maxDowns) const { return maxDowns - used > 0 ? maxDowns - used : 0; }
    // No down left: the next lethal hit kills (shown as the last chance while up).
    bool LastChance(int maxDowns) const { return used >= maxDowns; }
    // Healed above the percent while up wipes the count (0 = never).
    bool HealReset(float health, float maxHealth, int percent) {
        if (percent <= 0 || !(maxHealth > 0.0f) || used == 0) return false;
        if (health * 100.0f < maxHealth * static_cast<float>(percent)) return false;
        used = 0;
        return true;
    }
};
// The next down would be the last one allowed (the one after it kills).
inline bool NextDownIsLast(int used, int maxDowns) { return maxDowns > 0 && used == maxDowns - 1; }

// --- reach: flat distance, height and the reviver's facing ---
inline bool InReach(const float* reviver, const float* forward, const float* body, float rangeM, float angleDeg, float* outDistance = nullptr) {
    const float dx = body[0] - reviver[0], dz = body[2] - reviver[2], dy = body[1] - reviver[1];
    const float flat = std::sqrt(dx * dx + dz * dz);
    if (outDistance) *outDistance = flat;
    if (!(flat <= rangeM) || std::fabs(dy) > 1.5f) return false;
    if (flat < 0.35f) return true;   // standing over him: any facing
    const float fl = std::sqrt(forward[0] * forward[0] + forward[2] * forward[2]);
    if (!(fl > 1e-4f)) return true;
    const float cosA = (dx * forward[0] + dz * forward[2]) / (flat * fl);
    const float limit = std::cos(angleDeg * 3.14159265f / 180.0f);
    return cosA >= limit;
}

// --- watchdog: a held body never stays held longer than this ---
inline uint32_t WatchdogMs(const Config& c) { return c.BleedMs() + c.ReviveMs() + 20000u; }

// --- wire ---
constexpr uint32_t kStateMagic = 0x4E574F44u;    // 'DOWN'
constexpr uint32_t kReviveMagic = 0x56495652u;   // 'RVIV'
constexpr uint8_t kVersion = 1;
enum : uint8_t { kAskStart = 0, kAskHold = 1, kAskCancel = 2 };
#pragma pack(push, 1)
// The owner's state of one body: on every change and 4 Hz while not up. body = machine index of a
// human's Isaac, 0xF0 + n for the host's bot n.
struct StatePacket {
    uint32_t magic;
    uint8_t version, body, state, downs;
    uint32_t token;
    uint16_t bleed;     // pool left, 0..65535
    uint8_t reviver;    // kNobody or the reviver's body key
    uint8_t progress;   // revive progress 0..255
    uint32_t seq;
    uint8_t maxDowns, reserved[8];
};
// A reviver asks the owner of `target`.
struct RevivePacket {
    uint32_t magic;
    uint8_t version, kind, target, reviver;
    uint32_t token;
    uint32_t seq;
    float pos[3];
    float yaw;
    uint8_t reserved[11];
};
#pragma pack(pop)
static_assert(sizeof(StatePacket) == 29, "downed state packet size");
static_assert(sizeof(RevivePacket) == 43, "revive packet size");
inline bool Valid(const StatePacket& p) {
    return p.magic == kStateMagic && p.version == kVersion && p.state < static_cast<uint8_t>(State::Count) && p.token != 0;
}
inline bool Valid(const RevivePacket& p) {
    return p.magic == kReviveMagic && p.version == kVersion && p.kind <= kAskCancel && p.token != 0 && p.target != kNobody && p.reviver != kNobody &&
           p.target != p.reviver && std::isfinite(p.pos[0]) && std::isfinite(p.pos[1]) && std::isfinite(p.pos[2]);
}
// Newer than the last one seen from that sender (sequence numbers wrap).
inline bool Newer(uint32_t seq, uint32_t last) { return static_cast<int32_t>(seq - last) > 0; }

// --- clip time: the units of the anim view's clock (view +0x1C) and seeking ---
// Animated::SetAnimationDynamic takes its start in the units of view +0x1C, which are not proven.
// They are measured at run time from the rate at which the value runs while a clip of known
// length plays at speed 1.
enum class TimeUnit : uint8_t { Unknown = 0, Frames30, Frames60, Seconds, Normalized, Count };
inline const char* TimeUnitName(TimeUnit u) {
    static const char* const kNames[] = {"unknown", "frames at 30 fps", "frames at 60 fps", "seconds", "normalized (0..1)"};
    const unsigned i = static_cast<unsigned>(u);
    return i < static_cast<unsigned>(TimeUnit::Count) ? kNames[i] : "?";
}
// The unit whose rate (per second) is within 20 % of the measured one; Unknown when none or two fit.
inline TimeUnit PickUnit(float ratePerSecond, float clipSeconds) {
    if (!(ratePerSecond > 0.0f) || !std::isfinite(ratePerSecond) || !(clipSeconds > 0.05f)) return TimeUnit::Unknown;
    const float rates[] = {30.0f, 60.0f, 1.0f, 1.0f / clipSeconds};
    const TimeUnit units[] = {TimeUnit::Frames30, TimeUnit::Frames60, TimeUnit::Seconds, TimeUnit::Normalized};
    TimeUnit found = TimeUnit::Unknown;
    int hits = 0;
    for (int i = 0; i < 4; ++i)
        if (std::fabs(ratePerSecond - rates[i]) <= rates[i] * 0.2f) { found = units[i]; ++hits; }
    return hits == 1 ? found : TimeUnit::Unknown;
}
inline float StartValue(TimeUnit u, float fraction, float clipSeconds) {
    const float f = fraction < 0.0f ? 0.0f : fraction > 1.0f ? 1.0f : fraction;
    switch (u) {
        case TimeUnit::Frames30: return f * clipSeconds * 30.0f;
        case TimeUnit::Frames60: return f * clipSeconds * 60.0f;
        case TimeUnit::Seconds: return f * clipSeconds;
        case TimeUnit::Normalized: return f;
        default: return 0.0f;
    }
}
inline float FractionOf(TimeUnit u, float value, float clipSeconds) {
    if (!(clipSeconds > 0.0f) || !std::isfinite(value)) return 0.0f;
    float f = 0.0f;
    switch (u) {
        case TimeUnit::Frames30: f = value / (clipSeconds * 30.0f); break;
        case TimeUnit::Frames60: f = value / (clipSeconds * 60.0f); break;
        case TimeUnit::Seconds: f = value / clipSeconds; break;
        case TimeUnit::Normalized: f = value; break;
        default: return 0.0f;
    }
    return f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
}
// Watches view +0x1C over game time while one known clip runs at speed 1. A reset (the clip
// looped or was replaced) starts the window again.
struct Calibration {
    TimeUnit unit = TimeUnit::Unknown;
    uint32_t id = 0, firstSim = 0, tries = 0;
    float first = 0.0f, last = 0.0f, rate = 0.0f;
    bool open = false;
    static constexpr uint32_t kWindowMs = 400;
    // True when this sample settled the unit.
    bool Feed(uint32_t clip, float value, uint32_t sim, float clipSeconds) {
        if (unit != TimeUnit::Unknown || !std::isfinite(value)) return false;
        if (!open || clip != id || value < last) {
            open = true;
            id = clip;
            first = last = value;
            firstSim = sim;
            return false;
        }
        last = value;
        const uint32_t span = sim - firstSim;
        if (span < kWindowMs) return false;
        rate = (value - first) * 1000.0f / static_cast<float>(span);
        ++tries;
        unit = PickUnit(rate, clipSeconds);
        open = false;
        return unit != TimeUnit::Unknown;
    }
};
// Revive progress 0..1 from the hold, and the anim speed that ends the get-up clip with the hold.
inline float Progress01(uint32_t progressMs, uint32_t needMs) {
    if (!needMs) return 0.0f;
    const float p = static_cast<float>(progressMs) / static_cast<float>(needMs);
    return p < 0.0f ? 0.0f : p > 1.0f ? 1.0f : p;
}
inline float SyncSpeed(float clipSeconds, float reviveSeconds) {
    if (!(clipSeconds > 0.0f) || !(reviveSeconds > 0.0f)) return 1.0f;
    const float s = clipSeconds / reviveSeconds;
    return s < 0.05f ? 0.05f : s > 20.0f ? 20.0f : s;
}
// A cancelled revive falls back from where the get-up was: the fall clip from (1 - p).
inline float FallBackStart(float progress) {
    const float p = progress < 0.0f ? 0.0f : progress > 1.0f ? 1.0f : progress;
    return 1.0f - p;
}
}  // namespace coop_downed
