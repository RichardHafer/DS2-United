// Dead Space 2 United by Richard Hafer.
// Spawn sides without a game: the gate out of a pocket, onward and pocket candidates,
// corners, the fallback in a hub, vent ranks, packs and the misplaced check.
#include <cassert>
#include <cstdio>
#include <vector>
#include "../src/survival_ahead.h"

namespace {
using namespace survival_ahead;

// A room like Marker Lab's start: the player at (67 -4 12), the only way on a door at
// (86 -4 12) to the next room and the objective (+x); the rest of the room lies to -x.
const V3 kPlayer{67.0f, -4.0f, 12.0f}, kDoor{86.0f, -4.0f, 12.0f};

Probe ProbeTo(std::vector<V3> path, const Params& p) {
    Probe probe;
    const bool ok = ProbeOf(path.data(), path.size(), p, probe);
    assert(ok);
    return probe;
}

void Exits() {
    const Params p;
    const V3 bend[] = {kPlayer, {68.0f, -4.0f, 12.5f}, kDoor, {110.0f, -4.0f, 0.0f}};
    const V3 e = ExitOf(bend, 4, p);   // the corner 1 m away is still his own spot
    assert(e.x == kDoor.x && e.z == kDoor.z);
    const V3 straight[] = {kPlayer, {67.0f, -4.0f, 40.0f}};
    const V3 s = ExitOf(straight, 2, p);
    assert(std::fabs(s.z - 18.0f) < 0.01f && s.x == kPlayer.x);
    Probe probe;
    const V3 shortWalk[] = {kPlayer, {75.0f, -4.0f, 12.0f}};
    assert(!ProbeOf(shortWalk, 2, p, probe));   // 8 m says nothing about the way on
    std::printf("exits ok\n");
}

void PocketAndOnward() {
    const Params p;
    std::vector<Probe> probes;
    probes.push_back(ProbeTo({kPlayer, kDoor, {101.9f, -3.0f, 14.9f}}, p));
    probes.push_back(ProbeTo({kPlayer, kDoor, {107.5f, -3.0f, 2.5f}}, p));
    probes.push_back(ProbeTo({kPlayer, {86.5f, -4.0f, 11.0f}, {127.5f, -3.0f, -7.8f}}, p));
    probes.push_back(ProbeTo({kPlayer, {85.5f, -4.0f, 13.0f}, {150.0f, -4.5f, 24.5f}}, p));
    probes.push_back(ProbeTo({kPlayer, {60.0f, -4.0f, -6.0f}, {48.0f, -4.0f, -20.0f}}, p));   // one walk the other way
    const Model m = BuildModel(kPlayer, probes, p);
    assert(m.useful && m.share > 0.7f && m.dir.x > 0.95f);
    assert(std::fabs(m.exit.x - 86.0f) < 1.0f);

    const V3 nextRoom[] = {kPlayer, kDoor, {96.0f, -4.0f, 6.0f}};
    const Verdict a = Classify(nextRoom, 3, m, p);
    assert(a.side == Side::Onward && !a.corner && a.adjust == p.onwardBonus);

    const V3 behind[] = {kPlayer, {57.7f, -3.7f, -5.7f}};   // spawn #12 of the 28.11. log
    const Verdict b = Classify(behind, 2, m, p);
    assert(b.side == Side::Pocket && b.adjust == -p.pocketPenalty);

    const V3 side[] = {kPlayer, {70.0f, -4.0f, 30.0f}};
    assert(Classify(side, 2, m, p).side == Side::Across);

    const V3 atGate[] = {kPlayer, {85.0f, -4.0f, 12.5f}};   // in the doorway itself
    assert(Classify(atGate, 2, m, p).side == Side::Onward);
    std::printf("pocket and onward ok\n");
}

void Corners() {
    const Params p;
    // unseen 3 m to the side, a 7 m walk around the pillar: just around the corner
    const V3 pillar[] = {kPlayer, {69.0f, -4.0f, 14.0f}, {70.0f, -4.0f, 10.0f}};
    const Verdict v = Classify(pillar, 3, Model{}, p);
    assert(v.corner && v.side == Side::Unknown);
    assert(v.adjust < -1.0f && v.adjust > -p.cornerPenalty);
    const V3 longWalk[] = {kPlayer, {70.0f, -4.0f, 30.0f}};
    assert(!Classify(longWalk, 2, Model{}, p).corner);
    assert(MinPathFor(0, 10.0f) == 10.0f && MinPathFor(1, 10.0f) == 6.0f && MinPathFor(2, 10.0f) == 0.0f && MinPathFor(4, 10.0f) == 0.0f);
    std::printf("corners ok\n");
}

void HubFallsBack() {
    const Params p;
    const V3 hub{0.0f, 0.0f, 0.0f};
    std::vector<Probe> probes;
    probes.push_back(ProbeTo({hub, {5.0f, 0.0f, 0.0f}, {40.0f, 0.0f, 0.0f}}, p));
    probes.push_back(ProbeTo({hub, {-5.0f, 0.0f, 0.0f}, {-40.0f, 0.0f, 0.0f}}, p));
    probes.push_back(ProbeTo({hub, {0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 40.0f}}, p));
    probes.push_back(ProbeTo({hub, {0.0f, 0.0f, -5.0f}, {0.0f, 0.0f, -40.0f}}, p));
    const Model m = BuildModel(hub, probes, p);
    assert(!m.useful && m.share < 0.3f);
    const V3 any[] = {hub, {-20.0f, 0.0f, 0.0f}};
    const Verdict v = Classify(any, 2, m, p);
    assert(v.side == Side::Unknown && v.adjust == 0.0f);   // the old score alone decides
    assert(!BuildModel(hub, {}, p).useful);
    std::vector<Probe> one{probes[0]};
    assert(!BuildModel(hub, one, p).useful);   // one walk is no pattern
    std::printf("hub fallback ok\n");
}

void Vents() {
    const Params p;
    Verdict onward, pocket;
    onward.side = Side::Onward;
    onward.adjust = p.onwardBonus;
    pocket.side = Side::Pocket;
    pocket.adjust = -p.pocketPenalty;
    // a fresh pocket vent still ranks below an onward vent used 5 s ago
    assert(VentScore(onward, false, 5000, 0.0f) > VentScore(pocket, true, 0, 1.0f));
    // equal sides: the one that rested longer
    assert(VentScore(Verdict{}, false, 20000, 0.0f) > VentScore(Verdict{}, false, 4000, 0.9f));
    assert(PrefersVent("PackEnemy", true, true, true));
    assert(!PrefersVent("PackEnemy", false, true, true) && !PrefersVent("PackEnemy", true, false, true) && !PrefersVent("Zombie", true, true, true));
    std::printf("vents ok\n");
}

void MisplacedCheck() {
    // spawn #24 of the 28.11. log: 24.6 m off after 2.3 s, put back twice, frozen in a wall
    assert(Misplaced(24.6f, 18.1f, false, 2));
    assert(Misplaced(24.6f, 18.1f, true, 1));
    // a runner that covered its distance, or one placed once and on the mesh
    assert(!Misplaced(9.0f, 18.1f, true, 3));
    assert(!Misplaced(24.6f, 18.1f, false, 1));
    std::printf("misplaced ok\n");
}

void Keys() {
    const survival::Config defaults = survival::ParseConfig("[Survival]\nEnabled=1\n");
    assert(defaults.spawnFromAhead && !defaults.packVents && defaults.misplacedRequeue && defaults.aheadSharePercent == 55);
    assert(defaults.minPathMeters == 10.0f && defaults.ventMinPathMeters == 8.0f && defaults.cornerPathMeters == 10.0f);
    const survival::Config c = survival::ParseConfig("[Survival]\nSpawnFromAhead=0\nAheadBonus=9\nAheadSharePercent=10\nPackVents=0\nMisplacedRequeue=0\n");
    assert(!c.spawnFromAhead && c.aheadBonus == 9.0f && c.aheadSharePercent == 30 && !c.packVents && !c.misplacedRequeue);
    assert(defaults.birthPlacement && c.birthPlacement);
    assert(!survival::ParseConfig("[Survival]\nBirthPlacement=0\n").birthPlacement);
    assert(!c.warnings.empty());   // the share was clamped
    std::printf("keys ok\n");
}
}  // namespace

int main() {
    Exits();
    PocketAndOnward();
    Corners();
    HubFallsBack();
    Vents();
    MisplacedCheck();
    Keys();
    std::printf("survival ahead tests passed\n");
    return 0;
}
