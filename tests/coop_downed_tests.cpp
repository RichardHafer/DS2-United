// Dead Space 2 United by Richard Hafer.
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "../src/coop_downed.h"

using namespace coop_downed;

Config On() {
    Config c;
    c.enabled = true;
    return c;
}
Situation Lethal() {
    Situation s;
    s.helper = true;
    return s;
}

void Decisions() {
    const Config c = On();
    assert(Decide(c, Lethal()).kind == Kind::Down);
    Situation s = Lethal();
    s.lethal = false;
    assert(Decide(c, s).why == Why::NotLethal && Decide(c, s).kind == Kind::Ignore);
    s = Lethal();
    s.state = State::Downed;
    assert(Decide(c, s).why == Why::AlreadyHeld);
    Config off;
    assert(Decide(off, Lethal()).kind == Kind::Die && Decide(off, Lethal()).why == Why::Off);
    s = Lethal();
    s.bot = true;
    assert(Decide(c, s).why == Why::BotsOff);
    Config bots = On();
    bots.bots = true;
    assert(Decide(bots, s).kind == Kind::Down);
    s = Lethal();
    s.mode = Mode::Versus;
    assert(Decide(c, s).why == Why::Versus);
    Config noSurvival = On();
    noSurvival.survival = false;
    s = Lethal();
    s.mode = Mode::Survival;
    assert(Decide(noSurvival, s).why == Why::ModeOff);
    s.mode = Mode::Arena;
    assert(Decide(noSurvival, s).kind == Kind::Down);
    s = Lethal(); s.necro = true; assert(Decide(c, s).why == Why::Necro);
    s = Lethal(); s.scene = true; assert(Decide(c, s).why == Why::Scene);
    s = Lethal(); s.busy = true; assert(Decide(c, s).why == Why::Busy);
    s = Lethal(); s.zeroG = true; assert(Decide(c, s).why == Why::ZeroG);
    s = Lethal(); s.downsUsed = 2; assert(Decide(c, s).why == Why::NoDownsLeft);
    s.downsUsed = 1; assert(Decide(c, s).kind == Kind::Down);
    s = Lethal(); s.helper = false; assert(Decide(c, s).why == Why::NoHelper && Decide(c, s).kind == Kind::Die);
    for (unsigned i = 0; i < static_cast<unsigned>(Why::Count); ++i) assert(WhyName(static_cast<Why>(i))[0] != '?');
    for (unsigned i = 0; i < static_cast<unsigned>(State::Count); ++i) assert(StateName(static_cast<State>(i))[0] != '?');
}

void Clamp() {
    assert(Lethal(30.0f, 30.0f) && Lethal(30.0f, 50.0f) && !Lethal(30.0f, 29.0f));
    assert(ClampedAmount(30.0f, 50.0f) == 29.0f);
    assert(ClampedAmount(30.0f, 5.0f) == 5.0f);
    assert(ClampedAmount(0.5f, 5.0f) == 0.0f);   // already below the floor: nothing more
    assert(ClampedAmount(30.0f, -1.0f) == 0.0f);
    assert(ClampedAmount(30.0f, std::nanf("")) == 0.0f);
    assert(30.0f - ClampedAmount(30.0f, 100.0f) == kDownedHp);
}

// The same 45 s at 30, 60, 144 and 240 Hz ticks: the pool runs on game time, not frames.
void PoolAtRates() {
    const int rates[] = {30, 60, 144, 240};
    for (int hz : rates) {
        Pool p;
        p.Start(45000, 1000);
        double sim = 1000.0;
        int ticks = 0;
        while (!p.Empty() && ticks < 100000) {
            sim += 1000.0 / hz;
            p.Advance(static_cast<uint32_t>(sim), false, false);
            ++ticks;
        }
        assert(p.Empty());
        const double took = sim - 1000.0;
        assert(took >= 45000.0 - 1.0 && took <= 45000.0 + 1000.0 / hz + 1.0);
    }
}

