// Dead Space 2 United by Richard Hafer.
#pragma once
// Decisions behind runtime_script_links.inc: which actor answers a script's lookup of an
// authored GUID, whose death a death message is, what happens to a donor's group and to
// message fields it brought from its own level, and when the hanging fight's fallback is due.
// No game memory is touched here.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ds2_links {

// The engine's name hash (messages, groups, variables): h = h * 0x1003F + lowercase(c).
constexpr uint32_t NameHash(const char* s) {
    uint32_t h = 0;
    for (; *s; ++s) {
        const char c = (*s >= 'A' && *s <= 'Z') ? static_cast<char>(*s + 32) : *s;
        h = h * 0x1003Fu + static_cast<unsigned char>(c);
    }
    return h;
}

enum class Kind : uint8_t { Primary, Copy };

// One arrival of an authored FuncSpawn target: the authored one (replaced or not) or a
// More Enemies / horde / extra spawn copy of it.
struct Member {
    uint32_t actor = 0, vtable = 0, health = 0;
    uint32_t self[4]{};     // the actor's own GUID (+0x24): the donor's for a replacement
    uint32_t source[4]{};   // the authored target it stands for
    uint32_t deathHash = 0;
    uint32_t born = 0;
    long generation = 0;      // the level it was registered in; an older one never answers
    Kind kind = Kind::Primary;
    bool replaced = false;    // a lookup of `source` misses it, only these are redirected
    bool attributed = false;  // its death was counted (or swallowed) once
    bool removed = false;     // taken out by a removal, not killed
};

inline bool SameGuid(const uint32_t* a, const uint32_t* b) { return std::memcmp(a, b, 16) == 0; }

// What the runtime reads about a member right now.
struct Live {
    bool valid = false;    // same object as registered (vtable and GUID)
    bool pending = false;  // already queued for deletion
    bool dying = false;    // health 0 or in the dead state table
};

// Which member answers a lookup of `source` that found nothing: a living replaced
// primary, then a living replaced copy, then a replaced primary that still stands
// (dying). -1 when none qualifies.
template<class LiveFn>
int PickRedirect(const Member* members, size_t count, const uint32_t* source, LiveFn live) {
    int best = -1, bestRank = 99;
    for (size_t i = 0; i < count; ++i) {
        const Member& m = members[i];
        if (!m.actor || !m.replaced || m.removed || !SameGuid(m.source, source)) continue;
        const Live l = live(m);
        if (!l.valid || l.pending) continue;
        const int rank = !l.dying ? (m.kind == Kind::Primary ? 0 : 1) : (m.kind == Kind::Primary ? 2 : 3);
        if (rank < bestRank) { bestRank = rank; best = static_cast<int>(i); }
    }
    return best;
}

// Whose death a send of `hash` is: a dying member of that hash that was not counted
// yet, primaries first. -1 when nothing fits; the caller then falls back to the
// per-hash pass/swallow budget.
template<class LiveFn>
int PickDeath(const Member* members, size_t count, uint32_t hash, LiveFn live) {
    int copy = -1;
    for (size_t i = 0; i < count; ++i) {
        const Member& m = members[i];
        if (!m.actor || !hash || m.deathHash != hash || m.attributed || m.removed) continue;
        const Live l = live(m);
        if (!l.valid || !l.dying) continue;
        if (m.kind == Kind::Primary) return static_cast<int>(i);
        if (copy < 0) copy = static_cast<int>(i);
    }
    return copy;
}

enum class Verdict { None, Pass, Swallow };
inline Verdict VerdictFor(const Member& m) { return m.kind == Kind::Primary ? Verdict::Pass : Verdict::Swallow; }

// The pass/swallow budget of one death hash (runtime_more_enemies.inc HordeSilence):
// a decided send spends from the matching side first so the two stay in step.
inline void Settle(long& passes, long& pending, bool swallowed) {
    long& first = swallowed ? pending : passes;
    long& second = swallowed ? passes : pending;
    if (first > 0) --first;
    else if (second > 0) --second;
}

// The entity group a replacement ends up in: the source's, never the donor's.
struct GroupFix {
    bool leave = false;  // take the donor's group off
    bool join = false;   // add the source's group
};
inline GroupFix DecideGroup(uint32_t donorGroup, uint32_t sourceGroup) {
    GroupFix fix;
    if (donorGroup == sourceGroup) return fix;
    fix.leave = donorGroup != 0 && donorGroup != 0xFFFFFFFFu;
    fix.join = sourceGroup != 0 && sourceGroup != 0xFFFFFFFFu;
    return fix;
}

// A message field the donor sends that its source does not: taken off. A field the
// source carries too stays (the donor is at home).
inline bool LeakToClear(uint32_t donorValue, uint32_t sourceValue) {
    return donorValue != 0 && donorValue != sourceValue;
}

// The hanging fight's own fallback: mm_start_hanging_combat sends the Brute reveal
// after 240 s. Ours sends it earlier unless the reveal already came.
struct Fallback {
    uint32_t startedAt = 0;
    long generation = 0;
    bool armed = false, revealSeen = false, fired = false;
};
inline void ArmFallback(Fallback& f, uint32_t now, long generation) {
    f = Fallback{};
    f.startedAt = now;
    f.generation = generation;
    f.armed = true;
}
inline bool FallbackDue(const Fallback& f, uint32_t now, uint32_t delayMs, long generation) {
    if (!f.armed || f.revealSeen || f.fired || !delayMs || f.generation != generation) return false;
    // signed: a game clock that was set back (a reload) is not a fight that lasted 49 days
    return static_cast<int32_t>(now - f.startedAt) >= static_cast<int32_t>(delayMs);
}

}  // namespace ds2_links
