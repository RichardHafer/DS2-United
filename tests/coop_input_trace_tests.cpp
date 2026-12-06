// Dead Space 2 United by Richard Hafer.
// Input traces: the rolling log budget and the behaviour bit names.
#include <cassert>
#include <cstdio>
#include <cstring>
#include "../src/coop_input_trace.h"

namespace {
using namespace coop_input_trace;

void Budgets() {
    Budget b;
    for (int i = 0; i < 3; ++i) assert(b.Take(1000, 3, 1000, 10));
    assert(!b.Take(1500, 3, 1000, 10) && b.skipped == 1);
    assert(b.Take(2000, 3, 1000, 10));   // a new window
    assert(b.Take(2999, 3, 1000, 10) && b.Take(2999, 3, 1000, 10) && !b.Take(2999, 3, 1000, 10));
    for (uint32_t t = 4000; b.used < 10; t += 1000) assert(b.Take(t, 3, 1000, 10));
    assert(!b.Take(100000, 3, 1000, 10));   // the total is spent for good
    Budget wrap;
    wrap.Take(0xFFFFFF00u, 1, 1000, 10);
    assert(!wrap.Take(0xFFFFFF10u, 1, 1000, 10) && wrap.Take(0x00000400u, 1, 1000, 10));   // GetTickCount wraps
}

void Names() {
    char s[160];
    FormatBehaviour(0x2180, s, sizeof(s));
    assert(std::strcmp(s, "aiming, aim pose, FIRING_TK") == 0);
    FormatBehaviour(0x01000000, s, sizeof(s));
    assert(std::strcmp(s, "RESTOREAIM") == 0);
    FormatBehaviour(0, s, sizeof(s));
    assert(std::strcmp(s, "none") == 0);
    FormatBehaviour(1ull << 45 | 1ull << 50, s, sizeof(s));
    assert(std::strcmp(s, "stationary shooting, bit 50") == 0);
    char tiny[8];
    FormatBehaviour(0x2180, tiny, sizeof(tiny));
    assert(std::strlen(tiny) < sizeof(tiny));
    assert(std::strcmp(TkTransitionName(14), "TK_FAILED") == 0 && !TkTransitionName(3));
}
}  // namespace

int main() {
    Budgets();
    Names();
    std::puts("coop_input_trace_tests: ok");
    return 0;
}
