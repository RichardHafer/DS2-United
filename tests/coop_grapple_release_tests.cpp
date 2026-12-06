// Dead Space 2 United by Richard Hafer.
#include "../src/coop_grapple_release.h"

#include <cassert>
#include <cstdio>
#include <cstring>

using namespace coop_grapple;

int main() {
    Situation s;
    s.hasTarget = true;
    s.targetDead = true;

    // a plain single player death reloads: the game keeps its own way
    Verdict v = Decide(s);
    assert(v.action == Action::Original && v.why == Why::DeathIsFinal);

    // survival, a respawn map, bots or a partner: the dead victim releases the necro
    s.survival = true;
    v = Decide(s);
    assert(v.action == Action::NotDead && v.why == Why::TargetDead);
    s.survival = false;
    s.respawnMap = true;
    assert(Decide(s).action == Action::NotDead);
    s.respawnMap = false;
    s.bots = true;
    assert(Decide(s).action == Action::NotDead);
    s.bots = false;
    s.network = true;
    assert(Decide(s).action == Action::NotDead);

    // a living victim gives the same answer the game would
    s.targetDead = false;
    v = Decide(s);
    assert(v.action == Action::NotDead && v.why == Why::TargetAlive);

    // the multiplayer bit, no target or the switch off: untouched
    s.multiplayerBit = true;
    assert(Decide(s).action == Action::Original && Decide(s).why == Why::Multiplayer);
    s.multiplayerBit = false;
    s.hasTarget = false;
    assert(Decide(s).action == Action::Original && Decide(s).why == Why::NoTarget);
    s.hasTarget = true;
    s.enabled = false;
    assert(Decide(s).action == Action::Original && Decide(s).why == Why::Off);

    for (unsigned i = 0; i < static_cast<unsigned>(Why::Count); ++i) assert(std::strcmp(WhyName(static_cast<Why>(i)), "?") != 0);
    assert(std::strcmp(WhyName(Why::Count), "?") == 0);
    std::puts("coop_grapple_release_tests: ok");
    return 0;
}
