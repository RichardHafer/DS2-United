// Dead Space 2 United by Richard Hafer.
#include "../src/coop_versus_start.h"
#include <cassert>
#include <cstdio>
using namespace coop_versus_start;
Message Make(unsigned map) {
    Message result;
    const uint32_t hash = Opening(map), source = 0xDEADBEEF;
    std::memcpy(result.raw, &hash, 4);
    result.raw[4] = 1;
    std::memcpy(result.raw + 8, &source, 4);
    result.flags = 7;
    return result;
}
int main() {
    for (unsigned map = 0; map < 7; ++map) {
        Hold hold;
        Context context{123, 1, map, false};
        const auto message = Make(map);
        Message out;
        assert(hold.Offer(context, message) == Capture::Held);
        assert(hold.Offer(context, message) == Capture::Duplicate);
        assert(!hold.Take(context, out));
        context.ready = true;
        assert(hold.Take(context, out));
        uint32_t source = 1;
        std::memcpy(&source, out.raw + 8, 4);
        assert(!source && !out.raw[4] && out.flags == 7);
        assert(std::memcmp(out.raw, message.raw, 4) == 0);
        assert(hold.Offer(context, message) == Capture::Duplicate);
        assert(!hold.Take(context, out));
        context.round = 2; context.ready = false;
        assert(hold.Offer(context, message) == Capture::Held);
        hold.Sync({});
        context.ready = true;
        assert(!hold.Take(context, out));
    }
    Hold hold;
    Context old{123, 1, 0, false};
    Message out;
    assert(hold.Offer(old, Make(3)) == Capture::Pass);
    assert(hold.Offer(old, Make(0)) == Capture::Held);
    assert(!hold.Take({124, 1, 0, true}, out));
    assert(hold.Offer({124, 1, 3, true}, Make(0)) == Capture::Pass);
    assert(hold.Offer({124, 1, 3, true}, Make(3)) == Capture::Held);
    assert(hold.Take({124, 1, 3, true}, out));
    assert(hold.Offer({}, Make(0)) == Capture::Pass);
    assert(hold.Offer({125, 3, 0, false}, Make(0)) == Capture::Pass);
    assert(!Opening(7));
    std::puts("Versus native start hold tests passed");
}
