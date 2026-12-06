// Dead Space 2 United by Richard Hafer.
#include "../src/generated_versus_objectives.h"
#include <cassert>
#include <cstdio>
int main() {
    namespace c = coop_versus_catalog;
    const unsigned expected[] = {3,4,0,0,2,3,3};
    for (unsigned map=0; map<7; ++map) {
        unsigned items=0, locks=0;
        for (const auto& item : c::kItems) {
            if (!(item.maps & (1u<<map))) { assert(!c::Find(c::kItems,map,item.guid)); continue; }
            ++items;
            assert(item.guid == item.shared);
            assert(c::Find(c::kItems,map,item.guid) == &item);
            unsigned matching=0;
            for (const auto& lock : c::kLocks) if ((lock.maps & (1u<<map)) && lock.shared == item.shared) {
                assert(lock.type == item.type && lock.unlock); ++matching;
            }
            assert(matching == 1);
            auto collision=item.guid; collision.words[3]^=1;
            assert(!c::Find(c::kItems,map,collision));
        }
        for (const auto& lock : c::kLocks) if (lock.maps & (1u<<map)) ++locks;
        assert(items == expected[map] && locks == expected[map]);
    }
    assert(!c::Find(c::kItems,7,c::kItems[0].guid));
    for (const auto& a : c::kItems) for (const auto& b : c::kItems)
        assert((a.type == b.type) == (a.shared == b.shared));
    std::puts("objective catalog: full GUID identity, type uniqueness and seven-map coverage passed");
}
