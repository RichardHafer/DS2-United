// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cstdint>

namespace coop_versus_ready {
enum Capability : uint32_t {
    Experimental = 1u << 0, Necro = 1u << 1, Teams = 1u << 2,
    Match = 1u << 3, MpBits = 1u << 4, Scoring = 1u << 5,
    Rounds = 1u << 6, Respawn = 1u << 7, TeamGroups = 1u << 8,
    Checkpoint = 1u << 9, NativeStart = 1u << 10, Objectives = 1u << 11,
    Spawns = 1u << 12, LoadingGuard = 1u << 13
};
constexpr uint32_t kRequired = (1u << 14) - 1;
inline uint32_t Missing(uint32_t available) { return kRequired & ~available; }
inline bool BothTeams(unsigned players, unsigned humansWanted) {
    if (players < 2 || players > 8) return false;
    const unsigned humans = humansWanted ? humansWanted : (players + 1) / 2;
    return humans > 0 && humans < players;
}
inline const char* Reason(uint32_t missing) {
    if (missing & Experimental) return "Versus is not enabled";
    if (missing & Necro) return "the playable necromorph module is not ready";
    if (missing & Teams) return "the native team hooks are not ready";
    if (missing & Match) return "the Versus match module is not installed";
    if (missing & MpBits) return "the multiplayer lifecycle hooks are not ready";
    if (missing & Scoring) return "the Versus scoring hooks are not ready";
    if (missing & Rounds) return "the Versus round hooks are not ready";
    if (missing & Respawn) return "the native respawn hooks are not ready";
    if (missing & TeamGroups) return "the Versus team groups are not ready";
    if (missing & Checkpoint) return "checkpoint restart is not ready for the side swap";
    if (missing & NativeStart) return "the native round start barrier is not ready";
    if (missing & Objectives) return "the native objective ownership hooks are not ready";
    if (missing & Spawns) return "the authored Versus spawn bridge is not ready";
    if (missing & LoadingGuard) return "the loading input and damage guards are not ready";
    return "ready";
}
inline const char* Fix(uint32_t missing) {
    if (missing & Experimental) return "enable [Versus] Experimental on every participating PC";
    if (missing & Necro) return "enable [Necro] Enabled and check the necromorph hook diagnostics";
    return "check DS2United.log for disabled components or failed hook signatures before starting Versus";
}
} // namespace coop_versus_ready
