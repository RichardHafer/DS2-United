// Dead Space 2 United by Richard Hafer.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "../src/coop_downed_gun.h"

using namespace coop_downed_gun;

void Policies() {
    assert(PolicyFor(Weapon::PlasmaCutter).allowed && !PolicyFor(Weapon::PlasmaCutter).twoHanded && !PolicyFor(Weapon::PlasmaCutter).automatic);
    assert(PolicyFor(Weapon::RivetGun).allowed && !PolicyFor(Weapon::RivetGun).twoHanded);
    assert(PolicyFor(Weapon::PulseRifle).allowed && PolicyFor(Weapon::PulseRifle).automatic && PolicyFor(Weapon::PulseRifle).twoHanded);
    for (Weapon w : {Weapon::LineGun, Weapon::Javelin, Weapon::Detonator, Weapon::SeekerRifle, Weapon::ForceGun})
        assert(PolicyFor(w).allowed && PolicyFor(w).twoHanded && !PolicyFor(w).automatic);
    for (Weapon w : {Weapon::Flamethrower, Weapon::Ripper, Weapon::ContactBeam, Weapon::None, Weapon::Other})
        assert(!PolicyFor(w).allowed && PolicyFor(w).why[0]);
    assert(std::strcmp(WeaponName(Weapon::ContactBeam), "contact beam") == 0 && std::strcmp(WeaponName(Weapon::Count), "?") == 0);
}

void Shots() {
    const FirePolicy single = PolicyFor(Weapon::PlasmaCutter), autoFire = PolicyFor(Weapon::PulseRifle), blocked = PolicyFor(Weapon::Flamethrower);
    assert(WantsShot(single, true, true, true));
    assert(!WantsShot(single, false, true, true));    // held: one shot per press
    assert(!WantsShot(single, true, true, false));    // the gun's own rate gate
    assert(WantsShot(autoFire, false, true, true));   // automatic: while held
    assert(!WantsShot(autoFire, false, false, true));
    assert(!WantsShot(blocked, true, true, true));
}

void Bits() {
    // the test log 29.11.: upper bits 10 (only PAIN) while PlayerPainSM ran, FC once it left
    assert(PainHolds(0x10) && PainHolds(0x00) && !PainHolds(0xFC) && !PainHolds(0xFF));
    assert(OwnedBits(8 | 2 | 32, 0xFF & ~2u) == (8u | 32u));
    assert(Reasserted(8 | 32, 0xFF & ~(8u | 32u)) == 0);
    assert(Reasserted(8 | 32, 0xFF & ~32u) == 8u);
}

void Clip() {
    ClipWatch w;
    assert(w.Feed(10) == 0);   // the first reading is the baseline
    assert(w.Feed(9) == 1 && w.shots == 1);
    assert(w.Feed(9) == 0);
    assert(w.Feed(6) == 3 && w.shots == 4);
    assert(w.Feed(10) == -1 && w.refills == 1);
    assert(w.Feed(-1) == 0 && w.Feed(5000) == 0 && w.last == 10);
    w.Reset();
    assert(w.Feed(3) == 0 && w.shots == 4);
}

void Poses() {
    assert(PickPose(false, 0, 150, false) == Pose::Idle);
    assert(PickPose(true, 0, 150, false) == Pose::Aim);
    assert(PickPose(false, 100, 150, true) == Pose::Fire);
    assert(PickPose(true, 150, 150, true) == Pose::Aim);
    assert(PickPose(false, 9999, 150, true) == Pose::Idle);
}

void Aim() {
    const float x[3] = {1, 0, 0}, y[3] = {0, 1, 0}, nx[3] = {-1, 0, 0}, zero[3] = {0, 0, 0};
    assert(std::fabs(AngleDeg(x, y) - 90.0f) < 1e-3f && std::fabs(AngleDeg(x, nx) - 180.0f) < 1e-3f && AngleDeg(x, x) < 1e-3f && AngleDeg(zero, x) == 180.0f);
    const float origin[3] = {0, 0, 0}, dir[3] = {0, 0, 1}, onRay[3] = {0, 0, 5}, beside[3] = {0.3f, 0.4f, 5}, behind[3] = {0, 0, -1};
    assert(RayDistance(origin, dir, onRay) < 1e-5f && std::fabs(RayDistance(origin, dir, beside) - 0.5f) < 1e-5f && RayDistance(origin, dir, behind) > 1e8f);
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, d[3];
    AxisOf(m, 5, d);
    assert(d[2] == -1.0f && d[0] == 0.0f);
    const float body[3] = {0, 0, 1}, side[3] = {1, 0.5f, 0}, back[3] = {0, -0.3f, -1}, up[3] = {0, 1, 1};
    assert(std::fabs(RelativeYawDeg(body, side) - 90.0f) < 1e-3f && std::fabs(RelativeYawDeg(body, back) - 180.0f) < 1e-3f && std::fabs(PitchDeg(up) - 45.0f) < 1e-3f);
    AimStats s;
    s.Feed(10.0f, 2.0f);
    s.Feed(20.0f, 4.0f);
    s.Feed(100.0f, 30.0f);
    assert(s.Total() == 3 && std::fabs(s.Mean(0) - 3.0f) < 1e-5f && s.worst[0] == 4.0f && s.frames[3] == 1);
    char text[200];
    s.Format(text, sizeof(text));
    assert(std::strstr(text, "0-30: 3.0/4.0 (2)") && std::strstr(text, "90-135: 30.0/30.0 (1)"));
}

int main() {
    Policies();
    Shots();
    Bits();
    Clip();
    Poses();
    Aim();
    std::puts("coop_downed_gun_tests: all passed");
    return 0;
}
