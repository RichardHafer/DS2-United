// Dead Space 2 United by Richard Hafer.
#include <cassert>
#include <cstdio>
#include "../src/coop_bot_death.h"

using namespace coop_bot_death;

void Precedence() {
    assert(!DeathOn(false, -1));
    assert(DeathOn(true, -1));
    assert(!DeathOn(true, 0));   // the menu switched it off over the INI
    assert(DeathOn(false, 1));
    assert(RespawnS(20, -1) == 20);
    assert(RespawnS(20, 45) == 45);
    assert(RespawnS(2, -1) == kRespawnMinS);
    assert(RespawnS(1000, -1) == kRespawnMaxS);
    assert(RespawnS(20, 1) == kRespawnMinS);
    assert(RespawnS(20, 0) == kRespawnMinS);   // 0 from the menu is still a choice, clamped
    assert(StepRespawnS(20, 1) == 25);
    assert(StepRespawnS(20, -5) == kRespawnMinS);
    assert(StepRespawnS(295, 5) == kRespawnMaxS);
}

void RunsOnGameTime() {
    Clock c;
    assert(!c.Done() && c.Advance(1000, false) == 0);   // not running
    c.Start(20000, 1000);
    uint32_t sim = 1000;
    for (int i = 0; i < 2000 && !c.Done(); ++i) { sim += 16; c.Advance(sim, false); }
    assert(c.Done());
    assert(sim - 1000 >= 20000 && sim - 1000 < 20016);
    assert(c.CountedMs() == 20000);
}

void PauseAndScenes() {
    Clock c;
    c.Start(10000, 500);
    // the pause: game time stands, nothing counts however long
    for (int i = 0; i < 100; ++i) assert(c.Advance(500, false) == 0);
    assert(c.leftMs == 10000);
    // a scene holds the clock while game time runs
    assert(c.Advance(800, true) == 0);
    assert(c.leftMs == 10000 && c.sceneMs == 300);
    assert(c.Advance(1100, false) == 300);
    assert(c.leftMs == 9700);
    // the body may go after kLieMs counted
    assert(!c.BodyMayGo());
    uint32_t sim = 1100;
    while (c.CountedMs() < kLieMs) { sim += 100; c.Advance(sim, false); }
    assert(c.BodyMayGo());
}

void SceneCap() {
    Clock c;
    c.Start(5000, 0);
    uint32_t sim = 0;
    while (!c.SceneCapReached()) { sim += 400; assert(c.Advance(sim, true) == 0); }
    assert(c.leftMs == 5000);
    sim += 400;
    assert(c.Advance(sim, true) == 400);   // past the cap a scene no longer holds it
}

void Jumps() {
    Clock c;
    c.Start(5000, 1000);
    assert(c.Advance(900000, false) == kMaxStepMs);   // a load or a clock jump counts little
    assert(c.Advance(100, false) == 0);               // backwards: a new base, nothing counted
    assert(c.Advance(300, false) == 200);
    c.Start(5000, 0xFFFFFF00u);
    assert(c.Advance(0x100u, false) == kMaxStepMs);   // the wrap counts as forward
    c.Start(5000, 0xFFFFFF00u);
    assert(c.Advance(0x10u, false) == 0x110u);
    c.Stop();
    assert(!c.running && !c.Done() && c.Advance(5000, false) == 0);
}

void ShortTimes() {
    Clock c;
    c.Start(2000, 0);   // below kLieMs: the body goes with the clock
    c.Advance(400, false);
    c.Advance(800, false);
    c.Advance(1200, false);
    c.Advance(1600, false);
    assert(!c.BodyMayGo());
    c.Advance(2000, false);
    assert(c.Done() && c.BodyMayGo());
    assert(c.Advance(2400, false) == 0 && c.leftMs == 0);
}

int main() {
    Precedence();
    RunsOnGameTime();
    PauseAndScenes();
    SceneCap();
    Jumps();
    ShortTimes();
    std::printf("coop_bot_death tests passed\n");
    return 0;
}
