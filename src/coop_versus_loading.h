// Dead Space 2 United by Richard Hafer.
#pragma once

namespace coop_versus_loading {
enum class Phase { Idle, Leaving, Loading, Arrived, Returning };
struct State {
    bool network = false, experimental = false, versus = false, authorized = false;
    Phase phase = Phase::Idle;
    bool newMatch = false, aborted = false, playing = false, ready = false;
};
inline bool Hold(const State& s) {
    if (!s.network || !s.experimental || !s.versus || !s.authorized) return false;
    if (s.phase != Phase::Loading && s.phase != Phase::Arrived) return false;
    if (!s.newMatch && (s.aborted || !s.playing)) return false;
    // Loading and first arrival cannot inherit the previous round's ready bit.
    return s.phase == Phase::Loading || s.newMatch || !s.ready;
}
}