void PoolPauseScenesJumps() {
    Pool p;
    p.Start(10000, 0);
    // the pause: game time stands
    for (int i = 0; i < 50; ++i) assert(p.Advance(0, false, false) == 0);
    // a clock jump (load) counts kMaxStepMs at most
    assert(p.Advance(60000, false, false) == kMaxStepMs);
    assert(p.leftMs == 10000 - kMaxStepMs);
    // a clock going back counts nothing
    assert(p.Advance(59000, false, false) == 0);
    // revived with PauseWhileReviving: no drain
    assert(p.Advance(59100, true, false) == 0);
    // scenes hold it, up to the cap
    const uint32_t before = p.leftMs;
    uint32_t sim = 59100;
    for (int i = 0; i < 10; ++i) { sim += 100; p.Advance(sim, false, true); }
    assert(p.leftMs == before && p.sceneMs == 1000);
    p.sceneMs = kMaxScenePauseMs;
    sim += 100;
    assert(p.Advance(sim, false, true) == 100);
}

void PoolHits() {
    Pool p;
    p.Start(40000, 0);
    // a hit of a quarter of the max health with factor 1 takes a quarter of the pool
    assert(p.Hit(25.0f, 100.0f, 1.0f) == 10000);
    assert(p.leftMs == 30000 && p.hits == 1);
    assert(p.Hit(10.0f, 100.0f, 0.0f) == 0);   // factor 0: hits do nothing
    assert(p.Hit(1000.0f, 100.0f, 1.0f) == 30000);
    assert(p.Empty() && p.Left01() == 0.0f && p.Wire() == 0);
    Pool q;
    assert(q.Hit(10.0f, 100.0f, 1.0f) == 0);   // not running
    q.Start(1000, 0);
    assert(q.Wire() == 65535);
    // downed rules: grace after the fall, one hit per gap, each capped (a puker's stream)
    Pool r;
    r.Start(45000, 1000);
    assert(r.Hit(20.0f, 100.0f, 0.35f, 2000, 2000, 600, 0.15f) == 0 && r.hitsIgnored == 1);   // within the grace
    assert(r.Hit(20.0f, 100.0f, 0.35f, 3100, 2000, 600, 0.15f) == 3150);                       // 0.2 x 0.35 of 45 s
    assert(r.Hit(20.0f, 100.0f, 0.35f, 3300, 2000, 600, 0.15f) == 0);                          // inside the gap
    assert(r.Hit(100.0f, 100.0f, 0.35f, 3800, 2000, 600, 0.15f) == 6750);                      // capped at 15 %
    uint32_t sim = 3800, drained = 0;
    for (int i = 0; i < 100; ++i) { sim += 100; drained += r.Hit(20.0f, 100.0f, 0.35f, sim, 2000, 600, 0.15f); }   // 10 s of vomit
    assert(drained <= 17 * 3150 && r.Empty() == (r.leftMs == 0));
}

void HoldArbitration() {
    Hold h;
    h.Restart(0);
    assert(h.Ask(0xF0, 1.2f, 1000, 600) == Claim::Taken);
    assert(h.Ask(0xF0, 1.1f, 1050, 600) == Claim::Refreshed);
    // a closer human in the same moment takes it while nothing has been done yet
    assert(h.Ask(1, 0.8f, 1060, 600) == Claim::Replaced && h.reviver == 1);
    // later: refused
    assert(h.Ask(0xF0, 0.2f, 1300, 600) == Claim::Refused && h.reviver == 1);
    // the reviver's packets stop: after the timeout another may take over
    assert(!h.TimedOut(1500, 600) && h.TimedOut(2000, 600));
    assert(h.Ask(0xF0, 1.0f, 2000, 600) == Claim::Taken && h.reviver == 0xF0);
    for (unsigned i = 0; i < 4; ++i) assert(ClaimName(static_cast<Claim>(i))[0]);
}

