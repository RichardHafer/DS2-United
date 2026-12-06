// Dead Space 2 United by Richard Hafer.
#pragma once
// The game over scoreboard ([Coop] Scoreboard, runtime_coop_scoreboard.inc): pure logic, no game
// memory. Every event is counted by exactly one machine: a kill by the killer's machine, a down
// and a death by the body's owner, a revive by the owner of the body that got up. So a player's
// total is the sum of what each machine counted for him, and every machine sends its own counts
// for every key it has seen something of. Keys: 0..15 the human machines, 0xF0 + n the host's bots.
// A player who left keeps his row: his counts stay with the machines that made them.
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace coop_scoreboard {

constexpr unsigned kMaxSources = 16, kMaxKeys = 24, kWireEntries = 6, kNameBytes = 21;
constexpr uint32_t kMagic = 0x524F4353u;   // 'SCOR'
constexpr uint8_t kVersion = 1;

struct Counts {
    uint16_t kills = 0, deaths = 0, downs = 0, revives = 0;
};
enum class Stat { Kill, Death, Down, Revive };
inline void Add(Counts& c, Stat s) {
    uint16_t* v = s == Stat::Kill ? &c.kills : s == Stat::Death ? &c.deaths : s == Stat::Down ? &c.downs : &c.revives;
    if (*v < 0xFFFF) ++*v;
}

#pragma pack(push, 1)
struct Entry {
    uint8_t key;
    char name[kNameBytes];
    uint16_t kills, deaths, downs, revives;
};
struct Packet {
    uint32_t magic;
    uint8_t version, count, source, reserved;
    uint32_t token, epoch;
    Entry entries[kWireEntries];
};
#pragma pack(pop)
static_assert(sizeof(Entry) == 30, "scoreboard entry size");
static_assert(sizeof(Packet) == 196, "scoreboard packet size");

struct Row {
    uint8_t key = 0;
    bool used = false;
    char name[24] = "";
    Counts by[kMaxSources];   // what each machine counted for this key
    uint32_t lastSeen = 0;    // the tick this key's own machine (or, for a bot, the host) last spoke
};
inline unsigned SourceOf(uint8_t key) { return key >= 0xF0 ? 0u : key & 15u; }   // a bot's own machine is the host

struct Board {
    Row rows[kMaxKeys];
    uint32_t epoch = 1;

    void Reset() {
        for (Row& r : rows) r = Row{};
        ++epoch;
    }
    Row* Find(uint8_t key) {
        for (Row& r : rows)
            if (r.used && r.key == key) return &r;
        return nullptr;
    }
    Row* Take(uint8_t key) {
        if (Row* r = Find(key)) return r;
        for (Row& r : rows)
            if (!r.used) {
                r = Row{};
                r.used = true;
                r.key = key;
                return &r;
            }
        return nullptr;
    }
    // A name the key's own machine gave wins; a name from elsewhere only fills an empty one.
    void Name(uint8_t key, const char* name, bool fromOwner) {
        Row* r = Take(key);
        if (!r || !name || !name[0]) return;
        if (!fromOwner && r->name[0]) return;
        char clean[24];
        size_t n = 0;
        for (const char* c = name; *c && n < 20; ++c)
            if (*c >= 32 && *c <= 126) clean[n++] = *c;
        clean[n] = 0;
        if (n) std::memcpy(r->name, clean, n + 1);
    }
    void Count(unsigned source, uint8_t key, Stat s) {
        Row* r = Take(key);
        if (r && source < kMaxSources) Add(r->by[source], s);
    }
    // A machine's own counts as it sent them: they replace what it sent before.
    void Merge(unsigned source, const Entry& e, uint32_t now) {
        Row* r = Take(e.key);
        if (!r || source >= kMaxSources) return;
        Counts& c = r->by[source];
        c.kills = e.kills;
        c.deaths = e.deaths;
        c.downs = e.downs;
        c.revives = e.revives;
        char name[kNameBytes + 1]{};
        std::memcpy(name, e.name, kNameBytes);
        Name(e.key, name, SourceOf(e.key) == source);
        if (SourceOf(e.key) == source) r->lastSeen = now ? now : 1;
    }
    static Counts Total(const Row& r) {
        Counts t;
        for (const Counts& c : r.by) {
            t.kills = static_cast<uint16_t>(t.kills + c.kills);
            t.deaths = static_cast<uint16_t>(t.deaths + c.deaths);
            t.downs = static_cast<uint16_t>(t.downs + c.downs);
            t.revives = static_cast<uint16_t>(t.revives + c.revives);
        }
        return t;
    }
    // This machine's own counts for the wire, from `from` on (several packets when needed).
    unsigned Fill(unsigned source, Entry* out, unsigned cap, unsigned from, unsigned* next) const {
        unsigned n = 0, i = from;
        for (; i < kMaxKeys && n < cap; ++i) {
            const Row& r = rows[i];
            if (!r.used) continue;
            const Counts& c = r.by[source < kMaxSources ? source : 0];
            const bool own = SourceOf(r.key) == source;
            if (!own && !c.kills && !c.deaths && !c.downs && !c.revives) continue;
            Entry& e = out[n++];
            e = Entry{};
            e.key = r.key;
            std::memcpy(e.name, r.name, std::strlen(r.name) < kNameBytes ? std::strlen(r.name) : kNameBytes);
            e.kills = c.kills;
            e.deaths = c.deaths;
            e.downs = c.downs;
            e.revives = c.revives;
        }
        if (next) *next = i < kMaxKeys ? i : 0;
        return n;
    }
    // The rows sorted for the table: kills, then revives, then fewer deaths.
    unsigned Sorted(const Row** out, unsigned cap) const {
        unsigned n = 0;
        for (const Row& r : rows)
            if (r.used && n < cap) out[n++] = &r;
        for (unsigned i = 1; i < n; ++i)
            for (unsigned j = i; j > 0 && Before(*out[j], *out[j - 1]); --j) {
                const Row* t = out[j];
                out[j] = out[j - 1];
                out[j - 1] = t;
            }
        return n;
    }
    static bool Before(const Row& a, const Row& b) {
        const Counts x = Total(a), y = Total(b);
        if (x.kills != y.kills) return x.kills > y.kills;
        if (x.revives != y.revives) return x.revives > y.revives;
        if (x.deaths != y.deaths) return x.deaths < y.deaths;
        return a.key < b.key;
    }
};

// The name shown when no machine gave one.
inline void FallbackName(uint8_t key, char (&out)[24]) {
    if (key >= 0xF0) std::snprintf(out, sizeof(out), "BOT %u", static_cast<unsigned>(key - 0xF0 + 1));
    else std::snprintf(out, sizeof(out), "PLAYER %u", static_cast<unsigned>(key + 1));
}

}  // namespace coop_scoreboard
