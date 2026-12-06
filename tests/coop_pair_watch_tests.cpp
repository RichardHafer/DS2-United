// Dead Space 2 United by Richard Hafer.
#include "../src/coop_pair_watch.h"
#include <cassert>
#include <cstdio>

int main() {
    coop_pair_watch::Table table;
    unsigned gone = 0;
    auto retire = [&](const coop_pair_watch::Entry&) { ++gone; };
    assert(!table.Observe(0));
    for (unsigned i = 1; i <= 16; ++i) assert(table.Observe(i));
    assert(!table.Observe(17));
    table.Begin();
    table.Observe(1)->snapshot[0] = 123;
    table.End(false, retire);
    assert(!gone && table.Observe(2));
    table.Begin();
    table.Observe(1);
    table.End(true, retire);
    assert(gone == 15 && table.Observe(1)->snapshot[0] == 123);
    assert(table.Observe(17));
    table.Begin();
    table.End(true, retire);
    assert(gone == 17);
    auto reused = table.Observe(1);
    assert(reused && !reused->captured && reused->snapshot[0] == 0);
    std::puts("coordinator watch lifecycle tests passed");
}
