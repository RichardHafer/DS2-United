// Dead Space 2 United by Richard Hafer.
#pragma once
// Pure logic of the emote wheel (runtime_coop_emotes.inc): the INI pages, stick and
// mouse to a wheel slot, standing still, the wheel's open, select and release rules,
// why a running emote ends, and the network packet. No game memory is touched here.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace coop_emotes {
constexpr int kSlots = 8, kMaxPages = 160;

// The engine's HashString_SDBM: A-Z lowered, h = h * 65599 + c. State ids are this hash.
inline uint32_t Sdbm(const char* text) {
    uint32_t h = 0;
    for (const char* c = text; c && *c; ++c) h = h * 0x1003Fu + static_cast<uint32_t>(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c);
    return h;
}

// --- pages ---
// [Emotes] Page1..Page4: "Name|Label:state[:loop], Label:state, ..." with up to eight entries,
// slot 1 at the top and clockwise from there. "-" or nothing between commas leaves a slot empty.
struct Entry { char label[24]; char state[64]; uint32_t id; bool loop; };
struct Page { char name[24]; Entry entries[kSlots]; int count; };
inline bool Filled(const Entry& e) { return e.state[0] != 0; }

inline void TrimSpan(const char*& b, const char*& e) {
    while (b < e && (*b == ' ' || *b == '\t')) ++b;
    while (e > b && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) --e;
}
inline bool StateChar(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
inline void Note(char* error, size_t size, const char* text, const char* b, const char* e) {
    if (!error || !size || error[0]) return;
    std::snprintf(error, size, "%s '%.*s'", text, static_cast<int>(e - b), b);
}
// One entry "Label:state[:loop]" into e. False and an error note when it is not one.
inline bool ParseEntry(const char* b, const char* e, Entry& out, char* error, size_t errorSize) {
    out = Entry{};
    TrimSpan(b, e);
    if (b == e || (e - b == 1 && *b == '-')) return true;   // an empty slot
    const char* colon = b;
    while (colon < e && *colon != ':') ++colon;
    if (colon == e) { Note(error, errorSize, "no ':' in", b, e); return false; }
    const char* lb = b;
    const char* le = colon;
    TrimSpan(lb, le);
    const char* sb = colon + 1;
    const char* se = sb;
    while (se < e && *se != ':') ++se;
    const char* flag = se < e ? se + 1 : e;
    const char* fe = e;
    TrimSpan(sb, se);
    TrimSpan(flag, fe);
    if (sb == se || se - sb >= static_cast<std::ptrdiff_t>(sizeof(out.state))) { Note(error, errorSize, "no state name in", b, e); return false; }
    for (const char* c = sb; c < se; ++c)
        if (!StateChar(*c)) { Note(error, errorSize, "bad state name in", b, e); return false; }
    if (flag < fe) {
        const size_t n = static_cast<size_t>(fe - flag);
        if (!((n == 4 && _strnicmp(flag, "loop", 4) == 0) || (n == 4 && _strnicmp(flag, "once", 4) == 0))) {
            Note(error, errorSize, "the third part is neither loop nor once in", b, e);
            return false;
        }
        out.loop = n == 4 && _strnicmp(flag, "loop", 4) == 0;
    }
    size_t n = 0;
    for (const char* c = lb; c < le && n + 1 < sizeof(out.label); ++c)
        if (*c >= 32 && *c <= 126) out.label[n++] = *c;
    out.label[n] = 0;
    std::memcpy(out.state, sb, static_cast<size_t>(se - sb));
    out.state[se - sb] = 0;
    if (!n) std::snprintf(out.label, sizeof(out.label), "%.23s", out.state);
    out.id = Sdbm(out.state);
    return true;
}
// A whole page. Returns the number of entries it could not read (the rest is kept).
inline int ParsePage(const char* text, Page& out, char* error, size_t errorSize) {
    out = Page{};
    if (error && errorSize) error[0] = 0;
    if (!text) return 0;
    const char* end = text + std::strlen(text);
    const char* bar = std::strchr(text, '|');
    const char* nb = text;
    const char* ne = bar ? bar : end;
    TrimSpan(nb, ne);
    size_t n = 0;
    for (const char* c = nb; c < ne && n + 1 < sizeof(out.name); ++c)
        if (*c >= 32 && *c <= 126) out.name[n++] = *c;
    out.name[n] = 0;
    if (!bar) return 0;
    int bad = 0, slot = 0;
    const char* at = bar + 1;
    while (at <= end && slot < kSlots) {
        const char* comma = at;
        while (comma < end && *comma != ',') ++comma;
        Entry e{};
        if (ParseEntry(at, comma, e, error, errorSize)) {
            out.entries[slot] = e;
            if (Filled(e)) ++out.count;
        } else {
            ++bad;
        }
        ++slot;
        if (comma >= end) break;
        at = comma + 1;
    }
    return bad;
}
inline bool PageUsable(const Page& p) { return p.count > 0; }
// The next page with entries, step -1 or +1, wrapping. Stays when no other has any.
inline int CyclePage(int current, int step, const Page* pages, int count) {
    if (count <= 0) return 0;
    for (int i = 1; i <= count; ++i) {
        const int next = ((current + step * i) % count + count) % count;
        if (PageUsable(pages[next])) return next;
    }
    return current;
}
inline int FirstUsablePage(const Page* pages, int count) {
    for (int i = 0; i < count; ++i)
        if (PageUsable(pages[i])) return i;
    return 0;
}

// --- the wheel's geometry ---
// x right, y up. Slot 0 is centred at the top, the others follow clockwise. -1 inside the dead zone.
inline int SectorOf(float x, float y, int sectors, float deadZone) {
    if (sectors <= 0 || !(std::isfinite(x) && std::isfinite(y))) return -1;
    if (std::sqrt(x * x + y * y) < deadZone) return -1;
    constexpr float kTau = 6.2831853f;
    float a = std::atan2(x, y);   // 0 at the top, growing clockwise
    if (a < 0.0f) a += kTau;
    const float width = kTau / static_cast<float>(sectors);
    int s = static_cast<int>((a + width * 0.5f) / width);
    return s % sectors;
}
// The direction of a slot's centre on the screen (y down).
inline void SectorDirection(int slot, int sectors, float& dx, float& dy) {
    const float a = 6.2831853f * static_cast<float>(slot) / static_cast<float>(sectors > 0 ? sectors : 1);
    dx = std::sin(a);
    dy = -std::cos(a);
}
// The mouse as a vector from an anchor that is dragged along once the pointer is farther than
// `radius`: turning back changes the slot at once, however far the mouse went.
struct MouseVector {
    float ax = 0.0f, ay = 0.0f;
    bool set = false;
    void Reset(float x, float y) { ax = x; ay = y; set = true; }
    void Update(float x, float y, float radius, float& dx, float& dy) {
        if (!set) Reset(x, y);
        dx = x - ax;
        dy = y - ay;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (radius > 0.0f && len > radius) {
            const float k = (len - radius) / len;
            ax += dx * k;
            ay += dy * k;
            dx = x - ax;
            dy = y - ay;
        }
    }
};

// --- standing still ---
// Any standing counts once Isaac has not moved for stillMs (0.1 s by default): horizontal speed
// under speedLimit, no vertical motion, no movement input. A jump of more than 2 m between two
// samples (a teleport) counts as moving.
struct Still {
    float last[3]{};
    uint32_t lastAt = 0, movedAt = 0;
    bool have = false;
    void Reset() { *this = Still{}; }
    bool Update(const float* pos, uint32_t now, bool inputMoving, float speedLimit, uint32_t stillMs) {
        if (!have) {
            std::memcpy(last, pos, sizeof(last));
            lastAt = movedAt = now;
            have = true;
            return false;
        }
        if (inputMoving) movedAt = now;
        const uint32_t dt = now - lastAt;
        if (dt > 0) {
            const float dx = pos[0] - last[0], dy = pos[1] - last[1], dz = pos[2] - last[2];
            const float flat = std::sqrt(dx * dx + dz * dz);
            const float seconds = static_cast<float>(dt) / 1000.0f;
            if (flat > 2.0f || flat / seconds > speedLimit || std::fabs(dy) / seconds > 1.0f) movedAt = now;
            std::memcpy(last, pos, sizeof(last));
            lastAt = now;
        }
        return now - movedAt >= stillMs;
    }
    uint32_t StillFor(uint32_t now) const { return have ? now - movedAt : 0; }
};

// --- the wheel ---
struct WheelInput {
    bool keyHeld = false;          // the wheel key, or the pad button past its hold time
    bool still = false;            // Isaac stands still
    const char* blocked = nullptr; // why nothing may start now (a scene, an enemy, a panel); null: free
    bool moving = false;           // movement input this frame (keys or left stick)
    bool cancel = false;           // right mouse button, Escape, B
    bool playNow = false;          // left mouse button or A: play the selection at once
    int pageStep = 0;              // -1 or +1 on the press of a page key or LB/RB
    bool mouseMoved = false;       // the mouse vector changed this frame
    float mx = 0.0f, my = 0.0f;    // the mouse vector, x right, y up, in units of the dead zone's radius
    bool stickValid = false;
    float sx = 0.0f, sy = 0.0f;    // the right stick, -1..1, y up
};
enum class WheelEvent : uint8_t { None, Opened, Closed, Played, Refused };
struct Wheel {
    bool open = false, waiting = false, keyWas = false;
    int page = 0, selected = -1;
    bool byStick = false;
    const char* why = "";          // why it closed or refused
    const char* lastBlock = nullptr;
    int playPage = -1, playSlot = -1;
    int pageSwitches = 0, selectionChanges = 0;
    float stickDeadZone = 0.5f, mouseDeadZone = 1.0f;
    void Close() { open = waiting = false; selected = -1; }
    void Select(int slot, const Page& p) {
        const int want = slot >= 0 && slot < kSlots && Filled(p.entries[slot]) ? slot : -1;
        if (want != selected) { selected = want; ++selectionChanges; }
    }
    WheelEvent Step(const WheelInput& in, const Page* pages, int pageCount) {
        const bool pressed = in.keyHeld && !keyWas;
        keyWas = in.keyHeld;
        if (!open) {
            if (pressed) { waiting = true; lastBlock = nullptr; }
            if (!waiting) return WheelEvent::None;
            if (!in.keyHeld) {
                waiting = false;
                why = lastBlock ? lastBlock : "let go before standing still";
                return WheelEvent::Refused;
            }
            if (in.blocked) { lastBlock = in.blocked; return WheelEvent::None; }
            if (!in.still || in.moving) { lastBlock = "not standing still"; return WheelEvent::None; }
            waiting = false;
            open = true;
            selected = -1;
            byStick = false;
            if (pageCount > 0 && !PageUsable(pages[page])) page = FirstUsablePage(pages, pageCount);
            return WheelEvent::Opened;
        }
        if (in.moving) { Close(); why = "moved"; return WheelEvent::Closed; }
        if (in.blocked) { Close(); why = in.blocked; return WheelEvent::Closed; }
        if (in.cancel) { Close(); why = "cancelled"; return WheelEvent::Closed; }
        if (in.pageStep && pageCount > 0) {
            const int next = CyclePage(page, in.pageStep > 0 ? 1 : -1, pages, pageCount);
            if (next != page) { page = next; ++pageSwitches; }
            selected = -1;
        }
        const Page& p = pages[page < pageCount ? page : 0];
        // The stick keeps its slot when it springs back; the mouse in the middle selects nothing.
        if (in.stickValid && std::sqrt(in.sx * in.sx + in.sy * in.sy) >= stickDeadZone) {
            Select(SectorOf(in.sx, in.sy, kSlots, stickDeadZone), p);
            byStick = true;
        } else if (in.mouseMoved) {
            Select(SectorOf(in.mx, in.my, kSlots, mouseDeadZone), p);
            byStick = false;
        }
        if (in.playNow || !in.keyHeld) {
            if (selected >= 0) {
                playPage = page;
                playSlot = selected;
                Close();
                why = in.playNow ? "picked" : "released";
                return WheelEvent::Played;
            }
            if (!in.keyHeld) { Close(); why = "released with nothing selected"; return WheelEvent::Closed; }
        }
        return WheelEvent::None;
    }
};

// --- a running emote ---
enum class End : uint8_t { None, Moved, Cancelled, Damage, Enemy, Scene, Overridden, Finished, TimeLimit, Gone, Replaced, Paused, Count };
inline const char* EndName(End e) {
    static const char* const kNames[] = {"none", "moved", "cancelled", "damage", "enemy near", "scene", "overridden", "finished", "time limit", "gone", "replaced", "paused"};
    const unsigned i = static_cast<unsigned>(e);
    return i < static_cast<unsigned>(End::Count) ? kNames[i] : "?";
}
// Whether the state from before the emote is played again: not where the game took Isaac over.
inline bool ReplaysSavedState(End e) { return e != End::Overridden && e != End::Scene && e != End::Gone && e != End::Replaced; }
struct RunInput {
    uint32_t elapsedMs = 0;
    uint32_t stateNow = 0, id = 0;
    bool loop = false, animDone = false;
    bool moving = false, cancel = false, damaged = false, enemy = false, scene = false, gone = false, paused = false;
    uint32_t loopLimitMs = 120000, graceMs = 250;
};
inline End Check(const RunInput& r) {
    if (r.gone) return End::Gone;
    if (r.scene) return End::Scene;
    if (r.paused) return End::Paused;
    if (r.damaged) return End::Damage;
    if (r.moving) return End::Moved;
    if (r.cancel) return End::Cancelled;
    if (r.enemy) return End::Enemy;
    if (r.elapsedMs >= r.graceMs && r.stateNow != r.id) return End::Overridden;
    if (!r.loop && r.elapsedMs >= r.graceMs && r.animDone) return End::Finished;
    if (r.loopLimitMs && r.elapsedMs >= r.loopLimitMs) return End::TimeLimit;
    return End::None;
}

// --- bodies the game's idle has to leave alone ---
// Every body playing an emote on this machine (the local Isaac, a bot, a partner's ghost) with
// its state. PlayerIdleSM's idle state plays its idle anim again every frame unless it is the
// playing one; the hook on it asks this set first. Also notes what else set an animation.
struct GuardSet {
    struct Slot { uint32_t entity = 0, id = 0, held = 0, sm = 0, foreign = 0, foreignId = 0, foreignFrom = 0; };
    static constexpr int kMax = 16;
    Slot slots[kMax];
    int count = 0;
    Slot* Find(uint32_t entity) {
        if (!entity || !count) return nullptr;
        for (Slot& s : slots)
            if (s.entity == entity) return &s;
        return nullptr;
    }
    // A body already in the set gets the new state and fresh counters.
    Slot* Add(uint32_t entity, uint32_t id) {
        if (!entity) return nullptr;
        Slot* s = Find(entity);
        if (!s)
            for (Slot& free : slots)
                if (!free.entity) { s = &free; ++count; break; }
        if (!s) return nullptr;
        *s = Slot{};
        s->entity = entity;
        s->id = id;
        return s;
    }
    Slot Remove(uint32_t entity) {
        Slot out{};
        if (Slot* s = Find(entity)) { out = *s; *s = Slot{}; --count; }
        return out;
    }
    void Clear() {
        for (Slot& s : slots) s = Slot{};
        count = 0;
    }
};

// --- bots ---
// A bot joins the leader's emote when it stands near him with nothing to do; chance in percent
// against a roll 0..99.
struct BotView { float distance = 0.0f; bool idle = false, moving = false, busy = false, alive = true; };
inline bool BotMayJoin(const BotView& b, float range, int chance, int roll) {
    return b.alive && b.idle && !b.moving && !b.busy && b.distance <= range && roll < chance;
}
inline uint32_t Roll(uint32_t seed) {
    uint32_t h = seed * 0x9E3779B1u;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return h;
}

// --- the network ---
// Start and stop of an emote, sent twice 150 ms apart; the host relays. actor 0 is the sender's
// own Isaac, 1..3 one of the host's bots.
constexpr uint32_t kMagic = 0x544F4D45u;   // 'EMOT'
constexpr uint8_t kVersion = 1, kStart = 1, kStop = 2;
#pragma pack(push, 1)
struct Packet {
    uint32_t magic;
    uint8_t version, kind, actor, slot;
    uint32_t token;
    uint32_t state;
    uint32_t seq;
    uint8_t page, loop;
    uint16_t reserved;
    uint32_t lengthMs;
    // Were six zero bytes in the first version, so older peers send 0 here and read past it.
    uint32_t audioId;     // coop_emote_audio::AudioId of the sender's file; 0 = no audio
    uint16_t audioSpeed;  // the dancer's sync speed x 1000; 0 = not known when sent
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 34, "emote packet size");
inline bool Valid(const Packet& p) {
    return p.magic == kMagic && p.version == kVersion && (p.kind == kStart || p.kind == kStop) && p.actor <= 3 && p.token != 0;
}
// Copies of one packet (the resend, the relay) are dropped by sender, actor and sequence.
struct Dedup {
    struct Key { uint32_t token = 0, seq = 0; uint8_t actor = 0, kind = 0; };
    Key keys[16];
    unsigned next = 0;
    bool Fresh(const Packet& p) {
        for (const Key& k : keys)
            if (k.token == p.token && k.seq == p.seq && k.actor == p.actor && k.kind == p.kind) return false;
        keys[next % 16] = Key{p.token, p.seq, p.actor, p.kind};
        ++next;
        return true;
    }
    // A late copy of a start whose stop came first must not start anything.
    bool StopSeen(const Packet& p) const {
        for (const Key& k : keys)
            if (k.token == p.token && k.seq == p.seq && k.actor == p.actor && k.kind == kStop) return true;
        return false;
    }
};
}  // namespace coop_emotes
