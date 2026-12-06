// Dead Space 2 United by Richard Hafer.
#pragma once
// Pure helpers of the human's alt fire and kinesis traces (runtime_coop_bot.inc):
// a rolling log budget and the names of the Player's behaviour bits.
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace coop_input_trace {

// At most perWindow lines in any windowMs, and never more than total.
struct Budget {
    uint32_t windowStart = 0, inWindow = 0, used = 0, skipped = 0;
    bool Take(uint32_t now, uint32_t perWindow = 30, uint32_t windowMs = 60000, uint32_t total = 400) {
        if (used >= total) { ++skipped; return false; }
        if (!inWindow || now - windowStart >= windowMs) { windowStart = now; inWindow = 0; }
        if (inWindow >= perWindow) { ++skipped; return false; }
        ++inWindow;
        ++used;
        return true;
    }
};

// Sentient::m_behaviorFlags (PC Player+0x298, 64 bits), BHVFLAGS_* from the Xbox PDB.
inline const char* BehaviourName(unsigned bit) {
    static const char* const kNames[] = {
        "idle", "personality idle", "use item", "custom item anim", "reloading", "switching items", "using object", "aiming",
        "aim pose", "explosion knockdown", "contact beam knockdown", "zg drift", "firing stasis", "FIRING_TK", "shaking off", "tube crawl",
        "turn 180", "melee", "melee bone aim", "dragged", "decompression pull", "ui mode", "weapon select ui", "continuous pain",
        "RESTOREAIM", "retrieve projectile", "mds cannon", "aiming disabled", "upgrade bench", "store", "save game", "died in zg jump",
        "ras head track", "helmet anim", "falling", "hanging", "halo", "halo boost", "solar puzzle", "press and hold switch",
        "zg next to wall", "ground aiming", "kong fight", "prompt aiming", "snared", "stationary shooting"};
    return bit < sizeof(kNames) / sizeof(kNames[0]) ? kNames[bit] : "?";
}

// "aiming, aim pose, FIRING_TK" for the set bits, "none" when nothing is set.
inline void FormatBehaviour(uint64_t bits, char* out, size_t size) {
    if (!size) return;
    out[0] = 0;
    size_t at = 0;
    for (unsigned b = 0; b < 64 && bits; ++b) {
        if (!(bits & (1ull << b))) continue;
        bits &= ~(1ull << b);
        const int n = b < 46 ? std::snprintf(out + at, size - at, "%s%s", at ? ", " : "", BehaviourName(b))
                             : std::snprintf(out + at, size - at, "%sbit %u", at ? ", " : "", b);
        if (n < 0 || static_cast<size_t>(n) >= size - at) { out[size - 1] = 0; return; }
        at += static_cast<size_t>(n);
    }
    if (!at) std::snprintf(out, size, "none");
}

// PlayerFireTKSM transition ids (Xbox PDB TRANSID_*), 0..10 are the base machine's.
inline const char* TkTransitionName(unsigned id) {
    switch (id) {
        case 11: return "drop";
        case 12: return "launch";
        case 13: return "finish anim";
        case 14: return "TK_FAILED";
        case 15: return "TK_SUCCESS";
        case 16: return "retry";
        case 17: return "hold timeout";
        case 18: return "mp mode";
        case 19: return "pain done";
        default: return nullptr;
    }
}

}  // namespace coop_input_trace
