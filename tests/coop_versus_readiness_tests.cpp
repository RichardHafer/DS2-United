// Dead Space 2 United by Richard Hafer.
#include "../src/coop_versus_readiness.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    using namespace coop_versus_ready;
    assert(Missing(0) == kRequired);
    assert(Missing(kRequired) == 0);
    assert(Missing(0xFFFFFFFFu) == 0);
    for (uint32_t bit = 1; bit && bit <= kRequired; bit <<= 1) {
        if (!(kRequired & bit)) continue;
        const uint32_t missing = Missing(kRequired & ~bit);
        assert(missing == bit);
        assert(std::strcmp(Reason(missing), "ready") != 0);
        assert(Fix(missing)[0]);
    }
    assert(std::strcmp(Reason(0), "ready") == 0);
    assert(std::strstr(Reason(Missing(0)), "not enabled"));
    assert(!BothTeams(0, 0) && !BothTeams(1, 0));
    for (unsigned players = 2; players <= 8; ++players) {
        assert(BothTeams(players, 0));
        assert(BothTeams(players, 1));
        assert(BothTeams(players, players - 1));
        assert(!BothTeams(players, players));
        assert(!BothTeams(players, players + 1));
    }
    assert(!BothTeams(9, 0));
    std::puts("Versus readiness: every missing prerequisite blocks launch");
}
