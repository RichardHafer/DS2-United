// Dead Space 2 United by Richard Hafer.
// The Dead Space 1 suits ported as DS2 uniforms (E:\DS1_Work\ds1_to_ds2\logs_suits\tools\ds1_suit.py).
// Their Uniform records live in the ds1_ch01 level root and their streams in ds1_ch01.toc, so they
// can only be registered while that level is loaded.
#pragma once
#include <cstdint>
#include <cstring>

namespace coop_ds1suits {

struct Suit { const char* name; uint32_t guid[4]; };

// Uniform GUIDs 4453314C-554E4946-<n>-53554954, n = 1..11 in this order.
inline constexpr Suit kSuits[] = {
    {"Engineering RIG Level 1", {0x4453314Cu, 0x554E4946u, 0x00000001u, 0x53554954u}},
    {"Engineering RIG Level 2", {0x4453314Cu, 0x554E4946u, 0x00000002u, 0x53554954u}},
    {"Engineering RIG Level 3", {0x4453314Cu, 0x554E4946u, 0x00000003u, 0x53554954u}},
    {"Engineering RIG Level 4", {0x4453314Cu, 0x554E4946u, 0x00000004u, 0x53554954u}},
    {"Engineering RIG Level 5", {0x4453314Cu, 0x554E4946u, 0x00000005u, 0x53554954u}},
    {"Engineering RIG Level 6", {0x4453314Cu, 0x554E4946u, 0x00000006u, 0x53554954u}},
    {"DS1 Astronaut Suit", {0x4453314Cu, 0x554E4946u, 0x00000007u, 0x53554954u}},
    {"DS1 Obsidian Suit", {0x4453314Cu, 0x554E4946u, 0x00000008u, 0x53554954u}},
    {"DS1 Scorpion Suit", {0x4453314Cu, 0x554E4946u, 0x00000009u, 0x53554954u}},
    {"DS1 Elite Suit", {0x4453314Cu, 0x554E4946u, 0x0000000Au, 0x53554954u}},
    {"DS1 Unitology Suit", {0x4453314Cu, 0x554E4946u, 0x0000000Bu, 0x53554954u}},
};
inline constexpr int kCount = static_cast<int>(sizeof(kSuits) / sizeof(kSuits[0]));
inline constexpr int kLevel1 = 0;

inline int IndexOf(const uint32_t* guid) {
    if (!guid) return -1;
    for (int i = 0; i < kCount; ++i)
        if (std::memcmp(kSuits[i].guid, guid, 16) == 0) return i;
    return -1;
}

// Per suit and level load: what the registration found.
enum class Reg { Already, Registered, NoRecord, Faulted, NotListed };
inline const char* RegName(Reg r) {
    switch (r) {
        case Reg::Already: return "already registered";
        case Reg::Registered: return "registered";
        case Reg::NoRecord: return "FAILED: no Uniform record (level root without the suit rows?)";
        case Reg::Faulted: return "FAILED: RegisterUniform faulted";
        default: return "FAILED: not in the manager's list after RegisterUniform";
    }
}
// before: index in the manager before the call (-1 none); record: spawn info found;
// callFaulted: the RegisterUniform call faulted; after: index after the call.
inline Reg Classify(int before, bool record, bool callFaulted, int after) {
    if (before >= 0) return Reg::Already;
    if (!record) return Reg::NoRecord;
    if (callFaulted) return Reg::Faulted;
    return after >= 0 ? Reg::Registered : Reg::NotListed;
}
inline bool Usable(Reg r) { return r == Reg::Already || r == Reg::Registered; }

// The suit the workshop kit puts on: the DS1 level 1 RIG when the switch is on and it is
// registered, else the DS2 Engineering Suit (true = the DS1 suit).
inline bool KitWearsDs1(bool switchOn, bool level1Usable) { return switchOn && level1Usable; }

}  // namespace coop_ds1suits