void HoldProgressDecay() {
    Hold h;
    h.Restart(0);
    h.Ask(1, 1.0f, 0, 600);
    uint32_t sim = 0;
    bool full = false;
    for (int i = 0; i < 1000 && !full; ++i) { sim += 7; full = h.Advance(sim, 4000, 0.5f); }   // 144-ish Hz
    assert(full && h.progressMs == 4000 && sim >= 4000 && sim < 4007);
    assert(h.Wire(4000) == 255);
    // let go at half: half a bar per second is lost
    Hold d;
    d.Restart(0);
    d.Ask(1, 1.0f, 0, 600);
    d.Advance(500, 4000, 0.5f);
    d.Advance(1000, 4000, 0.5f);
    d.Advance(1500, 4000, 0.5f);
    d.Advance(2000, 4000, 0.5f);
    assert(d.progressMs == 2000);
    d.Release(1);
    d.Advance(2500, 4000, 0.5f);   // 0.5 s x 0.5 x 4000 = 1000 lost
    assert(d.progressMs == 1000);
    d.Advance(3000, 4000, 0.5f);
    assert(d.progressMs == 0);
    d.Advance(3500, 4000, 0.5f);
    assert(d.progressMs == 0);
    // decay 0 keeps the progress
    Hold k;
    k.Restart(0);
    k.Ask(1, 1.0f, 0, 600);
    k.Advance(400, 4000, 0.0f);
    k.Release(1);
    k.Advance(800, 4000, 0.0f);
    assert(k.progressMs == 400);
    // a release by somebody else changes nothing
    Hold o;
    o.Restart(0);
    o.Ask(1, 1.0f, 0, 600);
    o.Release(2);
    assert(o.holding);
}

void DownsPerLife() {
    Config c = On();
    Downs d;
    assert(d.Left(c.maxDowns) == 2 && !d.LastChance(c.maxDowns) && !NextDownIsLast(d.used, c.maxDowns));
    d.Note();
    assert(d.Left(c.maxDowns) == 1 && NextDownIsLast(d.used, c.maxDowns));
    d.Note();
    assert(d.Left(c.maxDowns) == 0 && d.LastChance(c.maxDowns));
    Situation s = Lethal();
    s.downsUsed = d.used;
    assert(Decide(c, s).why == Why::NoDownsLeft);
    assert(!d.HealReset(90.0f, 100.0f, 0));      // 0: never
    assert(!d.HealReset(40.0f, 100.0f, 50));
    assert(d.HealReset(50.0f, 100.0f, 50) && d.used == 0);
    d.Note();
    d.Reset();
    assert(d.used == 0);
}

void Reach() {
    const float me[3] = {0.0f, 0.0f, 0.0f}, fwd[3] = {0.0f, 0.0f, 1.0f};
    const float ahead[3] = {0.0f, 0.2f, 1.2f}, behind[3] = {0.0f, 0.0f, -1.2f}, side[3] = {1.2f, 0.0f, 0.3f}, far[3] = {0.0f, 0.0f, 2.0f};
    const float below[3] = {0.0f, -2.0f, 1.0f}, under[3] = {0.1f, 0.0f, 0.1f};
    float d = 0.0f;
    assert(InReach(me, fwd, ahead, 1.6f, 70.0f, &d) && d > 1.19f && d < 1.21f);
    assert(!InReach(me, fwd, behind, 1.6f, 70.0f));
    assert(!InReach(me, fwd, side, 1.6f, 70.0f));   // about 76 degrees off
    assert(InReach(me, fwd, side, 1.6f, 80.0f));
    assert(!InReach(me, fwd, far, 1.6f, 70.0f));
    assert(!InReach(me, fwd, below, 1.6f, 70.0f));
    assert(InReach(me, fwd, under, 1.6f, 10.0f));
}

void Wire() {
    StatePacket s{};
    s.magic = kStateMagic;
    s.version = kVersion;
    s.state = static_cast<uint8_t>(State::Reviving);
    s.token = 7;
    assert(Valid(s));
    s.state = static_cast<uint8_t>(State::Count);
    assert(!Valid(s));
    RevivePacket r{};
    r.magic = kReviveMagic;
    r.version = kVersion;
    r.kind = kAskHold;
    r.target = 0xF0;
    r.reviver = 1;
    r.token = 9;
    assert(Valid(r));
    r.reviver = 0xF0;
    assert(!Valid(r));   // nobody revives himself
    r.reviver = kNobody;
    assert(!Valid(r));
    assert(Newer(5, 4) && !Newer(4, 4) && Newer(1, 0xFFFFFFFFu));
}

