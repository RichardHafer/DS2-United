// Dead Space 2 United by Richard Hafer.
// Group healing without a game: amounts, reach, refused targets and the packet checks.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "../src/coop_groupheal.h"

namespace {
using namespace coop_groupheal;

bool Near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

void Amounts() {
    assert(Near(AllyAmount(25.0f, 0.0f, 0.7f), 17.5f));
    assert(Near(AllyAmount(25.0f, 0.25f, 0.7f), 21.875f));   // the user's suit bonus counts, as natively
    assert(Near(AllyAmount(50.0f, 0.0f, 1.0f), 50.0f));
    assert(AllyAmount(0.0f, 0.0f, 0.7f) == 0.0f && AllyAmount(25.0f, 0.0f, 0.0f) == 0.0f);
    assert(Near(AllyAmount(25.0f, std::nanf(""), 0.7f), 17.5f) && Near(AllyAmount(25.0f, -1.0f, 0.7f), 17.5f));
    assert(AllyAmount(std::nanf(""), 0.0f, 0.7f) == 0.0f && AllyAmount(5000.0f, 0.0f, 1.0f) == 1000.0f);
    assert(Near(NewHealth(60.0f, 100.0f, 17.5f), 77.5f) && NewHealth(95.0f, 100.0f, 17.5f) == 100.0f && NewHealth(50.0f, 100.0f, -3.0f) == 50.0f);
    const Config d = Sanitized(Config{});
    assert(!d.enabled && d.radius == 5.0f && Near(d.share, 0.7f));
    Config c;
    c.radius = 500.0f; c.share = std::nanf("");
    const Config s = Sanitized(c);
    assert(s.radius == 50.0f && Near(s.share, 0.7f));
    std::printf("amounts ok\n");
}

void Reach() {
    const float a[3]{0.0f, 0.0f, 0.0f}, b[3]{3.0f, 0.0f, 4.0f}, up[3]{0.0f, 4.9f, 0.0f}, bad[3]{std::nanf(""), 0.0f, 0.0f};
    float d = 0.0f;
    assert(!InRange(a, b, 5.0f, &d) && Near(d, 5.0f));   // exactly at the edge is out, as the native compare
    assert(InRange(a, b, 5.01f) && InRange(a, up, 5.0f) && !InRange(a, bad, 5.0f) && !InRange(a, b, 0.0f));
    std::printf("reach ok\n");
}

void Targets() {
    Target t;
    t.hasHealth = t.hasPos = true;
    t.health = 60.0f; t.max = 100.0f; t.distance = 3.0f;
    assert(Decide(t, 5.0f) == Refuse::None);
    Target s = t; s.source = true;
    assert(Decide(s, 5.0f) == Refuse::Source);
    Target dn = t; dn.downed = true;
    assert(Decide(dn, 5.0f) == Refuse::Downed);
    Target dead = t; dead.dead = true;
    assert(Decide(dead, 5.0f) == Refuse::Dead);
    Target zero = t; zero.health = 0.0f;
    assert(Decide(zero, 5.0f) == Refuse::Dead);
    Target far = t; far.distance = 6.0f;
    assert(Decide(far, 5.0f) == Refuse::TooFar);
    Target full = t; full.health = 100.0f;
    assert(Decide(full, 5.0f) == Refuse::Full);
    Target none = t; none.hasHealth = false;
    assert(Decide(none, 5.0f) == Refuse::NoHealth);
    Target nopos = t; nopos.hasPos = false;
    assert(Decide(nopos, 5.0f) == Refuse::NoPosition);
    assert(DeadByFlags(2, 50.0f) && DeadByFlags(0, 0.0f) && !DeadByFlags(1, 0.0f) && !DeadByFlags(0, 1.0f));
    assert(std::strcmp(RefuseName(Refuse::Downed), "downed") == 0 && std::strcmp(RefuseName(Refuse::Count), "?") == 0);
    std::printf("targets ok\n");
}

void Packets() {
    Packet p{};
    p.magic = kMagic; p.version = kVersion; p.token = 7; p.amount = 17.5f; p.radius = 5.0f;
    assert(Valid(p));
    Packet q = p; q.version = 2;
    assert(!Valid(q));
    q = p; q.token = 0;
    assert(!Valid(q));
    q = p; q.amount = 0.0f;
    assert(!Valid(q));
    q = p; q.radius = 100.0f;
    assert(!Valid(q));
    q = p; q.pos[1] = std::nanf("");
    assert(!Valid(q));
    assert(Newer(2, 1) && !Newer(1, 1) && !Newer(1, 2) && Newer(0, 0xFFFFFFFFu));
    std::printf("packets ok\n");
}
}  // namespace

int main() {
    Amounts();
    Reach();
    Targets();
    Packets();
    std::printf("all group heal tests passed\n");
    return 0;
}
