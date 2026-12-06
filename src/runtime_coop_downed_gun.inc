// Dead Space 2 United by Richard Hafer.
// Shooting while downed ([Downed] Shooting=1, off by default; rules in coop_downed_gun.h).
// The local downed Isaac fires the gun he went down with; nothing is switched, lent or put back.
//  * A fire press calls the gun's own Item::Use (vtable +0x234, plain ret; Gun::Use 0x00DC7740
//    checks the ammo, calls Gun::Fire (+0x2B0, ret 4), which takes the rounds through UseAmmo
//    (+0x2CC), and shows the muzzle effect). Gun::IsReadyToUse (+0x250, 0x00DB0F40, plain ret) is
//    the rate gate. The upper body's aim and fire states never run, so nothing stands Isaac up
//    and nothing turns the body. Held streams and blades (flamethrower, ripper, contact beam)
//    need the fire state's StopFire or release and do not fire from the floor.
//  * Direction: Gun::GetMuzzleAim (0x00DB07E0, thiscall(gun, matrix out), ret 4) starts from the
//    muzzle bone and, with "Centered" aiming (byte 0x01F5E088) and a valid CenterPointAiming point
//    ([0x020213AC]+0x10, valid byte +0x2C), turns it toward the crosshair by at most the float at
//    0x01F60D88 (20 degrees; 0x00DB0910) unless the player has behaviour 19. A lying arm points far
//    more than 20 degrees away, so for the call Centered aiming is on and the cap is 180 degrees.
//  * Weapon switching, stasis and kinesis are off through PlayerUpperBodyInfo (Player+0x440,
//    vtable 0x01B275E0: slot 0 Disable 0x0087E280, slot 1 Enable 0x0087E2A0, ret 4), inventory,
//    pickups and quick heal through PlayerLogicalInfo (+0x4CC, vtable 0x01B26668).
//  * From the first frame of every down (NativeHold): melee off (Player+0x3D8 bit 5, read by the
//    melee transition at 0x00880504) and the lower body's ground movement off (PlayerLowerBodyInfo
//    +0x434, vtable 0x01B26670, Disable 0x0085EE80 / Enable 0x0085EEA0).
//  * Input: the downed hold stays whole; focusrate only reads the mouse buttons and the pad's
//    triggers (shootThroughBits) and passes the pad's right stick for the look.
//  * Pose: the lying drag-aim clips, one- or two-handed by weapon: the aim loop while the aim
//    button is held, the two-frame drag-aim fire clip on each shot. (pc_1h_drag_aim_rivet_fire is a
//    delta clip: its pelvis has no rotation, played as a state it stands Isaac up.)
//  * The downing hit's PlayerPainSM holds the upper body until the clip is done: the fall's last
//    frame is held until it has left.
namespace downed {
namespace gun {
namespace dg = coop_downed_gun;
static_assert(static_cast<int>(dg::Weapon::Other) == static_cast<int>(coop_bot::Gun::Other), "Weapon must mirror coop_bot::Gun");
constexpr uint32_t kUpperInfo = 0x440, kLogicalInfo = 0x4CC, kLowerInfo = 0x434, kInfoFlags = 4;
constexpr uint32_t kUpperInfoVtableRva = 0x17275E0, kLogicalInfoVtableRva = 0x1726668, kLowerInfoVtableRva = 0x1726670;
constexpr uint32_t kUpperDisableRva = 0x47E280, kUpperEnableRva = 0x47E2A0, kLogicalDisableRva = 0x45EDF0, kLogicalEnableRva = 0x45EE10;
constexpr uint32_t kLowerDisableRva = 0x45EE80, kLowerEnableRva = 0x45EEA0;
constexpr uint32_t kUpperBlock = 8 | 2 | 32, kLogicalBlock = 4 | 8 | 16, kGroundMovement = 4;
constexpr uint32_t kInternalFlags = 0x3D8, kMeleeEnabled = 1u << 5, kFlagLockCameraAim = 1u << 3;
constexpr uint32_t kUseSlot = 0x234, kReadySlot = 0x250, kGunUseRva = 0x9C7740, kGunReadyRva = 0x9B0F40, kMuzzleAimRva = 0x9B07E0, kAimCapRva = 0x1B60D88;
constexpr uint32_t kCenterValid = 0x2C;

struct Options {
    bool shooting = false, muteButtons = true, native = true;
    uint32_t fireMs = 150, fallHoldMs = 1500;
    float aimDistanceM = 20.0f, capDeg = 180.0f;
    char aim1[64] = "", aim2[64] = "", fire1[64] = "", fire2[64] = "";
    uint32_t aim1Id = 0, aim2Id = 0, fire1Id = 0, fire2Id = 0;
};
Options opt;
bool ready = false, nativeHold = true, holdCodeOk = false;

struct Run {
    uint32_t entity = 0, gun = 0, gunVtable = 0;
    DWORD downAt = 0;
    dg::Weapon weapon = dg::Weapon::None;
    dg::FirePolicy policy;
    bool on = false, told = false;
    uint32_t upperOwned = 0, logicalOwned = 0;
    dg::ClipWatch clip;
    dg::Pose pose = dg::Pose::Idle;
    DWORD shotAt = 0;
    bool shotSeen = false;
    LONG heldWas = 0;
    uint32_t shown = 0;
    int clipAtStart = -1;
    // the game's own aim ([Downed] ShootMode=native)
    bool aiming = false, groundOn = false;
    DWORD aimSince = 0, aimEndAt = 0;
    int gridFrame = -1;
    DWORD gridSeekAt = 0, gridLineAt = 0;
    uint32_t aimTicks = 0, bit7Ticks = 0, camTicks = 0, aimShots = 0, lastCam = 0;
    char lastLower[24] = "";
};
Run run;
dg::AimStats aimStats;
struct HoldState { uint32_t entity = 0; bool melee = false; uint32_t lower = 0; LONG facingAt = 0; DWORD since = 0; };
HoldState hold;
uint32_t holdEntity = 0;
DWORD holdSince = 0, afterShotUntil = 0;

volatile LONG begins = 0, refusedWeapon = 0, readies = 0, ends = 0, lost = 0, maskFaults = 0, maskReasserts = 0, aimFrames = 0, fireFrames = 0, firePresses = 0,
              shots = 0, refills = 0, posePlays = 0, poseFails = 0, foreignFrames = 0, foreignLines = 0, fireCalls = 0, fireFaults = 0, fireNotReady = 0, fireNotInHand = 0,
              fireSlotMismatch = 0, fireNoAmmoTaken = 0, firePointSwaps = 0, fireCapRaised = 0, fireLines = 0, fallHolds = 0, fallHoldReleased = 0, fallHoldTimeouts = 0,
              meleeCleared = 0, meleeRestored = 0, groundHeld = 0, groundRestored = 0, aimLines = 0, gunChanged = 0, nativeAims = 0, nativeAimTicks = 0,
              nativeBit7Ticks = 0, nativeCamTicks = 0, nativeShots = 0, nativeGroundOn = 0, nativeGroundFails = 0, nativeRelocks = 0, nativeLines = 0;
struct ForeignSeen { uint32_t id = 0, count = 0, afterShot = 0; };
ForeignSeen foreign[16];

uint32_t Active(uint32_t player) {
    uint32_t ref = 0;
    return Read(player + bot::kActiveItem, &ref, 4) && ref > 0x10010 ? ref - 0x10 : 0;
}
int ClipOf(uint32_t gun) {
    int clip = -1;
    return gun && Read(gun + bot::kGunClip, &clip, 4) && clip >= 0 && clip <= 1000 ? clip : -1;
}
int SpareOf(uint32_t player, uint32_t gun) {
    uint32_t attributes = 0, type = 0;
    if (!gun || !Read(gun + bot::kGunAttributes, &attributes, 4) || !attributes || !Read(attributes + bot::kGunAmmoType, &type, 4)) return -1;
    return bot::SpareRaw(player, type);
}

// --- the behaviour bits ---
__declspec(noinline) bool InfoCall(uint32_t fn, uint32_t info, uint32_t mask) {
    __try {
        reinterpret_cast<void(__thiscall*)(void*, uint32_t)>(fn)(reinterpret_cast<void*>(static_cast<uintptr_t>(info)), mask);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedIncrement(&maskFaults);
        return false;
    }
}
enum class Info { Upper, Logical, Lower };
uint32_t InfoAt(Info i) { return i == Info::Upper ? kUpperInfo : i == Info::Logical ? kLogicalInfo : kLowerInfo; }
// slot 0 Disable, slot 1 Enable, through the object's own vtable once it is the expected one
bool Mask(uint32_t player, Info which, bool disable, uint32_t mask) {
    if (!mask) return true;
    static const uint32_t kVt[3] = {kUpperInfoVtableRva, kLogicalInfoVtableRva, kLowerInfoVtableRva};
    static const uint32_t kFn[3][2] = {{kUpperEnableRva, kUpperDisableRva}, {kLogicalEnableRva, kLogicalDisableRva}, {kLowerEnableRva, kLowerDisableRva}};
    const int w = static_cast<int>(which);
    const uint32_t info = player + InfoAt(which);
    uint32_t vt = 0, fn = 0;
    if (!Read(info, &vt, 4) || vt != base + kVt[w] || !Read(vt + (disable ? 0 : 4), &fn, 4)) return false;
    return fn == base + kFn[w][disable ? 1 : 0] && InfoCall(fn, info, mask);
}
uint32_t Flags(uint32_t player, Info which) {
    uint32_t f = 0;
    Read(player + InfoAt(which) + kInfoFlags, &f, 4);
    return f;
}
void Through(bool on) {
    InterlockedExchange(&focusrate::shootPass, on && opt.native ? 1 : 0);
    if (on) InterlockedOr(&focusrate::shootThroughBits, kVictimBit);
    else {
        InterlockedAnd(&focusrate::shootThroughBits, ~kVictimBit);
        InterlockedExchange(&focusrate::shootPadHeld, 0);
        InterlockedExchange(&focusrate::shootMouseHeld, 0);
        InterlockedExchange(&focusrate::shootKeyHeld, 0);
    }
}

// --- the body held natively from the first frame of the down ---
void Hold(Body& b, bool on) {
    if (!nativeHold || !holdCodeOk || b.key != LocalKey() || !b.entity) return;
    const uint32_t player = b.entity;
    if (on) {
        if (hold.entity == player) return;
        hold = HoldState{};
        hold.entity = player;
        hold.since = GetTickCount();
        hold.facingAt = InterlockedCompareExchange(&facingRestores, 0, 0);
        uint32_t flags = 0;
        if (Read(player + kInternalFlags, &flags, 4) && (flags & kMeleeEnabled)) {
            const uint32_t off = flags & ~kMeleeEnabled;
            hold.melee = WriteBytes(player + kInternalFlags, &off, 4);
            if (hold.melee) InterlockedIncrement(&meleeCleared);
        }
        const uint32_t lower = Flags(player, Info::Lower);
        hold.lower = dg::OwnedBits(kGroundMovement, lower);
        if (!Mask(player, Info::Lower, true, hold.lower)) hold.lower = 0;
        else if (hold.lower) InterlockedIncrement(&groundHeld);
        Line("downed hold: %08X melee %s (internal flags +0x3D8 %08X), ground movement %s (lower bits %02X -> %02X)", player, hold.melee ? "off" : "was off already", flags,
             hold.lower ? "off" : "was off already", lower, Flags(player, Info::Lower));
        return;
    }
    if (hold.entity != player) return;
    uint32_t flags = 0;
    if (hold.melee && Read(player + kInternalFlags, &flags, 4)) {
        flags |= kMeleeEnabled;
        if (WriteBytes(player + kInternalFlags, &flags, 4)) InterlockedIncrement(&meleeRestored);
    }
    const bool lowerBack = !hold.lower || Mask(player, Info::Lower, false, hold.lower);
    if (hold.lower && lowerBack) InterlockedIncrement(&groundRestored);
    Line("downed hold: %08X released after %lu ms: melee %s, ground movement %s; the body was turned back %ld time(s) meanwhile", player,
         static_cast<unsigned long>(GetTickCount() - hold.since), hold.melee ? "on again" : "untouched", !hold.lower ? "untouched" : lowerBack ? "on again" : "NOT put back",
         InterlockedCompareExchange(&facingRestores, 0, 0) - hold.facingAt);
    hold = HoldState{};
}
// The fall clip ran out while PlayerPainSM still holds the upper body: its last frame is held
// until the pain state has left (its switch bit back on), at most fallHoldMs.
bool HoldFallEnd(Body& b, DWORD now) {
    if (!ready || b.key != LocalKey()) return false;
    const uint32_t upper = Flags(b.entity, Info::Upper);
    const bool same = holdEntity == b.entity && holdSince;
    if (!dg::PainHolds(upper)) {
        if (same) {
            InterlockedIncrement(&fallHoldReleased);
            Line("downed gun: PlayerPainSM left %lu ms into the held fall end (upper bits %02X)", static_cast<unsigned long>(now - holdSince), upper);
        }
        holdSince = 0;
        return false;
    }
    if (!same) {
        holdEntity = b.entity;
        holdSince = now ? now : 1;
        InterlockedIncrement(&fallHolds);
        Line("downed gun: the fall clip ended with the upper body held (bits %02X: PlayerPainSM); its last frame stays up to %lu ms (state %08X, done %d)", upper,
             static_cast<unsigned long>(opt.fallHoldMs), scenepartner::CurrentState(b.entity), scenepartner::AnimDone(b.entity) ? 1 : 0);
    }
    if (now - holdSince < opt.fallHoldMs) return true;
    InterlockedIncrement(&fallHoldTimeouts);
    Line("downed gun: PlayerPainSM still holds after %lu ms of the held fall end; lying down anyway", static_cast<unsigned long>(now - holdSince));
    holdSince = 0;
    holdEntity = 0;
    return false;
}

// --- the gun in hand ---
void Begin(Body& b, DWORD now) {
    run = Run{};
    run.entity = b.entity;
    run.downAt = b.downAt;
    InterlockedIncrement(&begins);
    run.gun = Active(b.entity);
    if (run.gun) Read(run.gun, &run.gunVtable, 4);
    run.weapon = static_cast<dg::Weapon>(bot::GunKind(run.gun));
    run.policy = dg::PolicyFor(run.weapon);
    // the game's own fire state stops streams, releases blades and builds charges: every real gun fires natively
    if (opt.native && run.weapon != dg::Weapon::None && run.weapon != dg::Weapon::Other) run.policy.allowed = true;
    run.clipAtStart = ClipOf(run.gun);
    if (!run.policy.allowed) {
        InterlockedIncrement(&refusedWeapon);
        Line("downed gun: %08X lies with the %s (%08X): no firing from the floor, %s", b.entity, dg::WeaponName(run.weapon), run.gun, run.policy.why);
        return;
    }
    const uint32_t player = b.entity;
    const uint32_t upper = Flags(player, Info::Upper), logical = Flags(player, Info::Logical);
    run.upperOwned = dg::OwnedBits(kUpperBlock, upper);
    run.logicalOwned = dg::OwnedBits(kLogicalBlock, logical);
    const bool u = Mask(player, Info::Upper, true, run.upperOwned), l = Mask(player, Info::Logical, true, run.logicalOwned);
    if (!u) run.upperOwned = 0;
    if (!l) run.logicalOwned = 0;
    run.clip.Feed(run.clipAtStart);
    run.on = true;
    InterlockedIncrement(&readies);
    uint32_t flags = 0;
    Read(player + bot::kPlayerFlags, &flags, 4);
    const uint32_t aim = run.policy.twoHanded ? opt.aim2Id : opt.aim1Id, fire = run.policy.twoHanded ? opt.fire2Id : opt.fire1Id;
    Line("downed gun: %08X fires the %s %08X from the floor (%s, %s; clip %d, spare %d); disabled upper bits %02X of %02X (%s), logical %02X of %02X (%s); player flags %08X%s; "
         "aim %s %s, fire %s %s",
         player, dg::WeaponName(run.weapon), run.gun, run.policy.automatic ? "automatic" : "one shot per press", run.policy.twoHanded ? "two-handed" : "one-handed",
         run.clipAtStart, SpareOf(player, run.gun), run.upperOwned, upper, u ? "ok" : "FAILED", run.logicalOwned, logical, l ? "ok" : "FAILED", flags,
         (flags & kFlagLockCameraAim) ? " (LOCK_CAMERA_AIM: the crosshair is not used)" : "", run.policy.twoHanded ? opt.aim2 : opt.aim1,
         scenepartner::ValidState(player, aim) ? "resident" : "MISSING", run.policy.twoHanded ? opt.fire2 : opt.fire1, scenepartner::ValidState(player, fire) ? "resident" : "MISSING");
    (void)now;
}
void End(Body& b, const char* why) {
    if (!ready || run.entity != b.entity) return;
    if (run.aiming && run.groundOn) Mask(b.entity, Info::Lower, true, kGroundMovement);   // Hold(false) puts it back as it was
    if (run.on) {
        const bool u = Mask(b.entity, Info::Upper, false, run.upperOwned), l = Mask(b.entity, Info::Logical, false, run.logicalOwned);
        InterlockedIncrement(&ends);
        Line("downed gun: %08X done firing (%s): %lu shot(s), clip %d -> %d, the %s %08X still in hand %s; behaviour bits on again upper %02X (%s) logical %02X (%s)", b.entity, why,
             static_cast<unsigned long>(run.clip.shots), run.clipAtStart, ClipOf(run.gun), dg::WeaponName(run.weapon), run.gun, Active(b.entity) == run.gun ? "yes" : "NO",
             run.upperOwned, u ? "ok" : "FAILED", run.logicalOwned, l ? "ok" : "FAILED");
    }
    Through(false);
    run = Run{};
}
void Lost(Body& b, const char* why) {
    if (hold.entity == b.entity) hold = HoldState{};
    if (!ready || run.entity != b.entity) return;
    InterlockedIncrement(&lost);
    Through(false);
    Line("downed gun: the body %08X went (%s); nothing to put back", b.entity, why);
    run = Run{};
}

// --- firing ---
__declspec(noinline) bool MuzzleAimRaw(uint32_t gun, float* out) {
    __try {
        reinterpret_cast<void(__thiscall*)(void*, float*)>(base + kMuzzleAimRva)(reinterpret_cast<void*>(static_cast<uintptr_t>(gun)), out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The muzzle's own direction (Centered aiming off for the query) against the line to the crosshair point.
float NeededTurnDeg(uint32_t gun, const float* point) {
    alignas(16) float m[16]{};
    unsigned char* centered = reinterpret_cast<unsigned char*>(base + bot::kCenterAimingRva);
    const unsigned char was = *centered;
    *centered = 0;
    const bool ok = MuzzleAimRaw(gun, m);
    *centered = was;
    if (!ok) return -1.0f;
    float want[3] = {point[0] - m[12], point[1] - m[13], point[2] - m[14]};
    if (!dg::Normalize(want)) return -1.0f;
    return dg::AngleDeg(m + 8, want);
}
bool CrosshairPoint(float* out, float* off, bool* swapNeeded) {
    coop_marks::Camera c;
    uint32_t cpa = 0;
    unsigned char valid = 0;
    if (!overlay::CameraNow(c, 0, 0) || !Read(base + bot::kCenterPointRva, &cpa, 4) || !cpa || !Read(cpa + bot::kCenterPoint, out, 12)) return false;
    Read(cpa + kCenterValid, &valid, 1);
    *off = dg::RayDistance(c.pos, c.axis[2], out);
    *swapNeeded = !valid || !(*off < 0.5f);
    if (*swapNeeded)
        for (int k = 0; k < 3; ++k) out[k] = c.pos[k] + c.axis[2][k] * opt.aimDistanceM;
    return true;
}
void Fire(Body& b, DWORD now) {
    const uint32_t gun = run.gun;
    if (Active(b.entity) != gun) { InterlockedIncrement(&fireNotInHand); return; }
    uint32_t vt = 0, readyFn = 0, useFn = 0;
    if (!Read(gun, &vt, 4) || vt != run.gunVtable || !Read(vt + kReadySlot, &readyFn, 4) || readyFn != base + kGunReadyRva || !Read(vt + kUseSlot, &useFn, 4) ||
        useFn < base + 0x1000 || useFn >= base + gate::kRdataLo) {
        if (InterlockedIncrement(&fireSlotMismatch) <= 3) Line("downed gun: %s %08X vtable slots IsReadyToUse %08X / Use %08X not as expected; no shot", dg::WeaponName(run.weapon), gun, readyFn, useFn);
        return;
    }
    if (bot::ThisBool0(readyFn, gun) != 1) { InterlockedIncrement(&fireNotReady); return; }
    float point[3]{}, off = -1.0f;
    bool swap = false;
    const bool havePoint = CrosshairPoint(point, &off, &swap);
    const float turn = havePoint ? NeededTurnDeg(gun, point) : -1.0f;
    uint32_t cpa = 0;
    float saved[3]{};
    unsigned char validWas = 1;
    const bool swapped = havePoint && swap && Read(base + bot::kCenterPointRva, &cpa, 4) && cpa && Read(cpa + bot::kCenterPoint, saved, 12) &&
                         Read(cpa + kCenterValid, &validWas, 1) && WriteBytes(cpa + bot::kCenterPoint, point, 12);
    const unsigned char one = 1;
    if (swapped) { WriteBytes(cpa + kCenterValid, &one, 1); InterlockedIncrement(&firePointSwaps); }
    unsigned char* centered = reinterpret_cast<unsigned char*>(base + bot::kCenterAimingRva);
    float* cap = reinterpret_cast<float*>(base + kAimCapRva);
    const unsigned char centeredWas = *centered;
    const float capWas = *cap;
    *centered = 1;
    const bool raise = havePoint && std::isfinite(capWas) && capWas > 0.0f && capWas < opt.capDeg;
    if (raise) { *cap = opt.capDeg; InterlockedIncrement(&fireCapRaised); }
    const int before = ClipOf(gun), spareBefore = SpareOf(b.entity, gun);
    const bool called = bot::ThisVoid0(useFn, gun);
    const int after = ClipOf(gun);
    if (raise) *cap = capWas;
    *centered = centeredWas;
    if (swapped) { WriteBytes(cpa + bot::kCenterPoint, saved, 12); WriteBytes(cpa + kCenterValid, &validWas, 1); }
    InterlockedIncrement(called ? &fireCalls : &fireFaults);
    if (called && before > 0 && after == before) InterlockedIncrement(&fireNoAmmoTaken);
    afterShotUntil = now + 600;
    if (InterlockedIncrement(&fireLines) <= 40)
        Line("downed gun: Use() on the %s %s: clip %d -> %d, spare %d -> %d; crosshair point %.2f m off the camera ray%s; the muzzle needed %.1f deg (native cap %.0f%s); state %08X",
             dg::WeaponName(run.weapon), called ? "called" : "FAULTED", before, after, spareBefore, SpareOf(b.entity, gun), off, swapped ? " (a point on the ray used)" : "", turn,
             capWas, raise ? ", raised for the call" : "", scenepartner::CurrentState(b.entity));
}

// --- the pose ---
uint32_t PoseId(Body& b, dg::Pose p) {
    bool fb = false;
    const uint32_t idle = PickClip(b.entity, kIdle, fb);
    const uint32_t aimWant = run.policy.twoHanded ? opt.aim2Id : opt.aim1Id, fireWant = run.policy.twoHanded ? opt.fire2Id : opt.fire1Id;
    const uint32_t aim = aimWant && scenepartner::ValidState(b.entity, aimWant) ? aimWant : idle;
    if (p == dg::Pose::Aim) return aim;
    if (p == dg::Pose::Fire) return fireWant && scenepartner::ValidState(b.entity, fireWant) ? fireWant : aim;
    // the downed idle holds a one-handed grip: a two-handed gun lies in the two-handed drag pose
    return run.policy.twoHanded ? aim : idle;
}
bool Ours(Body& b, uint32_t id) { return id && (id == PoseId(b, dg::Pose::Idle) || id == PoseId(b, dg::Pose::Aim) || id == PoseId(b, dg::Pose::Fire)); }
void NoteForeign(uint32_t id, bool afterShot) {
    InterlockedIncrement(&foreignFrames);
    for (ForeignSeen& f : foreign) {
        if (f.id == id || !f.id) {
            f.id = id;
            ++f.count;
            if (afterShot) ++f.afterShot;
            return;
        }
    }
}
bool Show(Body& b, uint32_t id) {
    emotes::Guard(b.entity, id);
    if (!emotes::Play(b.entity, id)) { InterlockedIncrement(&poseFails); return false; }
    InterlockedIncrement(&posePlays);
    run.shown = id;
    b.playing = id;
    return true;
}
void MeasureAim(Body& b, DWORD now) {
    float point[3]{}, off = 0.0f;
    bool swap = false;
    if (!CrosshairPoint(point, &off, &swap)) return;
    const float turn = NeededTurnDeg(run.gun, point);
    if (turn < 0.0f) return;
    coop_marks::Camera c;
    if (!overlay::CameraNow(c, 0, 0)) return;
    const float bodyForward[3] = {b.lockMatrix[8], b.lockMatrix[9], b.lockMatrix[10]};
    const float relYaw = b.lockOk ? dg::RelativeYawDeg(bodyForward, c.axis[2]) : 0.0f;
    aimStats.Feed(relYaw, turn);
    static DWORD lastLine = 0;
    if (now - lastLine >= 2000 && InterlockedIncrement(&aimLines) <= 30) {
        lastLine = now;
        Line("downed gun aim: camera %.0f deg off the body's facing, pitch %.0f; the muzzle points %.1f deg away from the crosshair point; state %08X", relYaw,
             dg::PitchDeg(c.axis[2]), turn, scenepartner::CurrentState(b.entity));
    }
}
// --- the game's own aim (ShootMode=native) ---
// The aim and fire buttons reach the game. The lower body's manual aim transition (0x00895C15)
// needs ground movement on (Player+0x438 bit 4) and the aiming behaviour bit 7 (+0x298): ground
// movement comes back for as long as the aim button is held (the left stick and the keys stay
// muted), the body may turn with the aim and keeps that facing when the aim ends.
constexpr uint32_t kAimingBit = 0x80;
bool GridUsable(const Body& b);
bool Aiming(const Body& b) { return ready && opt.native && run.on && run.aiming && b.entity == run.entity; }
// with the aim grid the body keeps its facing; only the plain native aim turns it
bool FacingFree(const Body& b) { return Aiming(b) && !GridUsable(b); }
// The game's aim states set standing aim clips on the body for a frame before our lying pose comes
// back: while the aim button is down (the game sees it before our tick) and shortly after it, a
// foreign clip on the downed shooter is not played.
volatile LONG standRefused = 0;
bool RefuseStanding(uint32_t entity, uint32_t id) {
    if (!ready || !opt.native || !run.on || entity != run.entity || !entity) return false;
    const bool window = run.aiming || (focusrate::ShootHeld() & 1) || (run.aimEndAt && GetTickCount() - run.aimEndAt < 250);
    if (!window) return false;
    if (InterlockedIncrement(&standRefused) <= 8) Line("downed gun aim: the game's clip %08X on %08X kept off the lying body", id, entity);
    return true;
}
void NativeAim(Body& b, bool held, DWORD now) {
    const uint32_t player = b.entity;
    uint32_t behaviour = 0;
    Read(player + bot::kBehaviourFlags, &behaviour, 4);
    const bool bit7 = (behaviour & kAimingBit) != 0;
    scenekind::Reading r;
    const bool read = scenekind::ReadPlayer(player, r);
    const bool aimCam = read && r.camVtable == base + scenekind::kManualAimCamRva;
    if (held && !run.aiming) {
        run.aiming = true;
        run.aimSince = now;
        run.aimTicks = run.bit7Ticks = run.camTicks = run.aimShots = 0;
        run.lastCam = 0;
        run.lastLower[0] = 0;
        InterlockedIncrement(&nativeAims);
        if (hold.entity == player && hold.lower && !run.groundOn) {
            run.groundOn = Mask(player, Info::Lower, false, kGroundMovement);
            InterlockedIncrement(run.groundOn ? &nativeGroundOn : &nativeGroundFails);
        }
        if (InterlockedIncrement(&nativeLines) <= 60)
            Line("downed gun aim: starts (bit 7 %d, lower body %s, camera %s, lower bits %02X, ground movement %s for the aim)", bit7 ? 1 : 0, read ? r.lower : "?",
                 read ? scenekind::CameraName(r.camVtable) : "?", Flags(player, Info::Lower), run.groundOn ? "on" : hold.lower ? "NOT switched on" : "already on");
    }
    if (run.aiming) {
        ++run.aimTicks;
        InterlockedIncrement(&nativeAimTicks);
        if (bit7) { ++run.bit7Ticks; InterlockedIncrement(&nativeBit7Ticks); }
        if (aimCam) { ++run.camTicks; InterlockedIncrement(&nativeCamTicks); }
        if (read && (r.camVtable != run.lastCam || std::strcmp(r.lower, run.lastLower) != 0)) {
            if (InterlockedIncrement(&nativeLines) <= 60)
                Line("downed gun aim: %lu ms in: lower body %s, camera %s, bit 7 %d, state %08X", static_cast<unsigned long>(now - run.aimSince), r.lower,
                     scenekind::CameraName(r.camVtable), bit7 ? 1 : 0, scenepartner::CurrentState(player));
            run.lastCam = r.camVtable;
            std::snprintf(run.lastLower, sizeof(run.lastLower), "%s", r.lower);
        }
    }
    if (!held && run.aiming) {
        run.aiming = false;
        run.aimEndAt = now ? now : 1;
        if (run.groundOn) {
            Mask(player, Info::Lower, true, kGroundMovement);
            run.groundOn = false;
        }
        b.lockOk = Read(player + scenepartner::kMatrix, b.lockMatrix, sizeof(b.lockMatrix));   // the facing the aim left
        if (b.lockOk) InterlockedIncrement(&nativeRelocks);
        if (InterlockedIncrement(&nativeLines) <= 60)
            Line("downed gun aim: ends after %lu ms: bit 7 on %lu of %lu ticks, aim camera %lu ticks, %lu shot(s); facing locked again %s", static_cast<unsigned long>(now - run.aimSince),
                 static_cast<unsigned long>(run.bit7Ticks), static_cast<unsigned long>(run.aimTicks), static_cast<unsigned long>(run.camTicks),
                 static_cast<unsigned long>(run.aimShots), b.lockOk ? "where the aim left it" : "FAILED");
    }
}
// --- the aim grid (ShootMode=native, [Downed] AimGrid) ---
// An incapacitated L4D2 survivor aims through a matrix of poses while the body lies still. The grid
// clips hold 441 such poses (49 directions round, 9 heights); the frame whose arm points closest to
// the camera's aim is held by seeking, and the body keeps the facing it went down with.
struct GridOptions {
    bool on = true, flipX = false;
    char name1[64] = "", name2[64] = "";
    uint32_t id1 = 0, id2 = 0;
    uint32_t alt1 = 0, alt2 = 0;   // the same clip again under "<name>_b"
    bool rifle2 = false;   // the 2H state is the rifle clip, whose barrel directions differ
} grid;
const float (&Table2H())[coop_aimgrid::kFrames][3] { return grid.rifle2 ? coop_aimgrid::k2hRifle : coop_aimgrid::k2h; }
volatile LONG gridSeeks = 0, gridSeekFails = 0, gridLines = 0, gridStarts = 0, gridMissing = 0, gridSwaps = 0, gridDirect = 0;
// The aim the grid follows trails the camera's at GridTurnRate deg/s, so a fast mouse walks the
// pose through the neighbouring frames (each seek blends, SeekBlend) instead of jumping across.
float gridTurnRateDeg = 360.0f;
float gridDir[3]{};
bool gridDirSet = false;
LONGLONG gridQpc = 0;
void SmoothGridDir(float* d) {
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    const float dt = gridDirSet && f.QuadPart ? std::min(0.1f, static_cast<float>(q.QuadPart - gridQpc) / static_cast<float>(f.QuadPart)) : 0.0f;
    gridQpc = q.QuadPart;
    if (!gridDirSet) { std::memcpy(gridDir, d, sizeof(gridDir)); gridDirSet = true; return; }
    const float dot = std::max(-1.0f, std::min(1.0f, gridDir[0] * d[0] + gridDir[1] * d[1] + gridDir[2] * d[2]));
    const float angle = std::acos(dot) * 57.29578f, step = gridTurnRateDeg * dt;
    const float k = angle > step && angle > 0.01f ? step / angle : 1.0f;
    float n[3], len = 0.0f;
    for (int i = 0; i < 3; ++i) { n[i] = gridDir[i] + (d[i] - gridDir[i]) * k; len += n[i] * n[i]; }
    len = std::sqrt(len);
    if (len > 1e-4f) for (int i = 0; i < 3; ++i) gridDir[i] = n[i] / len;
    std::memcpy(d, gridDir, sizeof(gridDir));
}
uint32_t GridId(const Body& b) {
    const uint32_t id = run.policy.twoHanded ? grid.id2 : grid.id1;
    return grid.on && id && scenepartner::ValidState(b.entity, id) ? id : 0;
}
bool GridUsable(const Body& b) { return opt.native && dynamicOk && calib.unit != cd::TimeUnit::Unknown && GridId(b) != 0; }
// The frame whose arm direction (model space) is closest to the camera's aim.
int GridFrame(const Body& b, float& bestDot, float& az, float& el) {
    coop_marks::Camera c;
    if (!b.lockOk || !overlay::CameraNow(c, 0, 0)) return -1;
    float d[3];
    for (int r = 0; r < 3; ++r) {
        const float* row = &b.lockMatrix[r * 4];
        const float len = std::sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
        d[r] = len > 1e-4f ? (c.axis[2][0] * row[0] + c.axis[2][1] * row[1] + c.axis[2][2] * row[2]) / len : 0.0f;
    }
    if (grid.flipX) d[0] = -d[0];
    SmoothGridDir(d);
    az = std::atan2(d[0], d[2]) * 57.29578f;
    el = std::asin(std::max(-1.0f, std::min(1.0f, d[1]))) * 57.29578f;
    const auto& table = run.policy.twoHanded ? Table2H() : coop_aimgrid::k1h;
    int best = -1;
    bestDot = -2.0f;
    for (int i = 0; i < coop_aimgrid::kFrames; ++i) {
        const float dot = table[i][0] * d[0] + table[i][1] * d[1] + table[i][2] * d[2];
        if (dot > bestDot) { bestDot = dot; best = i; }
    }
    return best;
}
// The engine blends between two states, never from a state to another frame of itself, so a seek
// inside one grid clip snapped (30.11., user). Each change goes to the other copy of the clip (A/B,
// the same frames) through SetAnimationDynamic alone, which crossfades from the pose on screen.
uint32_t GridAlt(uint32_t id) {
    if (id == grid.id1) return grid.alt1;
    if (id == grid.id2) return grid.alt2;
    return 0;
}
bool OnGrid(uint32_t current, uint32_t id) { return current == id || (current && current == GridAlt(id)); }
bool GridShow(Body& b, uint32_t id, int frame) {
    const float seconds = coop_aimgrid::kFrames / 30.0f;
    const float start = cd::StartValue(calib.unit, (frame + 0.5f) / coop_aimgrid::kFrames, seconds);
    const uint32_t current = scenepartner::CurrentState(b.entity), alt = GridAlt(id);
    if (OnGrid(current, id) && alt && scenepartner::ValidState(b.entity, alt)) {
        const uint32_t next = current == id ? alt : id;
        emotes::Guard(b.entity, next);
        emotes::ownCall = true;
        const bool swapped = SetAnimDynamic(b.entity, next, start, BlendUnits(gridBlendSeconds));
        emotes::ownCall = false;
        if (swapped) {
            SetSpeed(b.entity, 0.001f);
            InterlockedIncrement(&gridSeeks);
            InterlockedIncrement(&gridSwaps);
            run.shown = next;
            b.playing = next;
            return true;
        }
    }
    InterlockedIncrement(&gridDirect);
    emotes::Guard(b.entity, id);
    const bool played = emotes::Play(b.entity, id);
    const bool moved = played && SetAnimDynamic(b.entity, id, start, BlendUnits(gridBlendSeconds));
    if (moved) SetSpeed(b.entity, 0.001f);   // held on the frame
    InterlockedIncrement(moved ? &gridSeeks : &gridSeekFails);
    if (played) { run.shown = id; b.playing = id; }
    return moved;
}
// True while the grid holds the aim pose; the plain pose logic then stays out of the way.
bool GridHold(Body& b, bool aiming, DWORD now) {
    const uint32_t id = aiming && GridUsable(b) ? GridId(b) : 0;
    if (!id) {
        if (run.gridFrame >= 0) {
            run.gridFrame = -1;
            run.pose = dg::Pose::Idle;
            if (const uint32_t idle = PoseId(b, dg::Pose::Idle)) Show(b, idle);
        }
        if (aiming && opt.native && grid.on && !GridId(b) && InterlockedIncrement(&gridMissing) == 1)
            Line("downed aim grid: %s is not resident on %08X; the plain aim pose is used", run.policy.twoHanded ? grid.name2 : grid.name1, b.entity);
        return false;
    }
    float dot = 0.0f, az = 0.0f, el = 0.0f;
    if (run.gridFrame < 0) gridDirSet = false;   // a new aim starts on the camera's direction
    const int frame = GridFrame(b, dot, az, el);
    if (frame < 0) return run.gridFrame >= 0;
    const bool first = run.gridFrame < 0;
    const auto& table = run.policy.twoHanded ? Table2H() : coop_aimgrid::k1h;
    // a little hysteresis, and at most one seek per 30 ms
    bool change = first || !OnGrid(scenepartner::CurrentState(b.entity), id);
    if (!change && frame != run.gridFrame && now - run.gridSeekAt >= 30) {
        const float* cur = table[run.gridFrame];
        const float* nxt = table[frame];
        change = (nxt[0] - cur[0]) * (nxt[0] - cur[0]) + (nxt[1] - cur[1]) * (nxt[1] - cur[1]) + (nxt[2] - cur[2]) * (nxt[2] - cur[2]) > 1e-4f;
    }
    if (change) {
        GridShow(b, id, frame);
        run.gridFrame = frame;
        run.gridSeekAt = now;
    }
    if (first) {
        InterlockedIncrement(&gridStarts);
        Line("downed aim grid: on (%s), aim %.0f deg round, %.0f deg up in body space -> frame %d (match %.2f)", run.policy.twoHanded ? "two-handed" : "one-handed", az, el,
             frame, dot);
    } else if (now - run.gridLineAt >= 2000 && InterlockedIncrement(&gridLines) <= 30) {
        run.gridLineAt = now;
        Line("downed aim grid: aim %.0f deg round, %.0f deg up -> frame %d (match %.2f), seeks %ld", az, el, frame, dot, gridSeeks);
    }
    return true;
}
bool KeepPose(Body& b, DWORD now) {
    if (!ready || b.key != LocalKey()) return false;
    if (b.state != State::Downed) {
        // being revived: the plain lying clip again
        if (run.shown && run.entity == b.entity) { run.shown = 0; run.pose = dg::Pose::Idle; PlayRole(b, kIdle, now); }
        return false;
    }
    if (run.entity != b.entity || run.downAt != b.downAt) Begin(b, now);
    if (!run.on) {
        // a two-handed gun that may not fire still lies with a two-handed grip
        if (!run.policy.twoHanded || !run.gun || Active(b.entity) != run.gun || !opt.aim2Id || !scenepartner::ValidState(b.entity, opt.aim2Id)) return false;
        const uint32_t current = scenepartner::CurrentState(b.entity);
        if (current != opt.aim2Id || scenepartner::AnimDone(b.entity)) Show(b, opt.aim2Id);
        return true;
    }
    if (Active(b.entity) != run.gun) {
        if (!run.told) {
            run.told = true;
            InterlockedIncrement(&gunChanged);
            Line("downed gun: the gun in hand changed under the downed body (now %08X, was %08X): no more firing this down", Active(b.entity), run.gun);
        }
        return false;
    }
    const uint32_t player = b.entity;
    const uint32_t upAgain = dg::Reasserted(run.upperOwned, Flags(player, Info::Upper)), logAgain = dg::Reasserted(run.logicalOwned, Flags(player, Info::Logical));
    if (upAgain || logAgain) {
        if (InterlockedIncrement(&maskReasserts) <= 5) Line("downed gun: the game enabled bits of ours again (upper %02X, logical %02X); disabled again", upAgain, logAgain);
        Mask(player, Info::Upper, true, upAgain);
        Mask(player, Info::Logical, true, logAgain);
    }
    const LONG held = focusrate::ShootHeld();
    const LONG pressed = held & ~run.heldWas;
    run.heldWas = held;
    const bool aiming = (held & 1) != 0;
    if (aiming) InterlockedIncrement(&aimFrames);
    if (held & 2) InterlockedIncrement(&fireFrames);
    if (pressed & 2) InterlockedIncrement(&firePresses);
    if (opt.native) NativeAim(b, aiming, now);
    else if ((pressed & 2) || (run.policy.automatic && (held & 2))) Fire(b, now);
    const int clipNow = ClipOf(run.gun);
    const int clipBefore = run.clip.last;
    const int d = run.clip.Feed(clipNow);
    if (d > 0) {
        InterlockedExchangeAdd(&shots, d);
        if (opt.native) {
            InterlockedExchangeAdd(&nativeShots, d);
            run.aimShots += static_cast<uint32_t>(d);
            uint32_t behaviour = 0;
            Read(b.entity + bot::kBehaviourFlags, &behaviour, 4);
            if (InterlockedIncrement(&nativeLines) <= 60)
                Line("downed gun: native shot from the %s: clip %d -> %d, spare %d, bit 7 %d, aiming %lu ms", dg::WeaponName(run.weapon), clipBefore, clipNow, SpareOf(b.entity, run.gun),
                     (behaviour & kAimingBit) ? 1 : 0, static_cast<unsigned long>(run.aiming ? now - run.aimSince : 0));
        }
        run.shotAt = now;
        run.shotSeen = true;
    } else if (d < 0) {
        InterlockedIncrement(&refills);
    }
    if (GridHold(b, aiming, now)) {
        MeasureAim(b, now);
        return true;
    }
    const dg::Pose pose = dg::PickPose(aiming, now - run.shotAt, opt.fireMs, run.shotSeen);
    const uint32_t want = PoseId(b, pose);
    const uint32_t current = scenepartner::CurrentState(b.entity);
    if (pose != run.pose || (pose == dg::Pose::Fire && run.shotAt == now)) {
        run.pose = pose;
        if (want) Show(b, want);
    } else if (want && current != want) {
        if (!Ours(b, current)) {
            const bool afterShot = static_cast<LONG>(afterShotUntil - now) > 0;
            NoteForeign(current, afterShot);
            const coop_emotes::GuardSet::Slot* g = emotes::guards.Find(b.entity);
            if (InterlockedIncrement(&foreignLines) <= 20)
                Line("downed gun: foreign state %08X over the lying pose%s; last foreign SetAnimation %08X from %08X; %s shown again", current, afterShot ? " right after a shot" : "",
                     g ? g->foreignId : 0, g ? g->foreignFrom : 0, dg::PoseName(pose));
        }
        Show(b, want);
    } else if (want && pose != dg::Pose::Fire && scenepartner::AnimDone(b.entity)) {
        Show(b, want);   // the loops
    }
    if (aiming || static_cast<LONG>(afterShotUntil - now) > 0) MeasureAim(b, now);
    return true;
}
void Tick(DWORD now) {
    (void)now;
    if (!ready) return;
    const Body* b = Find(LocalKey());
    const bool on = run.on && b && b->entity == run.entity && b->state == State::Downed && !menuOpen;
    const bool was = (InterlockedCompareExchange(&focusrate::shootThroughBits, 0, 0) & kVictimBit) != 0;
    if (on != was) Through(on);
}

void ReadName(const std::string& ini, const char* key, const char* fallback, char* out, size_t size, uint32_t& id) {
    GetPrivateProfileStringA("Downed", key, fallback, out, static_cast<DWORD>(size), ini.c_str());
    id = out[0] ? coop_emotes::Sdbm(out) : 0;
}
bool Matches(uint32_t rva, const unsigned char* bytes, unsigned size, unsigned skip) {
    unsigned char actual[24]{};
    if (size > sizeof(actual) || !Read(base + rva, actual, size)) return false;
    // a detour by someone else at the entry still leads here when the bytes after it match
    return std::memcmp(actual, bytes, size) == 0 || (actual[0] == 0xE9 && std::memcmp(actual + skip, bytes + skip, size - skip) == 0);
}
// --- the fire layer (analysis/DOWNED_FIRE_AIM_LAYERS_2026-11-30.md) ---
// A native shot plays the gun's standing fire clip on animation slot 1 from m_thoracic up
// (PlayerUseItemSM::StartUseWithAnim 0x0088CC00), over the lying pose: chest, arms and gun snapped
// to the standing aim (30.11., user). PlayerUseItemSM::ShouldPlayAnim (0x0089CCF0, thiscall, al;
// the player at [sm+0x50]) picks that path; answering no for the local downed shooter sends the
// shot through StartUseNoAnim (0x00874A30), which fires at once and, with aim bit 7 set, does not
// turn the body. Our own recoil: the grid's aim kicks up and settles back (GridTurnRate).
// [Downed] SkipFireLayer=0 lets the layer play again.
constexpr uint32_t kShouldPlayAnimRva = 0x49CCF0;
bool skipFireLayer = true;
float recoilDeg = 4.0f;
safetyhook::InlineHook shouldPlayHook;
volatile LONG fireLayerSkipped = 0, fireLayerPassed = 0, fireLayerLines = 0;
bool __fastcall OnShouldPlayAnim(void* sm, void*) {
    uint32_t player = 0;
    if (skipFireLayer && Read(reinterpret_cast<uintptr_t>(sm) + 0x50, &player, 4) && player) {
        const Body* b = Find(LocalKey());
        if (b && b->owned && b->entity == player && cd::Lying(b->state)) {
            InterlockedIncrement(&fireLayerSkipped);
            if (gridDirSet && recoilDeg > 0.0f) {   // body space: y is up
                const float k = std::sin(recoilDeg / 57.29578f);
                gridDir[1] += k;
                const float len = std::sqrt(gridDir[0] * gridDir[0] + gridDir[1] * gridDir[1] + gridDir[2] * gridDir[2]);
                if (len > 1e-4f) for (float& v : gridDir) v /= len;
            }
            if (InterlockedIncrement(&fireLayerLines) <= 10) {
                uint32_t fireAnim = 0, bone = 0;
                Read(player + 0x44C, &fireAnim, 4);
                Read(player + 0x450, &bone, 4);
                Line("downed shot: the gun's fire layer (state %08X from bone %u) left out, the shot goes the no-anim way; recoil %.1f deg on the grid", fireAnim, bone,
                     recoilDeg);
            }
            return false;
        }
    }
    InterlockedIncrement(&fireLayerPassed);
    return shouldPlayHook.thiscall<bool>(sm);
}
// --- the procedural aim twist ---
// BoneAiming (Player+0xD00) turns m_pelvisnull up to 25 deg, m_lumbar 20 and m_thoracic 10 toward
// the camera, relative to the upright entity, on top of the final pose (GunAim while aiming, head
// tracking otherwise). On a lying body the pelvis null carries the whole skeleton, so the whole
// body turned with the aim while its matrix never moved (30.11., facing restores 0). While a body
// lies, a running BoneAiming is stopped at once (Stop(false) 0x00E92FA0) before its Update.
constexpr uint32_t kBoneAimUpdateRva = 0xAC8C90, kBoneAimStopRva = 0xA92FA0, kBoneAimOffset = 0xD00, kBoneAimState = 0x1C;
bool skipBoneAim = true;
safetyhook::InlineHook boneAimHook;
volatile LONG boneAimStops = 0, boneAimLines = 0;
bool LyingEntity(uint32_t entity) {
    for (const Body& b : bodies)
        if (b.entity == entity && (b.state == State::Falling || cd::Lying(b.state))) return true;
    return false;
}
void __fastcall OnBoneAimUpdate(void* aim, void*, uint32_t nowMs, uint32_t dt) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(aim);
    if (skipBoneAim && a > kBoneAimOffset && LyingEntity(static_cast<uint32_t>(a - kBoneAimOffset))) {
        uint32_t state = 0;
        if (Read(a + kBoneAimState, &state, 4) && state != 0 && state != 3) {
            reinterpret_cast<void(__thiscall*)(void*, bool)>(base + kBoneAimStopRva)(aim, false);
            InterlockedIncrement(&boneAimStops);
            if (InterlockedIncrement(&boneAimLines) <= 8)
                Line("downed: the game's aim twist (BoneAiming state %u) on the lying body %08X stopped", state, static_cast<uint32_t>(a - kBoneAimOffset));
        }
    }
    boneAimHook.thiscall<void>(aim, nowMs, dt);
}
void Install(FILE* log, const std::string& ini) {
    opt.muteButtons = GetPrivateProfileIntA("Downed", "MuteMouseButtons", 1, ini.c_str()) != 0;
    if (installed && opt.muteButtons) InterlockedOr(&focusrate::buttonMuteBits, kVictimBit | kReviverBit);
    static const unsigned char kDisable[] = {0x8B, 0x51, 0x04, 0x8B, 0x44, 0x24, 0x04, 0xF7, 0xD0, 0x23, 0xC2, 0x89, 0x41, 0x04, 0x3B, 0xC2};
    static const unsigned char kEnable[] = {0x8B, 0x51, 0x04, 0x8B, 0xC2, 0x0B, 0x44, 0x24, 0x04, 0x89, 0x41, 0x04, 0x3B, 0xC2};
    // mov ecx,[esp+4] / mov eax,[ecx+3D8h] / shr eax,5 / test al,1 (the melee transition's check)
    static const unsigned char kMeleeCheck[] = {0x8B, 0x4C, 0x24, 0x04, 0x8B, 0x81, 0xD8, 0x03, 0x00, 0x00, 0xC1, 0xE8, 0x05, 0xA8, 0x01};
    uint32_t lowerSlots[2]{};
    nativeHold = GetPrivateProfileIntA("Downed", "NativeHold", 1, ini.c_str()) != 0;
    holdCodeOk = installed && Matches(kLowerDisableRva, kDisable, sizeof(kDisable), 5) && Matches(kLowerEnableRva, kEnable, sizeof(kEnable), 5) &&
                 Matches(0x480500, kMeleeCheck, sizeof(kMeleeCheck), 5) && Read(base + kLowerInfoVtableRva, lowerSlots, 8) && lowerSlots[0] == base + kLowerDisableRva &&
                 lowerSlots[1] == base + kLowerEnableRva;
    std::fprintf(log, "downed native hold %s: melee flag Player+0x3D8 bit 5 and the lower body's ground movement off while held (code %s)\n",
                 !nativeHold ? "off ([Downed] NativeHold=0)" : holdCodeOk ? "on" : "NOT installed", holdCodeOk ? "ok" : "MISMATCH");
    opt.shooting = GetPrivateProfileIntA("Downed", "Shooting", 0, ini.c_str()) != 0;
    if (!opt.shooting || !installed) {
        std::fprintf(log, "downed shooting %s; mouse buttons and wheel %s while downed or reviving\n", opt.shooting ? "NOT installed (downed is not)" : "off ([Downed] Shooting=0)",
                     installed && opt.muteButtons ? "held back" : "not held back");
        return;
    }
    opt.fireMs = static_cast<uint32_t>(IniInt(ini, "Downed", "ShootFireMs", 150, 30, 3000));
    char mode[16]{};
    GetPrivateProfileStringA("Downed", "ShootMode", "native", mode, sizeof(mode), ini.c_str());
    opt.native = _stricmp(mode, "direct") != 0;
    opt.fallHoldMs = static_cast<uint32_t>(IniInt(ini, "Downed", "ShootFallHoldMs", 1500, 0, 5000));
    opt.aimDistanceM = IniFloat(ini, "Downed", "ShootAimDistanceM", 20.0f, 2.0f, 200.0f);
    opt.capDeg = IniFloat(ini, "Downed", "ShootAimCapDeg", 180.0f, 1.0f, 180.0f);
    ReadName(ini, "ShootAimState1H", "pc_1h_drag_aim", opt.aim1, sizeof(opt.aim1), opt.aim1Id);
    grid.on = GetPrivateProfileIntA("Downed", "AimGrid", 1, ini.c_str()) != 0;
    grid.flipX = GetPrivateProfileIntA("Downed", "AimGridFlipX", 0, ini.c_str()) != 0;
    {
        char rate[32] = "";
        GetPrivateProfileStringA("Downed", "AimGridTurnRate", "360", rate, sizeof(rate), ini.c_str());
        const float v = static_cast<float>(std::atof(rate));
        gridTurnRateDeg = v >= 30.0f && v <= 5000.0f ? v : 360.0f;
    }
    ReadName(ini, "AimGridState1H", "coop_down_aim_grid_1h", grid.name1, sizeof(grid.name1), grid.id1);
    {
        char alt[80];
        std::snprintf(alt, sizeof(alt), "%s_b", grid.name1);
        grid.alt1 = grid.name1[0] ? coop_emotes::Sdbm(alt) : 0;
    }
    ReadName(ini, "AimGridState2H", "coop_down_aim_grid_2h_rifle", grid.name2, sizeof(grid.name2), grid.id2);
    grid.rifle2 = std::strstr(grid.name2, "_rifle") != nullptr;
    {
        char alt[80];
        std::snprintf(alt, sizeof(alt), "%s_b", grid.name2);
        grid.alt2 = grid.name2[0] ? coop_emotes::Sdbm(alt) : 0;
    }
    ReadName(ini, "ShootAimState2H", "pc_2h_drag_aim", opt.aim2, sizeof(opt.aim2), opt.aim2Id);
    ReadName(ini, "ShootFireState1H", "pc_1h_drag_aim_fire", opt.fire1, sizeof(opt.fire1), opt.fire1Id);
    ReadName(ini, "ShootFireState2H", "pc_2h_drag_aim_fire", opt.fire2, sizeof(opt.fire2), opt.fire2Id);
    static const unsigned char kUpperEnableBytes[] = {0x8B, 0x51, 0x04, 0x8B, 0xC2, 0x0B, 0x44, 0x24, 0x04, 0x89, 0x41, 0x04, 0x3B, 0xC2};
    // sub esp,18h / push ebx / push esi / mov esi,ecx / xor ebx,ebx / test byte [esi+390h],4 (plain ret)
    static const unsigned char kGunUse[] = {0x83, 0xEC, 0x18, 0x53, 0x56, 0x8B, 0xF1, 0x33, 0xDB, 0xF6, 0x86, 0x90, 0x03, 0x00, 0x00, 0x04};
    // push ebx / push esi / mov esi,ecx / mov bl,1 / call (plain ret)
    static const unsigned char kGunReady[] = {0x53, 0x56, 0x8B, 0xF1, 0xB3, 0x01, 0xE8};
    // push ebp / mov ebp,esp / and esp,-16 / sub esp,84h / push ebx / push esi / push edi / mov edi,[ebp+8] (ret 4)
    static const unsigned char kMuzzle[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0, 0x81, 0xEC, 0x84, 0x00, 0x00, 0x00, 0x53, 0x56, 0x57, 0x8B, 0x7D, 0x08};
    // movss xmm0,[0x01F60D88] inside GetMuzzleAim: the turn cap toward the crosshair
    unsigned char capLoad[8] = {0xF3, 0x0F, 0x10, 0x05, 0, 0, 0, 0};
    const uint32_t capAddress = static_cast<uint32_t>(base + kAimCapRva);
    std::memcpy(capLoad + 4, &capAddress, 4);
    // cmp byte [0x01F5E088],0 inside GetMuzzleAim: the Centered aiming byte
    unsigned char centeredLoad[7] = {0x80, 0x3D, 0, 0, 0, 0, 0x00};
    const uint32_t centeredAddress = static_cast<uint32_t>(base + bot::kCenterAimingRva);
    std::memcpy(centeredLoad + 2, &centeredAddress, 4);
    const bool sites = Matches(kUpperDisableRva, kDisable, sizeof(kDisable), 5) && Matches(kUpperEnableRva, kUpperEnableBytes, sizeof(kUpperEnableBytes), 5) &&
                       Matches(kLogicalDisableRva, kDisable, sizeof(kDisable), 5) && Matches(kLogicalEnableRva, kEnable, sizeof(kEnable), 5) &&
                       Matches(kGunUseRva, kGunUse, sizeof(kGunUse), 5) && Matches(kGunReadyRva, kGunReady, sizeof(kGunReady), 5) &&
                       Matches(kMuzzleAimRva, kMuzzle, sizeof(kMuzzle), 6) && Matches(0x9B0910, capLoad, sizeof(capLoad), 0) && Matches(0x9B088B, centeredLoad, sizeof(centeredLoad), 0);
    uint32_t upperSlots[2]{}, logicalSlots[2]{};
    const bool vtables = Read(base + kUpperInfoVtableRva, upperSlots, 8) && upperSlots[0] == base + kUpperDisableRva && upperSlots[1] == base + kUpperEnableRva &&
                         Read(base + kLogicalInfoVtableRva, logicalSlots, 8) && logicalSlots[0] == base + kLogicalDisableRva && logicalSlots[1] == base + kLogicalEnableRva;
    float capNow = 0.0f;
    Read(base + kAimCapRva, &capNow, 4);
    ready = sites && vtables && holdCodeOk && focusrate::panelGate;
    if (ready && opt.native) emotes::refuseForeign = RefuseStanding;
    skipBoneAim = GetPrivateProfileIntA("Downed", "StopAimTwist", 1, ini.c_str()) != 0;
    if (skipBoneAim) {
        unsigned char stop[6]{};
        // push ecx / push esi / mov esi,ecx / mov eax,[esi+1Ch]
        static const unsigned char kUpdate[] = {0x51, 0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x1C};
        if (!Read(base + kBoneAimStopRva, stop, 6) || std::memcmp(stop, "\x83\x79\x1C\x00\x74\x25", 6) != 0 ||
            !hook_site::Install(log, "downed BoneAiming::Update (aim twist)", base + kBoneAimUpdateRva, kUpdate, sizeof(kUpdate), reinterpret_cast<void*>(OnBoneAimUpdate),
                                boneAimHook))
            skipBoneAim = false;
    }
    std::fprintf(log, "downed aim twist on lying bodies: %s\n", skipBoneAim ? "stopped" : "left to the game (StopAimTwist=0 or a check failed)");
    skipFireLayer = GetPrivateProfileIntA("Downed", "SkipFireLayer", 1, ini.c_str()) != 0;
    recoilDeg = IniFloat(ini, "Downed", "RecoilDeg", 4.0f, 0.0f, 20.0f);
    if (ready && opt.native && skipFireLayer) {
        // push ebx / push esi / mov esi,ecx / xor bl,bl (no relative operands)
        static const unsigned char kShouldPlay[] = {0x53, 0x56, 0x8B, 0xF1, 0x32, 0xDB};
        if (!hook_site::Install(log, "downed PlayerUseItemSM::ShouldPlayAnim (fire layer)", base + kShouldPlayAnimRva, kShouldPlay, sizeof(kShouldPlay),
                                reinterpret_cast<void*>(OnShouldPlayAnim), shouldPlayHook))
            skipFireLayer = false;
    }
    std::fprintf(log, "downed fire layer while downed: %s, recoil %.1f deg on the aim grid\n", skipFireLayer ? "left out (shots go the no-anim way)" : "played (SkipFireLayer=0 or the hook failed)",
                 recoilDeg);
    std::fprintf(log, "downed shooting mode %s (%s)\n", opt.native ? "native" : "direct",
                 opt.native ? "the game's own aim and fire states run under the lying clip" : "the gun's Item::Use on each press");
    std::fprintf(log, "downed shooting %s: call sites %s, behaviour info vtables %s, native hold %s, input gate %s; aim cap at %08X now %.1f deg (raised to %.0f for a shot), "
                      "states 1H aim %s fire %s, 2H aim %s fire %s, fire clip %lu ms, fall hold %lu ms; blocked: flamethrower, ripper, contact beam\n",
                 ready ? "on" : "NOT installed", sites ? "ok" : "MISMATCH", vtables ? "ok" : "MISMATCH", holdCodeOk ? "ok" : "MISMATCH (needed)", focusrate::panelGate ? "ok" : "NOT taken",
                 capAddress, capNow, opt.capDeg, opt.aim1, opt.fire1, opt.aim2, opt.fire2, static_cast<unsigned long>(opt.fireMs), static_cast<unsigned long>(opt.fallHoldMs));
}
void WriteDiagnostics(FILE* log) {
    if (!ready && !InterlockedCompareExchange(&focusrate::buttonFramesMuted, 0, 0) && !meleeCleared && !groundHeld) return;
    const LONG sig = begins * 3 + refusedWeapon * 5 + readies * 7 + ends * 11 + shots * 13 + fireCalls * 17 + fireNotReady * 19 + foreignFrames * 23 + firePresses * 29 +
                     fallHolds * 31 + meleeCleared * 37 + focusrate::buttonFramesMuted * 41 + lost * 43 + gunChanged * 47 + fireNoAmmoTaken * 53 + aimFrames * 59 + nativeAims * 61 + nativeShots * 67 + fireLayerSkipped * 71 + fireLayerPassed * 73;
    static LONG last = -1;
    if (sig == last) return;
    last = sig;
    char bins[260];
    aimStats.Format(bins, sizeof(bins));
    std::fprintf(log, "downed shooting: downs=%ld refused_weapon=%ld firing=%ld ended=%ld lost=%ld gun_changed=%ld | presses=%ld fire_frames=%ld aim_frames=%ld | Use calls=%ld faults=%ld "
                      "not_ready=%ld not_in_hand=%ld slot_mismatch=%ld no_ammo_taken=%ld point_swaps=%ld cap_raised=%ld | shots=%ld refills=%ld | pose plays=%ld fails=%ld "
                      "foreign_frames=%ld | pain hold=%ld released=%ld timeouts=%ld | native hold melee off=%ld back=%ld ground off=%ld back=%ld | masks faults=%ld reasserts=%ld | "
                      "mouse buttons muted frames=%ld\n",
                 begins, refusedWeapon, readies, ends, lost, gunChanged, firePresses, fireFrames, aimFrames, fireCalls, fireFaults, fireNotReady, fireNotInHand, fireSlotMismatch,
                 fireNoAmmoTaken, firePointSwaps, fireCapRaised, shots, refills, posePlays, poseFails, foreignFrames, fallHolds, fallHoldReleased, fallHoldTimeouts, meleeCleared,
                 meleeRestored, groundHeld, groundRestored, maskFaults, maskReasserts, InterlockedCompareExchange(&focusrate::buttonFramesMuted, 0, 0));
    std::fprintf(log, "downed aim grid %s (1H %s, 2H %s with the %s table, flip x %d): starts=%ld seeks=%ld (A/B crossfades %ld, direct %ld) failed=%ld not resident=%ld\n", grid.on ? "on" : "off", grid.name1, grid.name2, grid.rifle2 ? "rifle" : "2H",
                 grid.flipX ? 1 : 0, gridStarts, gridSeeks, gridSwaps, gridDirect, gridSeekFails, gridMissing);
    std::fprintf(log, "downed shooting native: standing clips kept off=%ld\n", standRefused);
    std::fprintf(log, "downed shooting fire layer: left out=%ld played=%ld (all players) | aim twists stopped=%ld\n", fireLayerSkipped, fireLayerPassed, boneAimStops);
    std::fprintf(log, "downed shooting native: aims=%ld ticks=%ld bit7_ticks=%ld aim_camera_ticks=%ld shots=%ld ground_on=%ld ground_fails=%ld relocks=%ld\n", nativeAims,
                 nativeAimTicks, nativeBit7Ticks, nativeCamTicks, nativeShots, nativeGroundOn, nativeGroundFails, nativeRelocks);
    std::fprintf(log, "downed shooting: how far the muzzle points from the crosshair point, by camera yaw off the facing (mean/worst deg, frames): %s\n", bins[0] ? bins : "none");
    if (foreign[0].id) {
        std::fprintf(log, "downed shooting: foreign states over the lying pose");
        for (const ForeignSeen& f : foreign)
            if (f.id) std::fprintf(log, " %08X x%lu (after a shot %lu)", f.id, static_cast<unsigned long>(f.count), static_cast<unsigned long>(f.afterShot));
        std::fprintf(log, "\n");
    }
}
}  // namespace gun
}  // namespace downed