void Clocks() {
    Config c = On();
    c.bleedSeconds = 0.0f;
    assert(c.BleedMs() == 1000);
    c.bleedSeconds = 45.0f;
    c.reviveSeconds = 4.0f;
    assert(c.BleedMs() == 45000 && c.ReviveMs() == 4000);
    assert(WatchdogMs(c) == 45000 + 4000 + 20000);
    assert(Held(State::Falling) && Held(State::GettingUp) && !Held(State::Up) && !Held(State::Dead));
    assert(Lying(State::Downed) && Lying(State::Reviving) && !Lying(State::Falling));
}

void ClipTime() {
    const float idle = 146.0f / 30.0f, getup = 159.0f / 30.0f, fall = 61.0f / 30.0f;
    assert(PickUnit(30.0f, idle) == TimeUnit::Frames30);
    assert(PickUnit(27.0f, idle) == TimeUnit::Frames30);
    assert(PickUnit(61.0f, idle) == TimeUnit::Frames60);
    assert(PickUnit(1.05f, idle) == TimeUnit::Seconds);
    assert(PickUnit(1.0f / idle, idle) == TimeUnit::Normalized);
    assert(PickUnit(45.0f, idle) == TimeUnit::Unknown);
    assert(PickUnit(0.0f, idle) == TimeUnit::Unknown);
    assert(PickUnit(1.0f, 1.0f) == TimeUnit::Unknown);   // seconds and normalized both fit a 1 s clip
    for (int u = 1; u < static_cast<int>(TimeUnit::Count); ++u) {
        const TimeUnit unit = static_cast<TimeUnit>(u);
        assert(TimeUnitName(unit)[0] != '?');
        for (float f : {0.0f, 0.25f, 0.5f, 1.0f}) {
            const float v = StartValue(unit, f, getup);
            assert(std::fabs(FractionOf(unit, v, getup) - f) < 1e-4f);
        }
    }
    assert(StartValue(TimeUnit::Frames30, 0.5f, getup) > 79.0f && StartValue(TimeUnit::Frames30, 0.5f, getup) < 80.0f);
    assert(StartValue(TimeUnit::Unknown, 0.5f, getup) == 0.0f && FractionOf(TimeUnit::Unknown, 10.0f, getup) == 0.0f);
    assert(StartValue(TimeUnit::Seconds, 2.0f, fall) == fall);   // clamped
    // calibration over game time at 144 Hz, with a loop reset in between
    for (TimeUnit truth : {TimeUnit::Frames30, TimeUnit::Seconds, TimeUnit::Normalized}) {
        Calibration c;
        uint32_t sim = 1000;
        float value = 0.0f;
        bool done = false;
        for (int i = 0; i < 400 && !done; ++i) {
            sim += 7;
            value += StartValue(truth, 0.007f / idle, idle);
            if (i == 20) value = 0.0f;   // the loop restarted
            done = c.Feed(0x1234, value, sim, idle);
        }
        assert(done && c.unit == truth);
        assert(!c.Feed(0x1234, value + 1.0f, sim + 1000, idle));   // settled: no more changes
    }
    Calibration other;
    other.Feed(1, 0.0f, 0, idle);
    other.Feed(2, 50.0f, 500, idle);   // another clip: the window starts again
    assert(other.unit == TimeUnit::Unknown && other.id == 2);
    // the synced get-up: speed so the clip ends with the hold, progress and fall-back start
    assert(std::fabs(SyncSpeed(getup, 4.0f) - getup / 4.0f) < 1e-5f);
    assert(SyncSpeed(getup, 0.0f) == 1.0f && SyncSpeed(100.0f, 1.0f) == 20.0f);
    assert(Progress01(1000, 4000) == 0.25f && Progress01(5000, 4000) == 1.0f && Progress01(10, 0) == 0.0f);
    assert(FallBackStart(0.25f) == 0.75f && FallBackStart(1.5f) == 0.0f && FallBackStart(-1.0f) == 1.0f);
}

int main() {
    Decisions();
    Clamp();
    PoolAtRates();
    PoolPauseScenesJumps();
    PoolHits();
    HoldArbitration();
    HoldProgressDecay();
    DownsPerLife();
    Reach();
    Wire();
    Clocks();
    ClipTime();
    std::puts("coop_downed_tests: all passed");
    return 0;
}
