// Dead Space 2 United by Richard Hafer.
#include "../src/coop_versus_loading.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    using namespace coop_versus_loading;
    State s{true, true, true, true, Phase::Loading, true, true, false, true};
    assert(Hold(s)); // A new launch follows the previous aborted/finished match.
    s.phase = Phase::Arrived;
    assert(Hold(s));
    s.newMatch = false;
    assert(!Hold(s));
    s.aborted = false; s.playing = true; s.ready = false;
    assert(Hold(s));
    s.ready = true;
    assert(!Hold(s));
    s.phase = Phase::Loading;
    assert(Hold(s)); // A side swap cannot reuse the previous ready bit.
    s.phase = Phase::Arrived; s.ready = false;
    assert(Hold(s));
    for (Phase phase : {Phase::Idle, Phase::Leaving, Phase::Returning}) {
        s.phase = phase; assert(!Hold(s));
    }
    s.phase = Phase::Arrived;
    s.playing = false; assert(!Hold(s)); // RoundOver and MatchOver.
    s.playing = true; s.aborted = true; assert(!Hold(s));
    s.aborted = false;
    s.network = false; assert(!Hold(s)); s.network = true;
    s.experimental = false; assert(!Hold(s)); s.experimental = true;
    s.versus = false; assert(!Hold(s)); s.versus = true;
    s.authorized = false; assert(!Hold(s));
    std::puts("Versus loading policy tests passed");
}
