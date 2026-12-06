// Dead Space 2 United by Richard Hafer.
// Script links without a game: lookups answered with the replacement, deaths counted
// for the authored arrival only, groups, donor fields and the hanging fight fallback.
#include <cassert>
#include <cstdio>
#include <map>
#include "../src/script_links.h"

namespace {
using namespace ds2_links;

const uint32_t kSource[4] = {0x30CA7F54u, 0x055BA5A5u, 0x54544950u, 0x32303153u};
const uint32_t kOther[4] = {0x31CB4953u, 0x7D5CB23Eu, 0x43524F57u, 0x31313048u};
const uint32_t kDonor[4] = {0x6B896871u, 0x27B1DBC6u, 0x4D444E52u, 0x4C4F4F50u};

Member Make(uint32_t actor, const uint32_t* source, const uint32_t* self, Kind kind, uint32_t hash) {
    Member m;
    m.actor = actor;
    std::memcpy(m.source, source, 16);
    std::memcpy(m.self, self, 16);
    m.kind = kind;
    m.deathHash = hash;
    m.replaced = !SameGuid(source, self);
    return m;
}

struct World {
    std::map<uint32_t, Live> state;
    Live operator()(const Member& m) const {
        const auto found = state.find(m.actor);
        return found == state.end() ? Live{} : found->second;
    }
};
Live Alive() { Live l; l.valid = true; return l; }
Live DyingNow() { Live l; l.valid = true; l.dying = true; return l; }

void Hashes() {
    static_assert(NameHash("hunter_end") == 403148572u, "group hash");
    static_assert(NameHash("balcony_slashers") == 3330082788u, "group hash");
    static_assert(NameHash("Group_AntiCamp") == 2348922179u, "case does not matter");
}

void Redirects() {
    Member m[4] = {Make(0x100, kSource, kDonor, Kind::Copy, 1), Make(0x200, kSource, kDonor, Kind::Primary, 1),
                   Make(0x300, kSource, kSource, Kind::Copy, 1), Make(0x400, kOther, kDonor, Kind::Primary, 1)};
    World w;
    w.state = {{0x100, Alive()}, {0x200, Alive()}, {0x300, Alive()}, {0x400, Alive()}};
    assert(PickRedirect(m, 4, kSource, w) == 1);   // the replacement before its extra
    w.state[0x200] = DyingNow();
    assert(PickRedirect(m, 4, kSource, w) == 0);   // a living extra before a dying replacement
    w.state[0x100] = Live{};                        // gone
    assert(PickRedirect(m, 4, kSource, w) == 1);   // the dying replacement still stands
    w.state[0x200].pending = true;
    assert(PickRedirect(m, 4, kSource, w) == -1);  // the unreplaced copy is found by the engine itself
    m[1].removed = true;
    w.state[0x200] = Alive();
    assert(PickRedirect(m, 4, kSource, w) == -1);
    assert(PickRedirect(m, 4, kOther, w) == 3);
}

void Deaths() {
    // the hanging fight: one authored arrival with two extras, a second authored one
    const uint32_t kill = NameHash("var_op_incr_hanging_npc_killed");
    Member m[4] = {Make(1, kSource, kDonor, Kind::Primary, kill), Make(2, kSource, kDonor, Kind::Copy, kill),
                   Make(3, kSource, kDonor, Kind::Copy, kill), Make(4, kOther, kOther, Kind::Primary, kill)};
    World w;
    w.state = {{1, Alive()}, {2, Alive()}, {3, Alive()}, {4, Alive()}};
    assert(PickDeath(m, 4, kill, w) == -1);   // nobody is dying: the budget decides
    w.state[2] = DyingNow();
    int pick = PickDeath(m, 4, kill, w);
    assert(pick == 1 && VerdictFor(m[pick]) == Verdict::Swallow);   // an extra died first: not counted
    m[pick].attributed = true;
    assert(PickDeath(m, 4, kill, w) == -1);   // a second send for the same death finds nothing
    w.state[1] = DyingNow();
    w.state[3] = DyingNow();
    pick = PickDeath(m, 4, kill, w);
    assert(pick == 0 && VerdictFor(m[pick]) == Verdict::Pass);      // primaries first in one blast
    m[pick].attributed = true;
    pick = PickDeath(m, 4, kill, w);
    assert(pick == 2 && VerdictFor(m[pick]) == Verdict::Swallow);
    m[pick].attributed = true;
    m[3].removed = true;
    w.state[4] = DyingNow();
    assert(PickDeath(m, 4, kill, w) == -1);   // removed, never counted
    assert(PickDeath(m, 4, 0, w) == -1);
}

void Budget() {
    long passes = 1, pending = 2;
    Settle(passes, pending, true);
    assert(passes == 1 && pending == 1);
    Settle(passes, pending, false);
    assert(passes == 0 && pending == 1);
    Settle(passes, pending, false);   // no pass left: the copies' side pays
    assert(passes == 0 && pending == 0);
    Settle(passes, pending, true);
    assert(passes == 0 && pending == 0);
}

void Groups() {
    const uint32_t balcony = NameHash("balcony_slashers"), crashcar = NameHash("slasher_crashcar_1_group");
    GroupFix f = DecideGroup(balcony, crashcar);
    assert(f.leave && f.join);
    f = DecideGroup(0, crashcar);
    assert(!f.leave && f.join);
    f = DecideGroup(balcony, 0);
    assert(f.leave && !f.join);
    f = DecideGroup(crashcar, crashcar);
    assert(!f.leave && !f.join);
    f = DecideGroup(0xFFFFFFFFu, 0);
    assert(!f.leave && !f.join);
}

void Leaks() {
    const uint32_t psec03 = NameHash("mm_random_psec03_fight");
    assert(LeakToClear(psec03, 0));        // a pregnant from psec03 elsewhere
    assert(!LeakToClear(psec03, psec03));  // at home
    assert(LeakToClear(psec03, NameHash("psec01_l_slasher_var_1_1")));
    assert(!LeakToClear(0, psec03));
}

void Fallbacks() {
    Fallback f;
    assert(!FallbackDue(f, 1000, 90000, 1));
    ArmFallback(f, 1000, 3);
    assert(!FallbackDue(f, 90999, 90000, 3));
    assert(FallbackDue(f, 91000, 90000, 3));
    assert(!FallbackDue(f, 91000, 90000, 4));   // the level was torn down meanwhile
    assert(!FallbackDue(f, 91000, 0, 3));       // 0 keeps the game's own
    f.revealSeen = true;
    assert(!FallbackDue(f, 91000, 90000, 3));
    ArmFallback(f, 0xFFFFF000u, 3);             // the tick wraps
    assert(FallbackDue(f, 0x00015000u, 90000, 3));
    ArmFallback(f, 500000, 3);                  // the game clock went back (reload)
    assert(!FallbackDue(f, 1000, 90000, 3));
}
}  // namespace

int main() {
    Hashes();
    Redirects();
    Deaths();
    Budget();
    Groups();
    Leaks();
    Fallbacks();
    std::puts("script_links tests passed");
    return 0;
}
