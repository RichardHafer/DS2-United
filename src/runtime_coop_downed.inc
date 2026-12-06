// Dead Space 2 United by Richard Hafer.
// Downed and revive ([Downed], off by default; design E:\DS1_Work\design_20261129\DOWNED_REVIVE.md,
// rules in coop_downed.h). A lethal hit on an eligible body leaves it at 1 health on the floor;
// it bleeds out on a game-time pool unless a partner or a bot holds the revive key near it.
//  * The lethal hit: HealthComponent::HandleDamage (0x00F74D60, the bot floor hook) calls the
//    component's SetHealth (vtable +0x20, 0x00F84C60, thiscall(float), ret 4), and SetHealth itself
//    sends the death message and BroadcastAuthoritativeDeath when the health crosses zero. So the
//    floor cannot be written afterwards: the hit's amount (DamageData +0x50) is cut to leave 1
//    health before the original runs and put back after it.
//  * While held (falling, downed, reviving, getting up) Player::ShouldProcessDamage refuses every
//    hit; a lying body's hits drain the pool instead (no hit reactions over the lying clip).
//  * Bleed-out: SetHealth(0) through the same slot on the game thread, so PlayerDeathSM and every
//    existing death rule (respawn, spectate, death sync) run natively. In the DS1 level the body
//    stands up at the fall guard's safe spot instead ([Downed] Ds1LevelNoDeath, the native crash
//    after a death there).
//  * Clips through Player::SetAnimation with the emote module's idle guard and SetAnimation trace;
//    a state the game replaces is played again and counted. Input held through focusrate.
//  * NO_PAIRED (Player +0x3DC bit 30, read by CanNPCPairAttackPlayer 0x00FEEE80) is set while held.
//  * Each machine owns its own Isaac, the host owns the bots. DOWN packets carry the owner's state;
//    a reviver asks the owner with RVIV, the owner accepts one reviver at a time.
namespace downed {
namespace cd = coop_downed;
using cd::State;
constexpr LONG kVictimBit = 32, kReviverBit = 64;   // focusrate::PanelHolds, after the emotes' 8 and 16
constexpr uint8_t kNobody = cd::kNobody;
constexpr uint32_t kDamageType = 0x54, kKnockdownBits = 0x8028, kExplosionBits = 0x8008;
bool explosionsKill = true;
volatile LONG explosionDeaths = 0;
constexpr uint32_t kDamageAmount = 0x50, kHealthFlags = 0xC4, kSetHealthSlot = 0x20, kSetHealthRva = 0xB84C60;
constexpr uint32_t kForward = 0xB0, kSequenceAttributes = 0x0C, kSequenceSettings = 0x74, kScriptedDeathFlag = 0x10;
constexpr unsigned kMaxBodies = 12;
constexpr bool SizeFree(size_t size) {
    for (size_t s : kPacketSizes)
        if (s == size) return false;
    return size != sizeof(coop_emotes::Packet) && size != static_cast<size_t>(mesh::kPacketBytes);
}
static_assert(SizeFree(sizeof(cd::StatePacket)) && SizeFree(sizeof(cd::RevivePacket)) && sizeof(cd::StatePacket) != sizeof(cd::RevivePacket),
              "a downed packet shares a size with another co-op packet");

cd::Config cfg;
bool installed = false, codeOk = false, guardsOk = false, refuseScriptedDeaths = false, ds1NoDeath = true, lookWhileDown = true, ghostFallback = true, audio = true;
bool botReviveHumans = true, botReviveBots = true, botReviveUnderFire = false;
float botReviveSafeM = 6.0f, botReviveAbortDamage = 25.0f;
// A wait for the body to be safe ends after this: enemies the bots do not fight (unaware ones, ones
// behind a wall) kept a reviver standing beside the body until it bled out (01.12., user).
DWORD botReviveWaitMaxMs = 4000;
volatile LONG botWaitsGivenUp = 0;
int reviveKey = 'E';
coop_camtools::PadBind revivePad;
char revivePadText[24] = "A", enemyMode[16] = "finish";
DWORD fallMaxMs = 3000, getUpMaxMs = 6500, bleedoutMaxMs = 2500, invulnMs = 2000, fallInvulnMs = 500;

// The clips, by role. Each name is an INI key; a missing one falls back or holds the body still.
enum Role : int { kFall = 0, kIdle, kReviver, kGetUp, kBleedout, kRoles };
const char* const kRoleKeys[kRoles] = {"FallState", "IdleState", "ReviverState", "GetUpState", "BleedoutState"};
const char* const kRoleDefaults[kRoles] = {"coop_down_fall_back", "coop_down_idle_loop", "coop_revive_reviver_loop", "coop_revive_victim_getup", "coop_down_bleedout"};
const char* const kFallbackKeys[kRoles] = {nullptr, "FallbackIdleState", nullptr, "FallbackGetUpState", nullptr};
const char* const kFallbackDefaults[kRoles] = {nullptr, "pc_1h_drag_aim", nullptr, "pc_dragstand_to_1h_idle", nullptr};
const bool kRoleLoops[kRoles] = {false, true, true, false, false};
struct Clip { char name[64] = "", fallback[64] = ""; uint32_t id = 0, fallbackId = 0; float seconds = 0.0f; };
Clip clips[kRoles];
// Clip lengths in frames at 30 fps ([Downed] FallFrames ...), for seeking and the synced get-up.
const char* const kFrameKeys[kRoles] = {"FallFrames", "IdleFrames", "ReviverFrames", "GetUpFrames", "BleedoutFrames"};
const int kFrameDefaults[kRoles] = {61, 242, 151, 177, 46};
bool syncGetUp = true;

// --- seeking: Animated::SetAnimationDynamic (0x00751D40, thiscall(id, float start, float duration,
// int outType, int inType), ret 0x14, al = played). The game itself copies a running clip with
// it (0x00BA2ABA: id [view+0x14], start float [view+0x1C], duration 0). Called right after
// Player::SetAnimation in the same frame it changes that transition (ChangeLastTransitionByIdDynamic).
// The units of view +0x1C are measured at run time (coop_downed.h Calibration); until then
// nothing seeks and the clips play from the start as before.
constexpr uint32_t kSetAnimDynamicRva = 0x351D40, kViewStateId = 0x14, kViewClock = 0x1C;
bool dynamicOk = false;
cd::Calibration calib;
volatile LONG seeks = 0, seekFails = 0, seekLines = 0, calibTries = 0, fallReshows = 0, syncDrifts = 0, fallBacks = 0;
// The third argument is the blend `duration` (PDB: SetAnimationDynamic(animId, startFrame, duration,
// outType, inType); 0x013A3460 builds the transition's BlendParams {0, duration, out, in} from it).
// 0 cuts straight to the frame; -1 is the state's own blend, but our banks carry no transitions
// (tools/ds2_bnk.py new_bank), so for our clips that is a cut as well (30.11., user video: every
// switch jumped). The duration is given in the clock's units, measured like startFrame
// (BlendUnits). [Downed] SeekBlend=0 cuts again; BlendSeconds and AimGridBlendSeconds set the times.
bool seekBlend = true;
float blendSeconds = 0.25f, gridBlendSeconds = 0.12f;
__declspec(noinline) bool SetAnimDynamic(uint32_t entity, uint32_t id, float start, float duration) {
    __try {
        return reinterpret_cast<bool(__thiscall*)(void*, uint32_t, float, float, int, int)>(base + kSetAnimDynamicRva)(reinterpret_cast<void*>(static_cast<uintptr_t>(entity)),
                                                                                                                        id, start, duration, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
__declspec(noinline) bool SetSpeed(uint32_t entity, float speed);
// `seconds` of blend in the clock's units; -1 (the state's own) while they are not known or off.
float BlendUnits(float seconds) {
    if (!seekBlend) return 0.0f;
    switch (calib.unit) {
        case cd::TimeUnit::Frames30: return seconds * 30.0f;
        case cd::TimeUnit::Frames60: return seconds * 60.0f;
        case cd::TimeUnit::Seconds: return seconds;
        default: return -1.0f;
    }
}
volatile LONG blendedPlays = 0;
// SetAnimation, then SetAnimationDynamic in the same frame: that changes the transition just made
// to start at 0 with our blend, which the bank cannot give (no transitions in our banks).
bool PlayBlended(uint32_t entity, uint32_t id, float seconds) {
    if (!emotes::Play(entity, id)) return false;
    const float d = BlendUnits(seconds);
    if (dynamicOk && d > 0.0f && SetAnimDynamic(entity, id, 0.0f, d)) InterlockedIncrement(&blendedPlays);
    return true;
}
__declspec(noinline) bool SetSpeed(uint32_t entity, float speed) {
    __try {
        reinterpret_cast<void(__thiscall*)(void*, float)>(base + scenepartner::kSetAnimSpeedRva)(reinterpret_cast<void*>(static_cast<uintptr_t>(entity)), speed);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// The running clip id and clock of the anim view.
bool ReadClock(uint32_t entity, uint32_t& id, float& value) {
    uint32_t view = 0;
    return entity && Read(entity + scenepartner::kView, &view, 4) && view && Read(view + kViewStateId, &id, 4) && Read(view + kViewClock, &value, 4) &&
           std::isfinite(value);
}

// --- counters ---
volatile LONG lines = 0, faults = 0, tickFaults = 0, knockdownsStripped = 0, knockdownAfterUp = 0;
volatile LONG lethalLines = 0, corpseHits = 0, decidedDeaths = 0, otherKills = 0;
volatile LONG lethalHits = 0, decisions[static_cast<int>(cd::Why::Count)]{}, downs = 0, revives = 0, bleedouts = 0, instantUps = 0, watchdogs = 0;
volatile LONG gateRefused = 0, gateInvuln = 0, hitsWhileDown = 0, pastGate = 0, clampedHits = 0, bypassDeaths = 0, bleedoutDeathsSeen = 0, setHealthFails = 0;
volatile LONG plays = 0, playFails = 0, stillOnly = 0, fallbackPlays = 0, mismatchFrames = 0, replays = 0, loopRestarts = 0;
volatile LONG claimsSent = 0, claimsTaken = 0, claimsRefused = 0, cancels = 0, holdTimeouts = 0, movedAway = 0;
volatile LONG sentStates = 0, sentAsks = 0, received = 0, relayed = 0, stale = 0, rejected = 0, ignoredOff = 0;
volatile LONG ghostReplicated = 0, ghostMissing = 0, ghostPuppets = 0, ghostRefused = 0;
volatile LONG botOrders = 0, botArrivals = 0, botAborts = 0, botPathFails = 0, botWaitsUnderFire = 0;
volatile LONG noPairedSet = 0, noPairedRestored = 0, scriptedRefused = 0, ds1StandUps = 0, audioStarts = 0;
volatile LONG bypassLines = 0, hitLines = 0, mismatchLines = 0;
// 600 ran out after 14 minutes of survival (30.11.): the downs and revives after it were not logged.
void Line(const char* format, ...) {
    const LONG n = InterlockedIncrement(&lines);
    if (n == 5001) gate::Event("downed: line budget of 5000 used up; only the summaries follow");
    if (n > 5000) return;
    char buffer[440];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    gate::Event("downed: %s", buffer);
}

// --- bodies ---
uint8_t LocalKey() { return static_cast<uint8_t>(machineIndex & 0xFF); }
bool IsBotKey(uint8_t key) { return key >= 0xF0 && key < 0xF0 + kMaxBots; }
uint8_t BotKey(unsigned i) { return static_cast<uint8_t>(0xF0 + i); }
bool OwnedKey(uint8_t key) { return key == LocalKey() || (IsBotKey(key) && IsHost()); }
struct Body {
    bool used = false, owned = false, entered = false, inputHeld = false, noPaired = false, bleedingOut = false, dying = false, audioOn = false, ragdollBit = false;
    uint8_t key = kNobody;
    uint32_t entity = 0, vtable = 0, component = 0;
    // the body's facing when it went down: the mouse look must not turn a lying body
    float lockMatrix[16]{};
    bool lockOk = false;
    // the facing at the down: a native aim may turn the body only within AimTurnDeg of it
    float downMatrix[16]{};
    float aimYawDeg = 0.0f;
    LONGLONG aimYawQpc = 0;
    State state = State::Up;
    DWORD since = 0, downAt = 0, invulnUntil = 0, sentAt = 0, poolLogAt = 0, helperAt = 0, lastSeen = 0;
    uint32_t sim = 0;
    cd::Pool pool;
    cd::Hold hold;
    cd::Downs downs;
    float maxHealth = 0.0f, before = 0.0f, amount = 0.0f;
    uint32_t playing = 0, seq = 0, lastSeq = 0, mismatch = 0, replayed = 0, refusedLines = 0;
    int role = -1;
    // clip time: game ms of our clip shown (times its speed), the synced get-up, the fall back
    uint32_t clipSim = 0, seekId = 0;
    float clipMs = 0.0f, speed = 1.0f, seekStart = 0.0f, seekFraction = 0.0f;
    bool synced = false, fallingBack = false, seekCheck = false;
    DWORD seekAt = 0, driftAt = 0, upAt = 0;
    char why[64] = "";
    // the last lethal-hit decision that let the body die natively, for the death message's log
    DWORD dieAt = 0;
    cd::Why dieWhy = cd::Why::NotLethal;
    // a remote body as its owner sent it
    uint8_t wireDowns = 0, wireMax = 0, wireReviver = kNobody, wireProgress = 0;
    uint16_t wireBleed = 0;
    // the ghost of a remote body
    uint32_t ghost = 0, ghostSaved = 0, ghostView = 0, ghostBody = 0;
    uint8_t ghostBoneMods = 0;
    bool ghostGuarded = false, ghostChecked = false, ghostPuppet = false, ghostAnimControl = false;
    DWORD ghostCheckAt = 0;
};
Body bodies[kMaxBodies]{};
// Shooting while downed ([Downed] Shooting, runtime_coop_downed_gun.inc).
namespace gun {
bool KeepPose(Body& b, DWORD now);
bool FacingFree(const Body& b);
bool Aiming(const Body& b);
void Hold(Body& b, bool on);
bool HoldFallEnd(Body& b, DWORD now);
void End(Body& b, const char* why);
void Lost(Body& b, const char* why);
void Tick(DWORD now);
void Install(FILE* log, const std::string& ini);
void WriteDiagnostics(FILE* log);
}
Body* Find(uint8_t key) {
    for (Body& b : bodies)
        if (b.used && b.key == key) return &b;
    return nullptr;
}
Body* Get(uint8_t key) {
    if (Body* b = Find(key)) return b;
    for (Body& b : bodies)
        if (!b.used) {
            b = Body{};
            b.used = true;
            b.key = key;
            b.owned = OwnedKey(key);
            return &b;
        }
    return nullptr;
}
Body* ForEntity(uint32_t entity) {
    if (!entity) return nullptr;
    for (Body& b : bodies)
        if (b.used && b.owned && b.entity == entity) return &b;
    return nullptr;
}
bool Owns(uint32_t entity) {
    if (!installed || !entity) return false;
    for (const Body& b : bodies)
        if (b.used && (cd::Held(b.state) || b.dying) && (b.entity == entity || b.ghost == entity)) return true;
    return false;
}
const char* KeyName(uint8_t key, char* out, size_t size) {
    if (key == kNobody) std::snprintf(out, size, "nobody");
    else if (IsBotKey(key)) std::snprintf(out, size, "bot %u (%s)", key - 0xF0u + 1u, bot::units[key - 0xF0].name);
    else if (key == LocalKey()) std::snprintf(out, size, "you (machine %u)", key);
    else std::snprintf(out, size, "partner on machine %u", key);
    return out;
}
// The body a key names on this machine: the own Isaac, a bot here (host) or a ghost.
uint32_t EntityOf(uint8_t key) {
    if (key == LocalKey()) return inLevel ? LocalCampaignPlayer() : 0;
    if (IsBotKey(key) && IsHost()) return bot::units[key - 0xF0].entity;
    const uint32_t g = GhostForMachine(key);
    return g && IsGhostPlayer(g) ? g : 0;
}

// --- reading the game ---
float Health(uint32_t entity, float* max = nullptr) {
    const uint32_t c = entity ? hits::FindHealthComponent(entity) : 0;
    float cur = 0.0f, m = 0.0f;
    if (!c || !Read(c + hits::kHealthCurrent, &cur, 4)) return -1.0f;
    if (max && Read(c + hits::kHealthMax, &m, 4)) *max = m;
    return cur;
}
bool Pos(uint32_t entity, float* out) { return emotes::PosOf(entity, out); }
bool Forward(uint32_t entity, float* out) {
    return entity && Read(entity + kForward, out, 12) && std::isfinite(out[0]) && std::isfinite(out[2]);
}
float Flat(const float* a, const float* b) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[2] - b[2]) * (a[2] - b[2])); }
cd::Mode ModeNow() {
    if (mpnative::InVersus()) return cd::Mode::Versus;
    if (mpmap::InVisit()) return cd::Mode::Survival;
    if (arena::RunningNow()) return cd::Mode::Arena;
    return cd::Mode::Campaign;
}
const char* ModeName(cd::Mode m) { return m == cd::Mode::Versus ? "versus" : m == cd::Mode::Survival ? "survival" : m == cd::Mode::Arena ? "arena" : "campaign"; }
bool SceneNow() { return scenekind::local != scenekind::kNone || cutscene::SequenceRunningNow(); }
bool BotUp(unsigned i) {
    const bot::Unit& u = bot::units[i];
    if (!u.entity || u.state != bot::State::Active || botDown[i] || Health(u.entity) <= 0.0f) return false;
    const Body* b = Find(BotKey(i));
    return !b || !cd::Held(b->state);
}
// Somebody who could come and revive this body.
bool HelperFor(const Body& b, char* who, size_t size) {
    const uint8_t self = b.key;
    // the local human, for a bot or a partner's ghost
    if (self != LocalKey() && inLevel) {
        const uint32_t isaac = LocalCampaignPlayer();
        const Body* me = Find(LocalKey());
        if (isaac && Health(isaac) > 0.0f && (!me || !cd::Held(me->state)) && necro::LocalRole() == 0) { std::snprintf(who, size, "you"); return true; }
    }
    // partners
    for (const auto& peer : peerTable.peers) {
        if (!peer.used || peer.machine > 0xEF || peer.machine == self || peer.machine == LocalKey()) continue;
        const uint32_t g = GhostForMachine(peer.machine);
        if (!g || !IsGhostPlayer(g) || Health(g) <= 0.0f) continue;
        const Body* other = Find(static_cast<uint8_t>(peer.machine));
        if (other && cd::Held(other->state)) continue;
        std::snprintf(who, size, "partner on machine %u", peer.machine);
        return true;
    }
    // bots (they live on the host; a client's view of them comes from the host's ghosts)
    const bool humanBody = !IsBotKey(self);
    if ((humanBody && !botReviveHumans) || (!humanBody && !botReviveBots)) return false;
    if (humanBody && !network && !cfg.soloWithBots) return false;
    for (unsigned i = 0; i < kMaxBots; ++i) {
        if (BotKey(i) == self) continue;
        if (IsHost()) {
            if (!BotUp(i)) continue;
        } else {
            const uint32_t g = GhostForMachine(BotKey(i));
            const Body* other = Find(BotKey(i));
            if (!g || !IsGhostPlayer(g) || Health(g) <= 0.0f || (other && cd::Held(other->state))) continue;
        }
        std::snprintf(who, size, "bot %u", i + 1);
        return true;
    }
    return false;
}

// A reviver in a necromorph's grab (paired attack), shaking off a swarm or being dragged: the
// revive ends at once so the grab plays; nullptr when free.
volatile LONG reviversGrabbed = 0;
const char* GrabbedNow(uint32_t entity) {
    emotes::Body body;
    if (!entity || !emotes::ReadBody(entity, body)) return nullptr;
    if (std::strcmp(body.lowerName, "pairedAnim") == 0) return "grabbed by a necromorph";
    if (std::strcmp(body.lowerName, "swarmShakeOff") == 0) return "shaking off a swarm";
    if (std::strcmp(body.lowerName, "dragged") == 0) return "dragged away";
    return nullptr;
}

// --- clip variants ---
// [Downed] FallVariants / GetUpVariants / ReviverVariants: "state:frames, ..." (frames at 30 fps).
// One is picked at random per down (fall) and per revive (get-up, reviver), among the resident
// ones, and becomes the role's clip. The L4D2 survivors each bring their own moves.
struct Variant { char name[64] = ""; uint32_t id = 0; float seconds = 0.0f; };
constexpr int kMaxVariants = 8;
Variant variants[kRoles][kMaxVariants];
int variantCount[kRoles]{};
uint32_t variantSeed = 0x9E3779B9u;
volatile LONG variantPicks = 0;
const char* const kVariantKeys[kRoles] = {"FallVariants", nullptr, "ReviverVariants", "GetUpVariants", nullptr};
const char* const kVariantDefaults[kRoles] = {
    "coop_down_fall_back:61, coop_down_fall_back_v2:76, coop_down_fall_back_v3:76", nullptr,
    "coop_revive_reviver_loop:151, coop_revive_reviver_v2_loop:200, coop_revive_reviver_v3_loop:226, coop_revive_reviver_v4_loop:151, coop_revive_reviver_v5_loop:254",
    "coop_revive_victim_getup:177, coop_revive_victim_getup_v2:222, coop_revive_victim_getup_v5:179, coop_revive_victim_getup_v6:191, coop_revive_victim_getup_v7:175",
    nullptr};
void ReadVariants(const std::string& ini, int role) {
    variantCount[role] = 0;
    if (!kVariantKeys[role]) return;
    char text[1024]{};
    GetPrivateProfileStringA("Downed", kVariantKeys[role], kVariantDefaults[role], text, sizeof(text), ini.c_str());
    char* save = nullptr;
    for (char* tok = strtok_s(text, ",", &save); tok && variantCount[role] < kMaxVariants; tok = strtok_s(nullptr, ",", &save)) {
        while (*tok == ' ' || *tok == '\t') ++tok;
        char* colon = std::strchr(tok, ':');
        int frames = 0;
        if (colon) { *colon = 0; frames = std::atoi(colon + 1); }
        size_t len = std::strlen(tok);
        while (len && (tok[len - 1] == ' ' || tok[len - 1] == '\t')) tok[--len] = 0;
        if (!len || len >= sizeof(Variant::name) || frames <= 0) continue;
        Variant& v = variants[role][variantCount[role]++];
        std::snprintf(v.name, sizeof(v.name), "%s", tok);
        v.id = coop_emotes::Sdbm(v.name);
        v.seconds = static_cast<float>(frames) / 30.0f;
    }
}
// The variant each body picked, per role. Until 30.11. a pick wrote the shared clip table, so a
// bot starting a revive (or anybody going down) changed every other body's clip: a lying body,
// a get-up or another reviver no longer saw "its" clip running and started it again (user: the
// animations restart when a bot begins reviving someone else).
struct Choice { uint32_t entity = 0; int8_t variant[kRoles]; DWORD at = 0; };
Choice choices[16]{};
Choice* ChoiceOf(uint32_t entity, bool make) {
    Choice* oldest = &choices[0];
    for (Choice& c : choices) {
        if (c.entity == entity && entity) return &c;
        if (c.at < oldest->at) oldest = &c;
    }
    if (!make || !entity) return nullptr;
    *oldest = Choice{};
    oldest->entity = entity;
    for (int8_t& v : oldest->variant) v = -1;
    return oldest;
}
// The clip of `role` for this body: the INI's state with the variant it picked.
Clip ClipFor(uint32_t entity, int role) {
    Clip c = clips[role];
    const Choice* ch = ChoiceOf(entity, false);
    const int v = ch ? ch->variant[role] : -1;
    if (v >= 0 && v < variantCount[role]) {
        std::snprintf(c.name, sizeof(c.name), "%s", variants[role][v].name);
        c.id = variants[role][v].id;
        c.seconds = variants[role][v].seconds;
    }
    return c;
}
void PickVariant(uint32_t entity, int role) {
    const int n = variantCount[role];
    if (n <= 1 || !entity) return;
    int usable[kMaxVariants], m = 0;
    for (int i = 0; i < n; ++i)
        if (scenepartner::ValidState(entity, variants[role][i].id)) usable[m++] = i;
    if (!m) return;
    variantSeed = variantSeed * 1664525u + 1013904223u + GetTickCount();
    const int pick = usable[(variantSeed >> 8) % static_cast<uint32_t>(m)];
    const Variant& v = variants[role][pick];
    if (Choice* ch = ChoiceOf(entity, true)) { ch->variant[role] = static_cast<int8_t>(pick); ch->at = GetTickCount(); }
    InterlockedIncrement(&variantPicks);
    Line("%08X: %s picks %s (%.2f s) of %d resident variant(s)", entity, kRoleKeys[role], v.name, v.seconds, m);
}

// --- clips ---
const Clip& ClipOf(int role) { return clips[role]; }
// The id to play for a role on this body: the custom state, else the retail fallback, else 0.
uint32_t PickClip(uint32_t entity, int role, bool& fallbackUsed) {
    fallbackUsed = false;
    const Clip c = ClipFor(entity, role);
    if (c.id && scenepartner::ValidState(entity, c.id)) return c.id;
    if (c.fallbackId && scenepartner::ValidState(entity, c.fallbackId)) { fallbackUsed = true; return c.fallbackId; }
    return 0;
}
const char* NameOfId(uint32_t id) {
    for (const Clip& c : clips) {
        if (c.id && c.id == id) return c.name;
        if (c.fallbackId && c.fallbackId == id) return c.fallback;
    }
    return "?";
}
volatile LONG missingLogged[kRoles]{};
bool PlayRole(Body& b, int role, DWORD now) {
    bool fallback = false;
    const uint32_t id = PickClip(b.entity, role, fallback);
    b.role = role;
    if (!id) {
        b.playing = 0;
        InterlockedIncrement(&stillOnly);
        if (InterlockedExchange(&missingLogged[role], 1) == 0)
            Line("state %s (%s) is not resident on %08X%s: the body is held still without a clip", kRoleKeys[role], ClipFor(b.entity, role).name, b.entity,
                 clips[role].fallbackId ? " and neither is the fallback" : "");
        emotes::Guard(b.entity, 0xFFFFFFFEu);   // the idle stays held back even without a clip
        return false;
    }
    if (fallback && InterlockedExchange(&missingLogged[role], 1) == 0)
        Line("state %s (%s) is not resident; the retail fallback %s plays instead", kRoleKeys[role], ClipFor(b.entity, role).name, clips[role].fallback);
    if (fallback) InterlockedIncrement(&fallbackPlays);
    emotes::Guard(b.entity, id);   // before the call: the idle must not take the first frame
    if (!PlayBlended(b.entity, id, blendSeconds)) {
        InterlockedIncrement(&playFails);
        Line("Player::SetAnimation(%s) refused or faulted on %08X (vtable slot %08X)", NameOfId(id), b.entity, scenepartner::Slot(b.entity, scenepartner::kSetAnimationSlot));
        b.playing = 0;
        return false;
    }
    InterlockedIncrement(&plays);
    b.playing = id;
    b.mismatch = 0;
    b.clipMs = 0.0f;
    b.clipSim = turret::SimMs();
    b.speed = 1.0f;   // PlayState sets 1
    b.synced = false;
    (void)now;
    return true;
}
float ClipMs(uint32_t entity, int role) { return ClipFor(entity, role).seconds * 1000.0f; }
// Our custom clip of `role` from `fraction` of its length at `speed`. False when the units are
// not known yet, the clip is not resident (a retail fallback has no known length) or a call fails.
bool SeekRole(Body& b, int role, float fraction, float speed, const char* why) {
    const Clip c = ClipFor(b.entity, role);
    if (!dynamicOk || calib.unit == cd::TimeUnit::Unknown || !c.id || !(c.seconds > 0.0f) || !scenepartner::ValidState(b.entity, c.id)) return false;
    emotes::Guard(b.entity, c.id);
    const bool played = emotes::Play(b.entity, c.id);
    const float start = cd::StartValue(calib.unit, fraction, c.seconds);
    const bool moved = played && SetAnimDynamic(b.entity, c.id, start, BlendUnits(blendSeconds));
    if (moved && speed != 1.0f) SetSpeed(b.entity, speed);
    InterlockedIncrement(moved ? &seeks : &seekFails);
    const bool logIt = InterlockedIncrement(&seekLines) <= 40;
    if (logIt)
        Line("seek %s on %08X to %.2f (%s): start %.3f in %s, speed %.2f: %s", c.name, b.entity, fraction, why, start, cd::TimeUnitName(calib.unit), speed,
             moved ? "ok" : played ? "SetAnimationDynamic FAILED (plays from 0)" : "Player::SetAnimation FAILED");
    if (!played) return false;
    b.playing = c.id;
    b.role = role;
    b.mismatch = 0;
    b.speed = moved ? speed : 1.0f;
    b.clipMs = moved ? fraction * ClipMs(b.entity, role) : 0.0f;
    b.clipSim = turret::SimMs();
    b.seekCheck = logIt;
    b.seekId = c.id;
    b.seekStart = start;
    b.seekFraction = fraction;
    b.seekAt = GetTickCount();
    return moved;
}
// One frame after a seek: what the clock says now.
void CheckSeek(Body& b, DWORD now) {
    if (!b.seekCheck || now == b.seekAt) return;
    b.seekCheck = false;
    uint32_t id = 0;
    float value = 0.0f;
    const bool ok = ReadClock(b.entity, id, value);
    const int role = b.role >= 0 ? b.role : kIdle;
    Line("seek read back on %08X: view state %08X (%s), clock %.3f = %.2f of the clip (wanted %.2f from %.3f, %lu ms later)", b.entity, id,
         ok && id == b.seekId ? "ours" : "NOT ours", value, cd::FractionOf(calib.unit, value, ClipFor(b.entity, role).seconds), b.seekFraction, b.seekStart,
         static_cast<unsigned long>(now - b.seekAt));
}
// Measures the clock's units while one of our clips of known length runs at speed 1.
void Calibrate(Body& b, uint32_t sim) {
    if (calib.unit != cd::TimeUnit::Unknown || !dynamicOk || b.role < 0 || !b.playing || b.playing != ClipFor(b.entity, b.role).id || b.speed != 1.0f) return;
    uint32_t id = 0;
    float value = 0.0f;
    if (!ReadClock(b.entity, id, value) || id != b.playing) return;
    const uint32_t triesBefore = calib.tries;
    const bool settled = calib.Feed(id, value, sim, ClipFor(b.entity, b.role).seconds);
    if (calib.tries == triesBefore) return;
    InterlockedIncrement(&calibTries);
    if (settled || calib.tries <= 5)
        Line("clock calibration on %s (%.2f s): view +0x1C runs %.3f per second -> %s%s", ClipFor(b.entity, b.role).name, ClipFor(b.entity, b.role).seconds, calib.rate, cd::TimeUnitName(calib.unit),
             settled ? "; seeking on" : " (tried again)");
}
// Clip time of our running clip: counts while it shows, at its speed.
void AdvanceClip(Body& b, uint32_t sim, bool shows) {
    int32_t d = static_cast<int32_t>(sim - b.clipSim);
    b.clipSim = sim;
    if (d < 0) d = 0;
    if (d > static_cast<int32_t>(cd::kMaxStepMs)) d = static_cast<int32_t>(cd::kMaxStepMs);
    if (shows) b.clipMs += static_cast<float>(d) * b.speed;
}
// A revive stopped: the victim sinks back from where the get-up was (the fall clip from 1 - p).
void FallBack(Body& b, DWORD now) {
    if (!b.synced) return;
    b.synced = false;
    float p = cd::Progress01(b.hold.progressMs, cfg.ReviveMs());
    uint32_t id = 0;
    float value = 0.0f;
    if (ReadClock(b.entity, id, value) && id == ClipFor(b.entity, kGetUp).id) p = cd::FractionOf(calib.unit, value, ClipFor(b.entity, kGetUp).seconds);
    InterlockedIncrement(&fallBacks);
    if (SeekRole(b, kFall, cd::FallBackStart(p), 1.0f, "fall back from the get-up")) { b.fallingBack = true; return; }
    PlayRole(b, kIdle, now);
}
// Per frame: the clip still plays; a replaced state is played again, a finished loop restarted.
void KeepClip(Body& b) {
    if (!b.playing || b.role < 0) return;
    if (!emotes::guards.Find(b.entity)) emotes::Guard(b.entity, b.playing);
    const uint32_t now = scenepartner::CurrentState(b.entity);
    if (now != b.playing) {
        InterlockedIncrement(&mismatchFrames);
        ++b.mismatch;
        const coop_emotes::GuardSet::Slot* g = emotes::guards.Find(b.entity);
        if (InterlockedIncrement(&mismatchLines) <= 20)
            Line("%08X shows state %08X instead of %s (%s); played again%s%08X from %08X", b.entity, now, NameOfId(b.playing), cd::StateName(b.state),
                 g && g->foreign ? ", last foreign SetAnimation " : ", no foreign SetAnimation seen ", g ? g->foreignId : 0, g ? g->foreignFrom : 0);
        if (emotes::Play(b.entity, b.playing)) { InterlockedIncrement(&replays); ++b.replayed; }
        return;
    }
    if (kRoleLoops[b.role] && scenepartner::AnimDone(b.entity) && emotes::Play(b.entity, b.playing)) InterlockedIncrement(&loopRestarts);
}

// --- holding the body ---
void SetNoPaired(Body& b, bool on) {
    if (IsBotKey(b.key)) return;   // bots carry the flag for good
    uint32_t flags = 0;
    if (!Read(b.entity + bot::kPlayerFlags, &flags, 4)) return;
    if (on) {
        b.noPaired = !(flags & bot::kFlagNoPaired);
        if (b.noPaired && WriteBytes(b.entity + bot::kPlayerFlags, &(flags |= bot::kFlagNoPaired), 4)) InterlockedIncrement(&noPairedSet);
    } else if (b.noPaired) {
        flags &= ~bot::kFlagNoPaired;
        if (WriteBytes(b.entity + bot::kPlayerFlags, &flags, 4)) InterlockedIncrement(&noPairedRestored);
        b.noPaired = false;
    }
}
// PlayerDeathSM::PlayDeathAnim (0x00896F10) picks pc_ragdoll_death when Player +0x3DC bit 9 is set
// (0x00896FBF). The game sets it itself at 0x00EC9001 and then reports the change through
// [player+0x5C]->vtable+0x2C(0x200); nothing in the game clears it, so we do after the death.
constexpr uint32_t kFlagRagdollDeath = 1u << 9, kFlagsNotifyAt = 0x5C, kFlagsNotifySlot = 0x2C, kFlagsNotifyMask = 0x200;
bool bleedoutRagdoll = true;
volatile LONG ragdollSet = 0, ragdollCleared = 0;
void NotifyFlags(uint32_t entity) {
    uint32_t vt = 0, fn = 0;
    const uint32_t obj = entity + kFlagsNotifyAt;
    if (!Read(obj, &vt, 4) || !vt || !Read(vt + kFlagsNotifySlot, &fn, 4) || !fn) return;
    __try {
        reinterpret_cast<void(__thiscall*)(void*, uint32_t)>(fn)(reinterpret_cast<void*>(static_cast<uintptr_t>(obj)), kFlagsNotifyMask);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedIncrement(&faults);
    }
}
void SetRagdollDeath(Body& b, bool on) {
    uint32_t flags = 0;
    if (!b.entity || !Read(b.entity + bot::kPlayerFlags, &flags, 4)) return;
    if (on) {
        if (flags & kFlagRagdollDeath) return;   // already set by the game: not ours to clear
        flags |= kFlagRagdollDeath;
        if (!WriteBytes(b.entity + bot::kPlayerFlags, &flags, 4)) return;
        b.ragdollBit = true;
        InterlockedIncrement(&ragdollSet);
    } else {
        if (!b.ragdollBit) return;
        flags &= ~kFlagRagdollDeath;
        if (!WriteBytes(b.entity + bot::kPlayerFlags, &flags, 4)) return;
        b.ragdollBit = false;
        InterlockedIncrement(&ragdollCleared);
    }
    NotifyFlags(b.entity);
    Line("%08X: ragdoll death flag (+0x3DC bit 9) %s", b.entity, on ? "set before the bleed-out death" : "cleared, the body is alive again");
}
void HoldInput(Body& b, bool on) {
    if (b.key != LocalKey()) return;
    if (on == b.inputHeld) return;
    b.inputHeld = on;
    focusrate::PanelHolds(kVictimBit, on);
}
uint64_t AudioKey(const Body& b) { return emote_audio::KeyFor(0xD0D0D0D0u, b.key); }
void StartAudio(Body& b) {
    if (!audio || b.key != LocalKey() || b.audioOn) return;
    if (!emote_audio::ready) {
        static bool told = false;
        if (!told) { told = true; Line("audio: the emote audio engine is not running ([Emotes] Enabled=1 and Audio=1 start it); downed in silence"); }
        return;
    }
    b.audioOn = true;
    InterlockedIncrement(&audioStarts);
    emote_audio::Start(AudioKey(b), coop_emote_audio::kLocal, b.entity, ClipFor(b.entity, kIdle).id, ClipFor(b.entity, kIdle).name, true, false, 0, 0, true, "downed");
}
void StopAudio(Body& b, const char* why) {
    if (!b.audioOn) return;
    b.audioOn = false;
    emote_audio::Stop(AudioKey(b), why, false);
}

// --- the wire ---
uint32_t seqOut = 0;
void SendState(Body& b, DWORD now) {
    b.sentAt = now ? now : 1;
    if (!network || !peerTable.Count() || !peerReadiness.token) return;
    cd::StatePacket p{};
    p.magic = cd::kStateMagic;
    p.version = cd::kVersion;
    p.body = b.key;
    p.state = static_cast<uint8_t>(b.state);
    p.downs = static_cast<uint8_t>(b.downs.used);
    p.token = peerReadiness.token;
    p.bleed = b.pool.Wire();
    p.reviver = b.hold.reviver;
    p.progress = b.hold.Wire(cfg.ReviveMs());
    p.seq = ++seqOut;
    p.maxDowns = static_cast<uint8_t>(cfg.maxDowns);
    if (SendToPeers(&p, sizeof(p)) > 0) InterlockedIncrement(&sentStates);
}
void SendAsk(uint8_t kind, uint8_t target, uint8_t reviver, uint32_t entity) {
    if (!network || !peerTable.Count() || !peerReadiness.token) return;
    cd::RevivePacket p{};
    p.magic = cd::kReviveMagic;
    p.version = cd::kVersion;
    p.kind = kind;
    p.target = target;
    p.reviver = reviver;
    p.token = peerReadiness.token;
    p.seq = ++seqOut;
    float f[3]{0.0f, 0.0f, 1.0f};
    Pos(entity, p.pos);
    Forward(entity, f);
    p.yaw = std::atan2(f[0], f[2]);
    if (SendToPeers(&p, sizeof(p)) > 0) InterlockedIncrement(&sentAsks);
}

// --- state changes (owner) ---
void ToState(Body& b, State s, DWORD now, const char* why) {
    if (b.state == s) return;
    char who[48];
    Line("%s %08X: %s -> %s (%s) after %lu ms; pool %.0f%%, downs %d/%d", KeyName(b.key, who, sizeof(who)), b.entity, cd::StateName(b.state), cd::StateName(s), why,
         static_cast<unsigned long>(now - b.since), b.pool.Left01() * 100.0f, b.downs.used, cfg.maxDowns);
    b.state = s;
    b.since = now ? now : 1;
    std::snprintf(b.why, sizeof(b.why), "%s", why);
    SendState(b, now);
}
void ToDownedFromRevive(Body& b, DWORD now, const char* why) {
    ToState(b, State::Downed, now, why);
    FallBack(b, now);
}
void Release(Body& b, const char* why) {
    gun::End(b, why);
    gun::Hold(b, false);
    char note[160] = "";
    emotes::Unguard(b.entity, note, sizeof(note));
    HoldInput(b, false);
    SetNoPaired(b, false);
    StopAudio(b, why);
    b.hold.Drop();
    if (b.speed != 1.0f) SetSpeed(b.entity, 1.0f);
    b.speed = 1.0f;
    b.synced = b.fallingBack = b.seekCheck = false;
    b.playing = 0;
    b.role = -1;
    b.entered = false;
    char who[48];
    Line("%s %08X released (%s): clip replays %lu, mismatch frames %lu; %s", KeyName(b.key, who, sizeof(who)), b.entity, why, static_cast<unsigned long>(b.replayed),
         static_cast<unsigned long>(b.mismatch), note);
}
// The body is gone or replaced: its memory is not touched any more.
void Forget(Body& b, const char* why) {
    gun::Lost(b, why);
    emotes::guards.Remove(b.entity);
    if (b.inputHeld) focusrate::PanelHolds(kVictimBit, false);
    b.inputHeld = false;
    StopAudio(b, why);
    Line("%08X forgotten while %s (%s)", b.entity, cd::StateName(b.state), why);
}
// SetHealth through the component's own slot: raising sends nothing, zero starts the death.
__declspec(noinline) bool SetHealth(uint32_t entity, float value, uint32_t* slotOut) {
    const uint32_t c = entity ? hits::FindHealthComponent(entity) : 0;
    uint32_t vt = 0, fn = 0;
    if (!c || !Read(c, &vt, 4) || !Read(vt + kSetHealthSlot, &fn, 4) || !fn) return false;
    if (slotOut) *slotOut = fn;
    __try {
        reinterpret_cast<void(__thiscall*)(void*, float)>(fn)(reinterpret_cast<void*>(static_cast<uintptr_t>(c)), value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedIncrement(&faults);
        return false;
    }
}
// Bots get up with their own share (01.12., user: full health; at 30 % the next scratch downed them again).
int botReviveHealthPercent = 100;
void StandUp(Body& b, DWORD now, const char* why, bool counted) {
    if (counted && b.owned) scoreboard::OnRevive(b.hold.reviver);   // the reviver's revive, before Release lets go of him
    float max = 0.0f;
    Health(b.entity, &max);
    const int percent = IsBotKey(b.key) ? botReviveHealthPercent : cfg.reviveHealthPercent;
    const float hp = max > 0.0f ? std::max(cd::kDownedHp, max * static_cast<float>(percent) / 100.0f) : 0.0f;
    uint32_t slot = 0;
    const bool set = hp > 0.0f && SetHealth(b.entity, hp, &slot);
    Release(b, why);
    b.pool.Stop();
    b.invulnUntil = now + invulnMs;
    b.upAt = now ? now : 1;
    b.bleedingOut = false;
    ToState(b, State::Up, now, why);
    if (counted) InterlockedIncrement(&revives);
    Line("%08X stands with %.0f of %.0f health (%s, SetHealth slot %08X%s), invulnerable %lu ms, downs used %d of %d", b.entity, Health(b.entity), max,
         set ? "set" : "NOT set", slot, slot == base + kSetHealthRva ? " = HealthComponent::SetHealth" : "", static_cast<unsigned long>(invulnMs), b.downs.used, cfg.maxDowns);
}
// A scene, a restart or the watchdog: up at once, no clip.
void InstantUp(Body& b, DWORD now, const char* why) {
    if (!cd::Held(b.state) && !b.dying) return;
    InterlockedIncrement(&instantUps);
    StandUp(b, now, why, false);
}
// The real death at the end of the pool.
void Die(Body& b, DWORD now) {
    // the DS1 level crashes natively after a death (dumps 28.11.): stand up at the safe spot instead
    if (ds1level::inOurLevel && ds1NoDeath) {
        InterlockedIncrement(&ds1StandUps);
        bool placed = false;
        if (b.key == LocalKey() && mpmap::haveSafe && mpmap::fallPlayer == b.entity) placed = scenepartner::SetMatrix(b.entity, mpmap::safeMatrix);
        Line("DS1 level: %08X bled out and stands up %s instead of dying (Ds1LevelNoDeath=1)", b.entity, placed ? "at the fall guard's safe spot" : "where it lies");
        StandUp(b, now, "bled out in the DS1 level", false);
        return;
    }
    if (IsBotKey(b.key) && !bot::MortalNow()) {
        Line("bot %u bled out but bots cannot die now (%s): it stands up", b.key - 0xF0u + 1u, bot::MortalWhy());
        StandUp(b, now, "bled out, bots immortal now", false);
        return;
    }
    Release(b, "bled out");
    b.pool.Stop();
    b.bleedingOut = true;
    ToState(b, State::Dead, now, "bled out");
    InterlockedIncrement(&bleedouts);
    uint32_t slot = 0, flags = 0;
    const uint32_t c = hits::FindHealthComponent(b.entity);
    if (c) Read(c + kHealthFlags, &flags, 4);
    if (bleedoutRagdoll) SetRagdollDeath(b, true);
    const bool called = SetHealth(b.entity, 0.0f, &slot);
    const float left = Health(b.entity);
    if (!called || left > 0.0f) InterlockedIncrement(&setHealthFails);
    Line("%08X: real death by SetHealth(0) (slot %08X%s, component flags +0xC4 %02X): %s, health now %.1f; the next hit is let through", b.entity, slot,
         slot == base + kSetHealthRva ? " = HealthComponent::SetHealth" : " OTHER", flags & 0xFF, called ? "called" : "FAILED", left);
}

// --- entering (game thread, after the hook raised it) ---
void EndEmotes(uint32_t entity, DWORD now) {
    if (emotes::local.entity == entity) emotes::EndLocal(emotes::End::Cancelled, now);
    for (unsigned i = 0; i < kMaxBots; ++i)
        if (emotes::botRuns[i].entity == entity) emotes::EndBot(i, emotes::End::Cancelled, "downed");
}
// The game turns an idle Isaac toward the camera heading; a lying body keeps the facing it went
// down with (rotation rows put back, the position stays where the game has it).
bool lockFacing = true;
volatile LONG facingRestores = 0;
void HoldFacing(Body& b) {
    if (!lockFacing || !b.lockOk) return;
    float m[16];
    if (!Read(b.entity + scenepartner::kMatrix, m, sizeof(m))) return;
    // the first and third rotation rows compared (a turn about the vertical moves both): about 0.5 degrees is let through
    const float d0 = m[0] * b.lockMatrix[0] + m[1] * b.lockMatrix[1] + m[2] * b.lockMatrix[2];
    const float d2 = m[8] * b.lockMatrix[8] + m[9] * b.lockMatrix[9] + m[10] * b.lockMatrix[10];
    const float dot = std::min(d0, d2);
    if (dot > 0.99996f) return;
    std::memcpy(m, b.lockMatrix, 12 * sizeof(float));
    if (scenepartner::SetMatrix(b.entity, m) && InterlockedIncrement(&facingRestores) <= 3)
        Line("%08X: facing held while lying (the game turned it %.1f deg)", b.entity, std::acos(std::max(-1.0f, std::min(1.0f, dot))) * 57.29578f);
}
// The reviver turns to the lying body's chest, smoothly (ReviverTurnRate deg/s): its clips face
// straight ahead, and the body otherwise kept the camera heading it had when the hold began
// (30.11., user: some 20 degrees off). The chest is taken from the lying pose (coop_down_idle_loop:
// pelvis at the origin, neck 0.2 m right and 0.21 m behind in model units of ~1.9 m per unit).
float reviverTurnRateDeg = 270.0f;
struct Turn { uint32_t entity = 0; float yaw = 0.0f; bool set = false; LONGLONG qpc = 0; };
Turn reviverTurn;
volatile LONG reviverTurns = 0;
bool ChestOf(uint32_t body, float* out) {
    float m[16];
    if (!Read(body + scenepartner::kMatrix, m, sizeof(m)) || !Pos(body, out)) return false;
    const float right = 0.19f, ahead = -0.20f;
    out[0] += m[0] * right + m[8] * ahead;
    out[2] += m[2] * right + m[10] * ahead;
    return true;
}
// Turns `entity` toward `target` by at most the rate; the rows are rebuilt about the vertical.
void TurnToward(Turn& t, uint32_t entity, const float* target) {
    float m[16], at[3];
    if (!entity || !Read(entity + scenepartner::kMatrix, m, sizeof(m)) || !Pos(entity, at)) return;
    const float dx = target[0] - at[0], dz = target[2] - at[2];
    if (dx * dx + dz * dz < 0.01f) return;
    const float want = std::atan2(dx, dz) * 57.29578f;
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    if (!t.set || t.entity != entity) { t = Turn{entity, std::atan2(m[8], m[10]) * 57.29578f, true, q.QuadPart}; }
    const float dt = f.QuadPart ? std::min(0.1f, static_cast<float>(q.QuadPart - t.qpc) / static_cast<float>(f.QuadPart)) : 0.0f;
    t.qpc = q.QuadPart;
    float delta = want - t.yaw;
    while (delta > 180.0f) delta -= 360.0f;
    while (delta < -180.0f) delta += 360.0f;
    const float step = reviverTurnRateDeg * dt;
    t.yaw += std::max(-step, std::min(step, delta));
    // the rotation rows turned about the vertical by what is left to the wanted yaw (keeps handedness)
    const float now = std::atan2(m[8], m[10]) * 57.29578f;
    float turn = t.yaw - now;
    while (turn > 180.0f) turn -= 360.0f;
    while (turn < -180.0f) turn += 360.0f;
    if (std::fabs(turn) < 0.2f) return;
    const float a = turn / 57.29578f, c = std::cos(a), s = std::sin(a);
    for (int r = 0; r < 3; ++r) {
        const float x = m[r * 4], z = m[r * 4 + 2];
        m[r * 4] = x * c + z * s;
        m[r * 4 + 2] = -x * s + z * c;
    }
    scenepartner::SetMatrix(entity, m);
}
void ReviverFaces(uint32_t reviver, uint32_t lying) {
    float chest[3];
    if (!reviver || !lying || !ChestOf(lying, chest)) return;
    if (!reviverTurn.set || reviverTurn.entity != reviver) InterlockedIncrement(&reviverTurns);
    TurnToward(reviverTurn, reviver, chest);
}
// The local reviver and its target, for RenderFacing.
uint32_t renderReviver = 0, renderLying = 0;
// From camtools' Render::Poll, after the game's update and before the frame is drawn. The game's
// idle and aim states turn the local Isaac toward the camera in their update; the lying body and
// the reviver are held again here, so the drawn body keeps its facing (30.11., user: the whole
// lying body turned with the aim). The game thread only.
volatile LONG renderHolds = 0;
void RenderFacing() {
    if (!installed || (hits::gameThreadId && GetCurrentThreadId() != hits::gameThreadId)) return;
    Body* b = Find(LocalKey());
    if (b && b->owned && lockFacing && (b->state == State::Falling || cd::Lying(b->state)) && !gun::FacingFree(*b)) {
        HoldFacing(*b);
        InterlockedIncrement(&renderHolds);
    }
    if (renderReviver && renderReviver == LocalCampaignPlayer()) ReviverFaces(renderReviver, renderLying);
}
// A native aim turns the body toward the camera; like an incapacitated L4D2 survivor it turns
// slowly (AimTurnRate deg/s) and at most AimTurnDeg away from the facing it went down with.
float aimTurnDeg = 60.0f, aimTurnRateDeg = 120.0f;
volatile LONG aimTurnClamps = 0;
float WrapDeg(float a) {
    while (a > 180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
}
void HoldFacingAim(Body& b) {
    if (!b.lockOk) return;
    float m[16];
    if (!Read(b.entity + scenepartner::kMatrix, m, sizeof(m))) return;
    // forward is the third rotation row; yaw about the vertical (y up)
    const float downYaw = std::atan2(b.downMatrix[8], b.downMatrix[10]) * 57.29578f;
    const float game = std::atan2(m[8], m[10]) * 57.29578f;
    float want = WrapDeg(game - downYaw);
    if (std::fabs(want) > aimTurnDeg) { want = want > 0.0f ? aimTurnDeg : -aimTurnDeg; InterlockedIncrement(&aimTurnClamps); }
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    const float dt = b.aimYawQpc && f.QuadPart ? std::min(0.1f, static_cast<float>(q.QuadPart - b.aimYawQpc) / static_cast<float>(f.QuadPart)) : 0.0f;
    b.aimYawQpc = q.QuadPart;
    const float step = aimTurnRateDeg * dt;
    const float delta = want - b.aimYawDeg;
    b.aimYawDeg += std::max(-step, std::min(step, delta));
    const float a = b.aimYawDeg / 57.29578f, c = std::cos(a), s = std::sin(a);
    // rotate the down facing's rotation rows about the vertical by the offset
    for (int r = 0; r < 3; ++r) {
        const float x = b.downMatrix[r * 4], y = b.downMatrix[r * 4 + 1], z = b.downMatrix[r * 4 + 2];
        m[r * 4] = x * c + z * s;
        m[r * 4 + 1] = y;
        m[r * 4 + 2] = -x * s + z * c;
    }
    scenepartner::SetMatrix(b.entity, m);
    std::memcpy(b.lockMatrix, m, 12 * sizeof(float));
}
// Camtools' render seam lowers the gameplay camera for the local body while it lies, and lifts it
// with the get-up progress. Smoothed in both directions.
float cameraDropM = 0.6f, cameraMinHeightM = 0.7f, cameraDropNow = 0.0f;
LONGLONG cameraDropQpc = 0;
volatile LONG cameraDropFrames = 0;
// cameraY: the gameplay camera's height this frame; the lowered camera stays cameraMinHeightM above
// the body's feet so it never sinks into the floor. While a native aim is up the camera goes down to
// aimCameraHeightM above the feet, beside the lying body.
float aimCameraHeightM = 0.45f;
float CameraDrop(float cameraY) {
    float target = 0.0f;
    if (installed && cameraDropM > 0.0f)
        if (const Body* b = Find(LocalKey())) {
            float feetY[3];
            if (b->state == State::Downed && aimCameraHeightM > 0.0f && gun::Aiming(*b) && Pos(b->entity, feetY)) {
                target = std::max(0.0f, cameraY - (feetY[1] + aimCameraHeightM));
                goto smooth;
            }
            if (b->state == State::Falling || b->state == State::Downed) target = cameraDropM;
            else if (b->state == State::Reviving) target = cameraDropM * (1.0f - cd::Progress01(b->hold.progressMs, cfg.ReviveMs()));
            float feet[3];
            if (target > 0.0f && Pos(b->entity, feet)) target = std::max(0.0f, std::min(target, cameraY - (feet[1] + cameraMinHeightM)));
        }
smooth:
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    const float dt = cameraDropQpc && f.QuadPart ? std::min(0.1f, static_cast<float>(t.QuadPart - cameraDropQpc) / static_cast<float>(f.QuadPart)) : 0.0f;
    cameraDropQpc = t.QuadPart;
    const float k = 1.0f - std::exp(-dt * 6.0f);
    cameraDropNow += (target - cameraDropNow) * k;
    if (cameraDropNow < 0.002f && target == 0.0f) cameraDropNow = 0.0f;
    return cameraDropNow;
}
void Enter(Body& b, DWORD now) {
    b.entered = true;
    EndEmotes(b.entity, now);
    HoldInput(b, true);
    gun::Hold(b, true);   // no melee, no turning on the spot from the first frame
    SetNoPaired(b, true);
    b.sim = turret::SimMs();
    b.pool.Start(cfg.BleedMs(), b.sim);
    b.hold.Restart(b.sim);
    b.downAt = now ? now : 1;
    b.poolLogAt = now;
    b.helperAt = now;
    b.bleedingOut = false;
    b.refusedLines = 0;
    b.lockOk = Read(b.entity + scenepartner::kMatrix, b.lockMatrix, sizeof(b.lockMatrix));
    std::memcpy(b.downMatrix, b.lockMatrix, sizeof(b.downMatrix));
    b.aimYawDeg = 0.0f;
    b.aimYawQpc = 0;
    InterlockedIncrement(&downs);
    if (b.owned) scoreboard::OnDown(b.key);
    float pos[3]{};
    Pos(b.entity, pos);
    char who[48];
    Line("%s %08X goes down at (%.2f %.2f %.2f): input %s, NO_PAIRED %s, pool %lu ms, downs used %d of %d%s", KeyName(b.key, who, sizeof(who)), b.entity, pos[0], pos[1],
         pos[2], b.key == LocalKey() ? "held" : "not ours", IsBotKey(b.key) ? "kept (bot)" : b.noPaired ? "set" : "was set already",
         static_cast<unsigned long>(cfg.BleedMs()), b.downs.used, cfg.maxDowns, b.downs.LastChance(cfg.maxDowns) ? " (last chance: the next lethal hit kills)" : "");
    PickVariant(b.entity, kFall);
    if (!PlayRole(b, kFall, now)) {
        ToState(b, State::Downed, now, "no fall clip");
        PlayRole(b, kIdle, now);
        StartAudio(b);
    }
    SendState(b, now);
}

// --- the decision (hook side) ---
Body* OwnedBodyFor(uint32_t owner) {
    if (!owner || !inLevel) return nullptr;
    uint8_t key = kNobody;
    if (owner == LocalCampaignPlayer() && !IsBotEntity(owner)) key = LocalKey();
    else if (cfg.bots && IsBotEntity(owner) && (!network || IsHost())) {
        for (unsigned i = 0; i < kMaxBots; ++i)
            if (bot::units[i].entity == owner) key = BotKey(i);
    }
    if (key == kNobody) return nullptr;
    Body* b = Get(key);
    if (!b) return nullptr;
    b->owned = true;
    if (b->entity != owner) {   // a new body: a new life
        if (cd::Held(b->state) || b->dying) Forget(*b, "its body changed");
        b->entity = owner;
        b->dying = b->bleedingOut = b->inputHeld = b->noPaired = b->entered = false;
        b->playing = 0;
        b->hold.Drop();
        b->vtable = emotes::Vtable(owner);
        b->state = State::Up;
        b->downs.Reset();
        b->pool.Stop();
        b->invulnUntil = 0;
    }
    return b;
}
cd::Decision DecideFor(Body& b, float before, float amount, bool lethal, char* helper, size_t helperSize) {
    cd::Situation s;
    s.lethal = lethal;
    s.bot = IsBotKey(b.key);
    s.state = b.state;
    s.mode = ModeNow();
    s.necro = necro::LocalRole() != 0 && b.key == LocalKey();
    emotes::Body body;
    const bool read = emotes::ReadBody(b.entity, body);
    const char* block = read ? emotes::BodyBlock(body) : "no player state machine";
    s.scene = (b.key == LocalKey() && SceneNow()) || (block && (std::strcmp(block, "scripted mode") == 0 || std::strcmp(block, "a scripted sequence") == 0));
    s.zeroG = block && std::strcmp(block, "zero-G") == 0;
    s.busy = block && !s.scene && !s.zeroG;
    s.downsUsed = b.downs.used;
    s.helper = HelperFor(b, helper, helperSize);
    if (ds1level::inOurLevel && ds1NoDeath) {   // nobody may really die there: down even alone, even past MaxDowns
        s.helper = true;
        s.downsUsed = 0;
    }
    (void)before;
    (void)amount;
    return cd::Decide(cfg, s);
}
void LogLethal(const Body& b, float before, float amount, float max, const void* damage, const cd::Decision& d, const char* helper, const char* where) {
    InterlockedIncrement(&decisions[static_cast<int>(d.why)]);
    if (InterlockedIncrement(&lethalLines) > 60) return;
    uint32_t attacker = 0;
    Read(reinterpret_cast<uintptr_t>(damage) + 0x80, &attacker, 4);
    char who[48], stack[160] = "";
    laserdiag::StackCallers(_AddressOfReturnAddress(), stack, sizeof(stack));
    Line("lethal hit on %s %08X (%s): health %.1f - %.1f of %.0f, attacker ref %08X, mode %s%s; decision %s (%s), downs used %d, helper %s | stack %s",
         KeyName(b.key, who, sizeof(who)), b.entity, where, before, amount, max, attacker, ModeName(ModeNow()), ds1level::inOurLevel ? ", DS1 level" : "",
         d.kind == cd::Kind::Down ? "DOWN" : d.kind == cd::Kind::Die ? "die" : "ignore", cd::WhyName(d.why), b.downs.used, helper[0] ? helper : "none", stack);
}
void GoDown(Body& b, float before, float amount, float max, DWORD now) {
    b.downs.Note();
    b.before = before;
    b.amount = amount;
    b.maxHealth = max;
    b.entered = false;
    b.state = State::Falling;   // the hook's frame: further hits are held at once, Tick plays the clip
    b.since = now ? now : 1;
    std::snprintf(b.why, sizeof(b.why), "lethal hit");
}

// The last HandleDamage on a Player (tracked or not), for the bypass line: did the killing hit come
// through HandleDamage at all, and was the body ours then?
struct LastHit { uint32_t owner = 0; float before = 0.0f, amount = 0.0f; DWORD at = 0; bool tracked = false; };
LastHit lastPlayerHit;
bool OnHealthApply(void* component, uint32_t owner, const void* damage) {
    if (!installed) return false;
    const DWORD now = GetTickCount();
    Body* b = OwnedBodyFor(owner);
    if (emotes::Vtable(owner) == base + placement::kPlayerPrimaryVtableRva) {
        lastPlayerHit.owner = owner;
        lastPlayerHit.at = now ? now : 1;
        lastPlayerHit.tracked = b != nullptr;
        Read(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(component)) + hits::kHealthCurrent, &lastPlayerHit.before, 4);
        Read(reinterpret_cast<uintptr_t>(damage) + kDamageAmount, &lastPlayerHit.amount, 4);
    }
    if (!b || (b->state == State::Dead && !b->dying)) return false;
    const uint32_t c = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(component));
    const uintptr_t amountAt = reinterpret_cast<uintptr_t>(damage) + kDamageAmount;
    float before = 0.0f, max = 0.0f, amount = 0.0f;
    if (!Read(c + hits::kHealthCurrent, &before, 4) || !Read(c + hits::kHealthMax, &max, 4) || !Read(amountAt, &amount, 4)) return false;
    float cut = 0.0f;
    // A body already at zero is dying natively (another path killed it, 29.11.: a hit on that body
    // was then decided as a down while the death ran on, OUT OF LIVES under the DOWN bar).
    if (!(before > 0.0f)) {
        if (InterlockedIncrement(&corpseHits) <= 10) Line("hit of %.1f on %08X at %.1f health: already dying, not ours", amount, owner, before);
        if (b->state == State::Up) b->state = State::Dead;
        return false;
    }
    if (b->state == State::Up) {
        if (!cd::Lethal(before, amount)) return false;
        InterlockedIncrement(&lethalHits);
        // a lethal blast (an exploder's sack, a canister: DamageData +0x54 bits 0x8008) tears the
        // body apart natively; it never becomes a down
        uint32_t blast = 0;
        if (explosionsKill && Read(reinterpret_cast<uintptr_t>(damage) + kDamageType, &blast, 4) && (blast & kExplosionBits)) {
            InterlockedIncrement(&explosionDeaths);
            Line("lethal blast on %08X (%.1f of %.1f health, bits %08X): dies natively, no down (ExplosionsKill=1)", owner, amount, before, blast & kExplosionBits);
            return false;
        }
        char helper[48] = "";
        const cd::Decision d = DecideFor(*b, before, amount, true, helper, sizeof(helper));
        LogLethal(*b, before, amount, max, damage, d, helper, "HealthComponent::HandleDamage");
        if (d.kind == cd::Kind::Die) { b->dieAt = now ? now : 1; b->dieWhy = d.why; }
        if (d.kind != cd::Kind::Down) return false;
        cut = cd::ClampedAmount(before, amount);
        GoDown(*b, before, amount, max, now);
    } else {
        // held and still hit here: the damage gate missed it (a blast, a ghost's damage)
        InterlockedIncrement(&pastGate);
        if (cd::Lying(b->state)) {
            const uint32_t ms = b->pool.Hit(amount, max, cfg.hitBleedFactor, turret::SimMs(), cfg.hitGraceMs, cfg.hitGapMs, cfg.maxHitShare);
            InterlockedIncrement(&hitsWhileDown);
            if (InterlockedIncrement(&hitLines) <= 40) Line("hit of %.1f past the damage gate on downed %08X drains %lu ms of the pool", amount, owner, static_cast<unsigned long>(ms));
        }
    }
    InterlockedIncrement(&clampedHits);
    // HandleDamage stores this DamageData as the component's last one (0x00F74E64), and the pain
    // machine picks its reaction from that copy's +0x54 bits: 0x8008 the explosion knockdown
    // (PlayerPainSM::ShouldPlayExplosionReaction 0x00880B40), 0x20 the knockback (PlayHitReact
    // 0x00897F96). A clamped hit must start neither: the knockdown ran on under our clips and
    // played again after the revive (29.11.: pistol_s_pain_explosion_forward_land[_alt]).
    const uintptr_t typeAt = reinterpret_cast<uintptr_t>(damage) + kDamageType;
    uint32_t type = 0;
    const bool typeRead = Read(typeAt, &type, 4);
    const uint32_t stripped = typeRead ? type & ~kKnockdownBits : 0;
    if (typeRead && stripped != type) {
        WriteBytes(typeAt, &stripped, 4);
        InterlockedIncrement(&knockdownsStripped);
        if (InterlockedIncrement(&hitLines) <= 40)
            Line("clamped hit on %08X carried reaction bits %08X (explosion 0x8008, knockback 0x20): taken out for this hit", owner, type & kKnockdownBits);
    }
    WriteBytes(amountAt, &cut, 4);
    bot::healthApplyHook.thiscall<void>(component, damage);
    WriteBytes(amountAt, &amount, 4);
    if (typeRead && stripped != type) WriteBytes(typeAt, &type, 4);
    float after = 0.0f;
    if (Read(c + hits::kHealthCurrent, &after, 4) && !(after >= cd::kDownedHp) && before >= cd::kDownedHp) {
        const float keep = cd::kDownedHp;
        WriteBytes(c + hits::kHealthCurrent, &keep, 4);
    }
    return true;
}
// Player::ShouldProcessDamage: -1 not ours, 0 refuse.
int GateDamage(uint32_t entity, const void* damage) {
    if (!installed) return -1;
    Body* b = ForEntity(entity);
    if (!b) return -1;
    const DWORD now = GetTickCount();
    if (b->state == State::Up) {
        if (b->invulnUntil && static_cast<LONG>(b->invulnUntil - now) > 0) { InterlockedIncrement(&gateInvuln); return 0; }
        return -1;
    }
    if (b->state == State::Dead && !b->dying) return -1;
    float amount = 0.0f;
    Read(reinterpret_cast<uintptr_t>(damage) + kDamageAmount, &amount, 4);
    InterlockedIncrement(&gateRefused);
    const bool fallingSafe = b->state == State::Falling && now - b->since < fallInvulnMs;
    if (b->state == State::GettingUp || b->dying || fallingSafe) { InterlockedIncrement(&gateInvuln); return 0; }
    float max = b->maxHealth;
    if (!(max > 0.0f)) Health(entity, &max);
    const uint32_t ms = b->pool.Hit(amount, max, cfg.hitBleedFactor, turret::SimMs(), cfg.hitGraceMs, cfg.hitGapMs, cfg.maxHitShare);
    InterlockedIncrement(&hitsWhileDown);
    if (InterlockedIncrement(&hitLines) <= 40)
        Line("hit of %.1f on %s %08X refused at the damage gate; drains %lu ms, pool %.0f%% left", amount, cd::StateName(b->state), entity, static_cast<unsigned long>(ms),
             b->pool.Left01() * 100.0f);
    return 0;
}
// bot::TakesDamage: a hit past the bots' 25 % floor while they cannot die.
volatile LONG botDownsRefilled = 0;
bool BotFloorHit(uint32_t entity, float amount, float current, float max) {
    if (!installed || !cfg.bots) return false;
    Body* b = OwnedBodyFor(entity);
    if (!b || b->state != State::Up) return false;
    InterlockedIncrement(&lethalHits);
    char helper[48] = "";
    cd::Decision d = DecideFor(*b, current, amount, true, helper, sizeof(helper));
    // A bot that may not die now would stay stuck at its floor and take no more damage once its
    // downs are used up: it gets its downs back and goes down again instead.
    if (d.kind != cd::Kind::Down && d.why == cd::Why::NoDownsLeft && !bot::MortalNow()) {
        b->downs.Reset();
        InterlockedIncrement(&botDownsRefilled);
        d = DecideFor(*b, current, amount, true, helper, sizeof(helper));
    }
    static const unsigned char kNoDamage[0x100]{};
    LogLethal(*b, current, amount, max, kNoDamage, d, helper, "the bot's 25% floor");
    if (d.kind != cd::Kind::Down) return false;
    GoDown(*b, current, amount, max, GetTickCount());
    return true;
}
bool ScriptedDeath(uint32_t sequence) {
    uint32_t attributes = 0, flags = 0;
    return sequence && Read(sequence + kSequenceAttributes, &attributes, 4) && attributes && Read(attributes + kSequenceSettings, &flags, 4) && (flags & kScriptedDeathFlag);
}
bool OnStartSequence(uint32_t player, uint32_t sequence) {
    if (!installed) return false;
    Body* b = ForEntity(player);
    const bool death = ScriptedDeath(sequence);
    const DWORD now = GetTickCount();
    if (b && (cd::Held(b->state) || b->dying)) {
        if (death) {
            Release(*b, "a scripted death starts on the downed body");
            b->pool.Stop();
            ToState(*b, State::Dead, now, "scripted death");
            return false;
        }
        InstantUp(*b, now, "a scripted sequence starts");
        return false;
    }
    if (!death || !refuseScriptedDeaths) return false;
    b = OwnedBodyFor(player);
    if (!b || b->state != State::Up) return false;
    float max = 0.0f;
    const float cur = Health(player, &max);
    char helper[48] = "";
    const cd::Decision d = DecideFor(*b, cur, cur, true, helper, sizeof(helper));
    Line("scripted death on %08X: %s (%s, RefuseScriptedDeaths=1)", player, d.kind == cd::Kind::Down ? "refused, goes down instead" : "runs", cd::WhyName(d.why));
    if (d.kind != cd::Kind::Down) return false;
    InterlockedIncrement(&scriptedRefused);
    GoDown(*b, cur, cur, max, now);
    return true;
}
void NoteDeathMessage(uint32_t owner, uint32_t message) {
    if (!installed || message != 0x18) return;
    Body* b = ForEntity(owner);
    if (b && b->bleedingOut) {
        InterlockedIncrement(&bleedoutDeathsSeen);
        Line("PlayerDeathSM announces the bleed-out death of %08X (the SetHealth way works)", owner);
        return;
    }
    if (owner != LocalCampaignPlayer() && !(cfg.bots && IsBotEntity(owner))) return;
    const DWORD now = GetTickCount();
    const State was = b ? b->state : State::Up;
    // a real death: the downed state is over for this body, whatever it was
    if (b) {
        if (cd::Held(b->state) || b->dying) Release(*b, "a real death started");
        b->dying = false;
        b->pool.Stop();
        b->state = State::Dead;
        b->since = now ? now : 1;
        SendState(*b, now);
    }
    if (b && b->dieAt && now - b->dieAt < 8000) {
        InterlockedIncrement(&decidedDeaths);
        Line("%08X dies natively as decided %lu ms ago (%s)", owner, static_cast<unsigned long>(now - b->dieAt), cd::WhyName(b->dieWhy));
        b->dieAt = 0;
        return;
    }
    InterlockedIncrement(&bypassDeaths);
    if (InterlockedIncrement(&bypassLines) > 20) return;
    char stack[200] = "";
    laserdiag::StackCallers(_AddressOfReturnAddress(), stack, sizeof(stack));
    emotes::Body body;
    const bool read = emotes::ReadBody(owner, body);
    const LastHit h = lastPlayerHit;
    char last[160] = "no HandleDamage on a Player seen";
    if (h.at)
        std::snprintf(last, sizeof(last), "last HandleDamage on a Player %lu ms ago: %08X%s, %.1f - %.1f%s", static_cast<unsigned long>(now - h.at), h.owner,
                      h.owner == owner ? "" : " (ANOTHER body)", h.before, h.amount, h.tracked ? "" : ", not tracked by us then");
    if (!h.at || h.owner != owner || now - h.at > 1000) InterlockedIncrement(&otherKills);
    Line("downed bypass: %08X dies without passing the floor (state %s, health %.1f, lower body %s, master %u; %s) | stack %s", owner, cd::StateName(was), Health(owner),
         read && body.lowerName[0] ? body.lowerName : "-", read ? body.master : 0xFFFFFFFFu, last, stack);
}


// --- revive requests on the owner ---
uint32_t AskTimeoutMs() { return std::max<DWORD>(500, netclock::Window(300)); }
void OwnerAsk(Body& b, uint8_t kind, uint8_t reviver, float distance, DWORD now) {
    char who[48], target[48];
    if (kind == cd::kAskCancel) {
        if (b.hold.reviver != reviver) return;
        b.hold.Drop();
        InterlockedIncrement(&cancels);
        Line("%s stops reviving %s (cancel), progress %lu ms kept to decay", KeyName(reviver, who, sizeof(who)), KeyName(b.key, target, sizeof(target)),
             static_cast<unsigned long>(b.hold.progressMs));
        if (b.state == State::Reviving) ToDownedFromRevive(b, now, "the reviver let go");
        return;
    }
    if (!cd::Lying(b.state)) return;
    const cd::Claim c = b.hold.Ask(reviver, distance, now, AskTimeoutMs());
    if (c == cd::Claim::Refreshed) return;
    InterlockedIncrement(c == cd::Claim::Refused ? &claimsRefused : &claimsTaken);
    if (c == cd::Claim::Refused && ++b.refusedLines > 3) return;
    Line("revive claim by %s on %s (%.2f m): %s", KeyName(reviver, who, sizeof(who)), KeyName(b.key, target, sizeof(target)), distance, cd::ClaimName(c));
    if (c != cd::Claim::Refused) {
        char why[64];
        std::snprintf(why, sizeof(why), "revived by %s", who);
        if (b.state == State::Downed) {
            // a fresh revive picks new moves; a resumed one keeps the get-up it is partway through
            if (b.hold.progressMs == 0) PickVariant(b.entity, kGetUp);   // the reviver picks its own clip when it starts
            ToState(b, State::Reviving, now, why);
        } else {
            SendState(b, now);
        }
    }
}

// After a stand-up: an explosion knockdown that still runs would knock him down a second time.
// The clamped hit should never start one (kKnockdownBits); this only reports it.
uint32_t knockdownIds[16]{};
void InitKnockdownIds() {
    static const char* const kSuffix[] = {"behind_cycle", "behind_death", "behind_land", "behind_launch", "behind_standup", "forward_cycle", "forward_death",
                                          "forward_land", "forward_land_alt", "forward_launch", "forward_standup", "forward_standup_alt"};
    unsigned n = 0;
    for (const char* s : kSuffix) {
        char name[64];
        std::snprintf(name, sizeof(name), "pistol_s_pain_explosion_%s", s);
        if (n < std::size(knockdownIds)) knockdownIds[n++] = coop_emotes::Sdbm(name);
    }
}
void WatchKnockdown(Body& b, DWORD now) {
    if (now - b.upAt > 3000) { b.upAt = 0; return; }
    const uint32_t state = scenepartner::CurrentState(b.entity);
    for (uint32_t id : knockdownIds)
        if (id && id == state) {
            InterlockedIncrement(&knockdownAfterUp);
            Line("%08X: the game's explosion knockdown (%08X) plays %lu ms after the stand-up", b.entity, state, static_cast<unsigned long>(now - b.upAt));
            b.upAt = 0;
            return;
        }
}
// --- the owner's tick per body ---
void StepOwned(Body& b, DWORD now) {
    const uint32_t expected = EntityOf(b.key);
    if (!expected || expected != b.entity || emotes::Vtable(expected) != b.vtable) {
        if (cd::Held(b.state) || b.dying) Forget(b, "body gone");
        b = Body{};
        return;
    }
    if (b.state == State::Up || (b.state == State::Dead && !b.dying)) {
        float max = 0.0f;
        const float h = Health(b.entity, &max);
        if (b.state == State::Up && b.upAt) WatchKnockdown(b, now);
        if (b.state == State::Up && b.downs.HealReset(h, max, cfg.resetDownsAbovePercent)) Line("%08X healed above %d%%: downs reset", b.entity, cfg.resetDownsAbovePercent);
        // dead stays dead until the body changes; one still alive after a while is up again
        if (b.state == State::Dead && h > 0.0f && now - b.since > 3000) {
            Line("%08X still alive %lu ms after %s (health %.1f): up again, the next lethal hit decides anew", b.entity, static_cast<unsigned long>(now - b.since),
                 b.bleedingOut ? "SetHealth(0)" : "its death", h);
            b.bleedingOut = false;
            SetRagdollDeath(b, false);
            b.state = State::Up;
            SendState(b, now);
        }
        return;
    }
    if (b.state != State::Dead && !b.entered) Enter(b, now);
    const uint32_t sim = turret::SimMs();
    const bool scene = b.key == LocalKey() ? SceneNow() : bot::units[b.key - 0xF0].sceneSince != 0;
    if (!b.dying && b.downAt && now - b.downAt > cd::WatchdogMs(cfg)) {
        InterlockedIncrement(&watchdogs);
        InstantUp(b, now, "watchdog: held too long");
        return;
    }
    CheckSeek(b, now);
    Calibrate(b, sim);
    if (b.owned && (b.state == State::Falling || cd::Lying(b.state)) ) {
        if (!gun::FacingFree(b)) { HoldFacing(b); b.aimYawQpc = 0; }
        else HoldFacingAim(b);   // a native aim turns the body, slowly and within limits
    }
    switch (b.state) {
        case State::Falling: {
            b.pool.Advance(sim, false, scene);
            // The lethal hit's own reaction (7248B05B from 015EC9F8, 29.11.) replaces the fall clip
            // a few frames in: it is put back where it was; the fall ends when the clip ran its length.
            const bool shows = b.playing && scenepartner::CurrentState(b.entity) == b.playing;
            AdvanceClip(b, sim, shows);
            if (b.playing && !shows && b.clipMs < ClipMs(b.entity, kFall)) {
                InterlockedIncrement(&fallReshows);
                const float at = ClipMs(b.entity, kFall) > 0.0f ? b.clipMs / ClipMs(b.entity, kFall) : 0.0f;
                const uint32_t foreign = scenepartner::CurrentState(b.entity);
                const bool seeked = SeekRole(b, kFall, at, 1.0f, "fall clip replaced");
                if (!seeked && emotes::Play(b.entity, b.playing)) { b.clipMs = 0.0f; b.clipSim = sim; }
                if (InterlockedIncrement(&mismatchLines) <= 20)
                    Line("%08X: the fall clip was replaced by %08X at %.0f ms; shown again %s", b.entity, foreign, at * ClipMs(b.entity, kFall),
                         seeked ? "where it was" : "from the start (clock units not measured yet)");
            }
            const bool ranOut = b.clipMs >= ClipMs(b.entity, kFall) || (shows && b.clipMs >= ClipMs(b.entity, kFall) * 0.5f && scenepartner::AnimDone(b.entity));
            bool done = !b.playing || ranOut || now - b.since > fallMaxMs;
            if (done && b.playing && gun::HoldFallEnd(b, now)) done = false;   // the hit's PlayerPainSM waits for the clip's end
            if (done) {
                ToState(b, State::Downed, now, b.playing ? "fall clip done" : "no fall clip");
                // fall_back ends flat, idle_loop lies on an elbow: SetAnimation blends (blend flag 1)
                PlayRole(b, kIdle, now);
                Line("%08X: fall -> idle through SetAnimation with blend on (the poses differ: flat vs on an elbow)", b.entity);
                StartAudio(b);
            }
            break;
        }
        case State::Downed:
        case State::Reviving: {
            const uint32_t drained = b.pool.Advance(sim, b.state == State::Reviving && cfg.pauseWhileReviving, scene);
            (void)drained;
            if (b.state == State::Reviving) b.fallingBack = false;
            if (b.fallingBack) {
                const bool shows = scenepartner::CurrentState(b.entity) == b.playing;
                AdvanceClip(b, sim, shows);
                if (!shows && b.clipMs < ClipMs(b.entity, kFall) && !SeekRole(b, kFall, b.clipMs / ClipMs(b.entity, kFall), 1.0f, "fall back replaced")) b.fallingBack = false;
                if (!b.fallingBack || b.clipMs >= ClipMs(b.entity, kFall) || now - b.since > fallMaxMs) {
                    b.fallingBack = false;
                    PlayRole(b, kIdle, now);
                }
            } else if (b.state == State::Reviving && syncGetUp && calib.unit != cd::TimeUnit::Unknown && ClipFor(b.entity, kGetUp).seconds > 0.0f) {
                // L4D style: the get-up runs with the hold, at progress p, ending as the hold completes
                const float p = cd::Progress01(b.hold.progressMs, cfg.ReviveMs());
                const float speed = cd::SyncSpeed(ClipFor(b.entity, kGetUp).seconds, cfg.reviveSeconds);
                const bool shows = b.synced && scenepartner::CurrentState(b.entity) == ClipFor(b.entity, kGetUp).id;
                if (!shows) {
                    b.synced = SeekRole(b, kGetUp, p, speed, b.synced ? "get-up replaced" : "revive starts");
                    if (!b.synced && b.playing != ClipFor(b.entity, kIdle).id) PlayRole(b, kIdle, now);
                } else if (now - b.driftAt >= 250) {
                    b.driftAt = now;
                    uint32_t id = 0;
                    float value = 0.0f;
                    if (ReadClock(b.entity, id, value) && id == ClipFor(b.entity, kGetUp).id && std::fabs(cd::FractionOf(calib.unit, value, ClipFor(b.entity, kGetUp).seconds) - p) > 0.06f) {
                        InterlockedIncrement(&syncDrifts);
                        SeekRole(b, kGetUp, p, speed, "get-up drifted from the hold");
                    }
                }
            } else {
                if (b.synced) FallBack(b, now);
                if (!gun::KeepPose(b, now)) KeepClip(b);
            }
            if (now - b.poolLogAt >= 5000) {
                b.poolLogAt = now;
                Line("%08X %s: pool %.0f%% (%lu ms left, hits %lu took %lu ms), reviver %u progress %lu/%lu ms", b.entity, cd::StateName(b.state), b.pool.Left01() * 100.0f,
                     static_cast<unsigned long>(b.pool.leftMs), static_cast<unsigned long>(b.pool.hits), static_cast<unsigned long>(b.pool.hitMs), b.hold.reviver,
                     static_cast<unsigned long>(b.hold.progressMs), static_cast<unsigned long>(cfg.ReviveMs()));
            }
            if (now - b.helperAt >= 1000) {
                b.helperAt = now;
                char who[48] = "";
                if (!HelperFor(b, who, sizeof(who)) && b.hold.reviver == kNobody && !(ds1level::inOurLevel && ds1NoDeath)) {
                    Line("%08X: nobody left who could revive (everyone else down or gone): bleeds out now", b.entity);
                    b.pool.leftMs = 0;
                }
            }
            // the reviver: timeout, distance
            if (b.hold.reviver != kNobody) {
                if (b.hold.TimedOut(now, AskTimeoutMs())) {
                    InterlockedIncrement(&holdTimeouts);
                    char who[48];
                    Line("revive of %08X by %s: no hold for %lu ms, dropped", b.entity, KeyName(b.hold.reviver, who, sizeof(who)), static_cast<unsigned long>(AskTimeoutMs()));
                    b.hold.Drop();
                    if (b.state == State::Reviving) ToDownedFromRevive(b, now, "reviver timed out");
                } else {
                    const uint32_t r = EntityOf(b.hold.reviver);
                    float rp[3], bp[3];
                    if (r && Pos(r, rp) && Pos(b.entity, bp) && Flat(rp, bp) > cfg.reviveRangeM + 0.8f) {
                        InterlockedIncrement(&movedAway);
                        Line("revive of %08X: the reviver moved away (%.2f m)", b.entity, Flat(rp, bp));
                        b.hold.Drop();
                        if (b.state == State::Reviving) ToDownedFromRevive(b, now, "the reviver moved away");
                    }
                }
            }
            if (b.hold.Advance(sim, cfg.ReviveMs(), cfg.reviveDecayPerSecond)) {
                char who[48], why[64];
                std::snprintf(why, sizeof(why), "revived by %s", KeyName(b.hold.reviver, who, sizeof(who)));
                ToState(b, State::GettingUp, now, why);
                StopAudio(b, "revived");
                b.invulnUntil = 0;
                if (b.synced) {   // the get-up ran with the hold and is at its end: straight on into standing
                    SetSpeed(b.entity, 1.0f);
                    b.speed = 1.0f;
                    break;
                }
                if (!PlayRole(b, kGetUp, now)) StandUp(b, now, "revived (no get-up clip)", true);
                break;
            }
            if (b.pool.Empty()) {
                // the bleed-out clip plays with the input still held; Die() runs once it ends
                StopAudio(b, "bled out");
                b.hold.Drop();
                ToState(b, State::Dead, now, "pool empty");
                b.dying = true;
                PlayRole(b, kBleedout, now);
            }
            break;
        }
        case State::GettingUp: {
            const bool done = !b.playing || (now - b.since > 300 && (scenepartner::AnimDone(b.entity) || scenepartner::CurrentState(b.entity) != b.playing)) ||
                              now - b.since > (b.synced ? 600u : getUpMaxMs);
            if (done) StandUp(b, now, "got up", true);
            break;
        }
        default:
            break;
    }
    if (b.state == State::Dead && b.dying) {
        const bool done = !b.playing || (now - b.since > 200 && (scenepartner::AnimDone(b.entity) || scenepartner::CurrentState(b.entity) != b.playing)) ||
                          now - b.since > bleedoutMaxMs;
        if (done) {
            b.dying = false;
            Die(b, now);
        }
    }
    if (cd::Held(b.state) && now - b.sentAt >= 250) SendState(b, now);
}

// --- remote bodies (another machine owns them) ---
void ReleaseGhost(Body& b, const char* why) {
    if (!b.ghost) return;
    const bool there = IsGhostPlayer(b.ghost) && MachineOf(b.ghost) == b.key;
    if (b.ghostPuppet && there) {
        if (b.ghostView) WriteBytes(b.ghostView + scenepartner::kBoneMods, &b.ghostBoneMods, 1);
        if (b.ghostAnimControl) scenepartner::AnimControl(b.ghost, false);
    }
    if (b.ghostGuarded) emotes::guards.Remove(b.ghost);
    if (b.ghostPuppet) Line("ghost %08X of %u released (%s)", b.ghost, b.key, why);
    b.ghost = 0;
    b.ghostGuarded = b.ghostChecked = b.ghostPuppet = b.ghostAnimControl = false;
}
uint32_t RemoteClip(State s) {
    return s == State::Falling ? clips[kFall].id : cd::Lying(s) ? clips[kIdle].id : s == State::GettingUp ? clips[kGetUp].id : 0;
}
void StepRemote(Body& b, DWORD now) {
    if (cd::Held(b.state) && now - b.lastSeen > 3000) {
        Line("body %u: no state for %lu ms while %s, taken as up", b.key, static_cast<unsigned long>(now - b.lastSeen), cd::StateName(b.state));
        b.state = State::Up;
    }
    const uint32_t ghost = EntityOf(b.key);
    if (!cd::Held(b.state) || !ghost) { ReleaseGhost(b, cd::Held(b.state) ? "ghost gone" : "up again"); return; }
    if (b.ghost != ghost) {
        ReleaseGhost(b, "a new ghost");
        b.ghost = ghost;
        b.ghostCheckAt = now + 300;
    }
    const uint32_t id = RemoteClip(b.state);
    if (!id) return;
    if (!b.ghostGuarded || (emotes::guards.Find(ghost) && emotes::guards.Find(ghost)->id != id)) {
        emotes::Guard(ghost, id);   // the ghost's own idle machine must not take the state back
        b.ghostGuarded = true;
        b.ghostChecked = false;
        b.ghostCheckAt = now + 300;
    }
    if (b.ghostPuppet) {
        if (scenepartner::CurrentState(ghost) != id && scenepartner::ValidState(ghost, id)) emotes::Play(ghost, id);
        return;
    }
    if (b.ghostChecked || static_cast<LONG>(now - b.ghostCheckAt) < 0) return;
    b.ghostChecked = true;
    const uint32_t state = scenepartner::CurrentState(ghost);
    if (state == id) { InterlockedIncrement(&ghostReplicated); Line("ghost %08X of %u shows %s through the engine's own sync", ghost, b.key, NameOfId(id)); return; }
    InterlockedIncrement(&ghostMissing);
    uint32_t view = 0;
    Read(ghost + scenepartner::kView, &view, 4);
    if (!ghostFallback || !emotes::animControlOk || !view || !scenepartner::ValidState(ghost, id)) {
        InterlockedIncrement(&ghostRefused);
        Line("ghost %08X of %u shows %08X, not %s; not played here (%s)", ghost, b.key, state, NameOfId(id),
             !ghostFallback ? "GhostFallback=0" : !emotes::animControlOk ? "anim control code mismatch" : !view ? "no anim view" : "state not resident here");
        return;
    }
    b.ghostView = view;
    b.ghostAnimControl = scenepartner::AnimControl(ghost, true);
    Read(view + scenepartner::kBoneMods, &b.ghostBoneMods, 1);
    const uint8_t off = 0;
    WriteBytes(view + scenepartner::kBoneMods, &off, 1);
    b.ghostPuppet = true;
    const bool played = emotes::Play(ghost, id);
    InterlockedIncrement(&ghostPuppets);
    Line("ghost %08X of %u showed %08X: %s plays here (%s, anim control %d)", ghost, b.key, state, NameOfId(id), played ? "ok" : "FAILED", b.ghostAnimControl ? 1 : 0);
}
void OnState(const cd::StatePacket& p, DWORD now) {
    if (OwnedKey(p.body)) return;   // our own body, echoed
    Body* b = Get(p.body);
    if (!b) return;
    b->owned = false;
    if (b->lastSeen && !cd::Newer(p.seq, b->lastSeq) && now - b->lastSeen < 5000) { InterlockedIncrement(&stale); return; }
    b->lastSeq = p.seq;
    b->lastSeen = now ? now : 1;
    const State s = static_cast<State>(p.state);
    if (s != b->state) {
        char who[48], rev[48];
        Line("%s: %s -> %s (pool %.0f%%, reviver %s, downs %u/%u)", KeyName(p.body, who, sizeof(who)), cd::StateName(b->state), cd::StateName(s), p.bleed * 100.0f / 65535.0f,
             KeyName(p.reviver, rev, sizeof(rev)), p.downs, p.maxDowns);
        b->state = s;
        b->since = now ? now : 1;
    }
    b->wireBleed = p.bleed;
    b->wireReviver = p.reviver;
    b->wireProgress = p.progress;
    b->wireDowns = p.downs;
    b->wireMax = p.maxDowns;
}
void OnAsk(const cd::RevivePacket& p, DWORD now) {
    if (!OwnedKey(p.target)) return;
    Body* b = Find(p.target);
    if (!b || !b->owned || !b->entity) return;
    float bp[3]{};
    Pos(b->entity, bp);
    OwnerAsk(*b, p.kind, p.reviver, Flat(p.pos, bp), now);
}
bool OnBytes(const void* data, int size, unsigned slot, DWORD now) {
    if (size != static_cast<int>(sizeof(cd::StatePacket)) && size != static_cast<int>(sizeof(cd::RevivePacket))) return false;
    uint32_t magic = 0;
    std::memcpy(&magic, data, 4);
    if (size == static_cast<int>(sizeof(cd::StatePacket)) && magic == cd::kStateMagic) {
        cd::StatePacket p{};
        std::memcpy(&p, data, sizeof(p));
        if (!cd::Valid(p) || !KnownPeerToken(p.token) || p.token == peerReadiness.token) { InterlockedIncrement(&rejected); return true; }
        InterlockedIncrement(&received);
        if (IsHost()) { RelayToOthers(data, size, slot); InterlockedIncrement(&relayed); }
        if (!installed) { InterlockedIncrement(&ignoredOff); return true; }
        OnState(p, now);
        return true;
    }
    if (size == static_cast<int>(sizeof(cd::RevivePacket)) && magic == cd::kReviveMagic) {
        cd::RevivePacket p{};
        std::memcpy(&p, data, sizeof(p));
        if (!cd::Valid(p) || !KnownPeerToken(p.token) || p.token == peerReadiness.token) { InterlockedIncrement(&rejected); return true; }
        InterlockedIncrement(&received);
        if (IsHost()) { RelayToOthers(data, size, slot); InterlockedIncrement(&relayed); }
        if (!installed) { InterlockedIncrement(&ignoredOff); return true; }
        OnAsk(p, now);
        return true;
    }
    return false;
}

// --- reviving: the shared part of a human and a bot reviver ---
State StateOf(uint8_t key) { const Body* b = Find(key); return b ? b->state : State::Up; }
uint8_t ReviverOf(uint8_t key) {
    const Body* b = Find(key);
    if (!b) return kNobody;
    return b->owned ? b->hold.reviver : b->wireReviver;
}
float ProgressOf(uint8_t key) {
    const Body* b = Find(key);
    if (!b) return 0.0f;
    return b->owned ? static_cast<float>(b->hold.progressMs) / static_cast<float>(cfg.ReviveMs()) : b->wireProgress / 255.0f;
}
void Ask(uint8_t kind, uint8_t target, uint8_t reviver, uint32_t reviverEntity, DWORD now) {
    if (OwnedKey(target)) {
        Body* b = Find(target);
        if (!b) return;
        float rp[3]{}, bp[3]{};
        Pos(reviverEntity, rp);
        Pos(b->entity, bp);
        OwnerAsk(*b, kind, reviver, Flat(rp, bp), now);
        return;
    }
    if (kind == cd::kAskStart) InterlockedIncrement(&claimsSent);
    SendAsk(kind, target, reviver, reviverEntity);
}
// The best lying body in reach of a reviver standing at `entity`.
uint8_t TargetInReach(uint32_t entity, uint8_t self, float range, float angle, float* distance) {
    float rp[3], fw[3];
    if (!Pos(entity, rp) || !Forward(entity, fw)) return kNobody;
    uint8_t best = kNobody;
    float bestD = 1e9f;
    for (const Body& b : bodies) {
        if (!b.used || b.key == self || !cd::Lying(b.state)) continue;
        const uint32_t e = EntityOf(b.key);
        float bp[3], d = 0.0f;
        if (!e || !Pos(e, bp) || !cd::InReach(rp, fw, bp, range, angle, &d)) continue;
        const uint8_t r = b.owned ? b.hold.reviver : b.wireReviver;
        if (r != kNobody && r != self) continue;
        if (d < bestD) { bestD = d; best = b.key; }
    }
    if (distance) *distance = bestD;
    return best;
}

// --- the local human as reviver ---
struct Reviver {
    uint8_t target = kNobody;
    uint32_t entity = 0, saved = 0;
    bool active = false, playing = false, inputHeld = false;
    DWORD startedAt = 0, askedAt = 0, refusedSince = 0;
};
Reviver me;
bool keyWas = false, padWas = false;
char promptText[96] = "";
uint8_t promptTarget = kNobody;
void StopReviving(const char* why, DWORD now) {
    if (!me.active) return;
    Ask(cd::kAskCancel, me.target, LocalKey(), me.entity, now);
    if (me.playing && me.entity == LocalCampaignPlayer()) {
        uint32_t back = me.saved;
        if (!back || back == 0xFFFFFFFFu || back == ClipFor(me.entity, kReviver).id || !scenepartner::ValidState(me.entity, back)) back = coop_emotes::Sdbm("unarmed_s_baseidle");
        if (scenepartner::ValidState(me.entity, back)) PlayBlended(me.entity, back, blendSeconds);
    }
    emotes::guards.Remove(me.entity);
    renderReviver = renderLying = 0;
    reviverTurn = Turn{};
    if (me.inputHeld) focusrate::PanelHolds(kReviverBit, false);
    char who[48];
    Line("you stop reviving %s: %s after %lu ms (progress %.0f%%)", KeyName(me.target, who, sizeof(who)), why, static_cast<unsigned long>(now - me.startedAt),
         ProgressOf(me.target) * 100.0f);
    me = Reviver{};
}
void TickReviver(DWORD now) {
    const uint32_t isaac = inLevel ? LocalCampaignPlayer() : 0;
    const Body* own = Find(LocalKey());
    const bool focused = necro::GameWindowFocused();
    const emotes::PadRaw pad = emotes::ReadPadRaw(focused);
    const bool keyDown = focused && reviveKey > 0 && (GetAsyncKeyState(reviveKey) & 0x8000);
    const bool padDown = pad.ok && revivePad.buttons && coop_camtools::Held(revivePad, pad.buttons);
    const bool pressed = (keyDown && !keyWas) || (padDown && !padWas);
    const bool held = keyDown || padDown;
    keyWas = keyDown;
    padWas = padDown;
    promptTarget = kNobody;
    const bool able = isaac && Health(isaac) > 0.0f && (!own || !cd::Held(own->state)) && necro::LocalRole() == 0 && !spectate::Active() && !SceneNow() &&
                      !(InterlockedCompareExchange(&focusrate::panelHolds, 0, 0) & ~(kReviverBit | kVictimBit));
    if (me.active) {
        const State s = StateOf(me.target);
        const uint8_t r = ReviverOf(me.target);
        float d = 0.0f;
        const uint32_t e = EntityOf(me.target);
        float rp[3], bp[3];
        const bool close = e && Pos(isaac, rp) && Pos(e, bp) && (d = Flat(rp, bp)) <= cfg.reviveRangeM + 0.8f;
        if (!able || isaac != me.entity) { StopReviving("you can no longer revive", now); return; }
        if (!held) { StopReviving("released", now); return; }
        // like L4D2: damage does not stop a revive, a grab does (the reviver clip must not fight it)
        if (const char* grab = GrabbedNow(isaac)) { InterlockedIncrement(&reviversGrabbed); StopReviving(grab, now); return; }
        if (!close) { InterlockedIncrement(&movedAway); StopReviving("moved away", now); return; }
        if (!cd::Lying(s)) { StopReviving(s == State::GettingUp || s == State::Up ? "done" : "the body is no longer down", now); return; }
        if (r != kNobody && r != LocalKey()) {
            if (!me.refusedSince) me.refusedSince = now ? now : 1;
            if (now - me.refusedSince > 600) { StopReviving("someone else revives", now); return; }
        } else {
            me.refusedSince = 0;
        }
        if (now - me.askedAt >= 150) { me.askedAt = now; Ask(cd::kAskHold, me.target, LocalKey(), isaac, now); }
        if (r == LocalKey() && s == State::Reviving) {
            if (!me.playing) {
                me.saved = scenepartner::CurrentState(isaac);
                PickVariant(isaac, kReviver);
                bool fb = false;
                const uint32_t id = PickClip(isaac, kReviver, fb);
                if (id) {
                    emotes::Guard(isaac, id);
                    me.playing = PlayBlended(isaac, id, blendSeconds);
                } else if (InterlockedExchange(&missingLogged[kReviver], 1) == 0) {
                    Line("reviver state %s is not resident: you revive standing", ClipFor(isaac, kReviver).name);
                }
                if (!id) emotes::Guard(isaac, 0xFFFFFFFEu);
                me.playing = me.playing || !id;
            } else if (ClipFor(isaac, kReviver).id && scenepartner::CurrentState(isaac) != ClipFor(isaac, kReviver).id && scenepartner::ValidState(isaac, ClipFor(isaac, kReviver).id)) {
                emotes::Play(isaac, ClipFor(isaac, kReviver).id);
            } else if (ClipFor(isaac, kReviver).id && scenepartner::AnimDone(isaac)) {
                emotes::Play(isaac, ClipFor(isaac, kReviver).id);
            }
        }
        if (r == LocalKey() && s == State::Reviving && me.playing) {
            ReviverFaces(isaac, e);   // here and again before the frame is drawn (RenderFacing)
            renderReviver = isaac;
            renderLying = e;
        }
        std::snprintf(promptText, sizeof(promptText), "REVIVING");
        promptTarget = me.target;
        return;
    }
    if (!able) return;
    float d = 0.0f;
    const uint8_t t = TargetInReach(isaac, LocalKey(), cfg.reviveRangeM, cfg.reviveAngleDeg, &d);
    if (t == kNobody) return;
    promptTarget = t;
    // a key cap on the keyboard, the button's glyph on a pad (whichever was used last)
    char k[24];
    const uint16_t pb = revivePad.buttons;
    const char glyph = pb & coop_camtools::kA ? coop_shop::kGlyphA : pb & coop_camtools::kB ? coop_shop::kGlyphB : pb & coop_camtools::kX ? coop_shop::kGlyphX
                     : pb & coop_camtools::kY ? coop_shop::kGlyphY : pb & coop_camtools::kLb ? coop_shop::kGlyphLb : pb & coop_camtools::kRb ? coop_shop::kGlyphRb : 0;
    if (panelinput::HintStyle() && glyph) std::snprintf(promptText, sizeof(promptText), "HOLD %c TO REVIVE", glyph);
    else if (panelinput::HintStyle()) std::snprintf(promptText, sizeof(promptText), "HOLD %s TO REVIVE", revivePadText);
    else std::snprintf(promptText, sizeof(promptText), "HOLD %sTO REVIVE", coop_shop::KeyCap(reviveKey, k));
    if (!pressed) return;
    me = Reviver{};
    me.active = true;
    me.target = t;
    me.entity = isaac;
    me.startedAt = me.askedAt = now ? now : 1;
    focusrate::PanelHolds(kReviverBit, true);
    me.inputHeld = true;
    char who[48];
    Line("you start reviving %s (%.2f m, %s)", KeyName(t, who, sizeof(who)), d, OwnedKey(t) ? "owned here" : "asking its owner");
    Ask(cd::kAskStart, t, LocalKey(), isaac, now);
}

// --- bots as revivers (host) ---
struct BotRev {
    uint8_t target = kNobody;
    bool playing = false, asked = false;
    uint32_t entity = 0, saved = 0;
    DWORD startedAt = 0, askedAt = 0, pickAt = 0, enemyAt = 0, closerAt = 0;
    float health = 0.0f, bestDist = 1e9f;
    bool enemyNear = false;
    DWORD waitSince = 0;   // first tick of the current wait for the enemies to go
    bool braved = false;   // waited long enough: no more waits for this revive
};
BotRev botRev[kMaxBots]{};
Turn botTurns[kMaxBots]{};
void StopBot(unsigned i, const char* why, DWORD now) {
    BotRev& r = botRev[i];
    if (r.target == kNobody) return;
    if (r.asked) Ask(cd::kAskCancel, r.target, BotKey(i), r.entity, now);
    if (r.playing && r.entity == bot::units[i].entity) {
        uint32_t back = r.saved;
        if (!back || back == 0xFFFFFFFFu || back == ClipFor(r.entity, kReviver).id || !scenepartner::ValidState(r.entity, back)) back = coop_emotes::Sdbm("unarmed_s_baseidle");
        if (scenepartner::ValidState(r.entity, back)) PlayBlended(r.entity, back, blendSeconds);
    }
    if (r.playing) emotes::guards.Remove(r.entity);
    botTurns[i] = Turn{};
    char who[48];
    Line("bot %u stops reviving %s: %s after %lu ms", i + 1, KeyName(r.target, who, sizeof(who)), why, static_cast<unsigned long>(now - r.startedAt));
    r = BotRev{};
}
bool TakenByOtherBot(unsigned self, uint8_t key) {
    for (unsigned i = 0; i < kMaxBots; ++i)
        if (i != self && botRev[i].target == key) return true;
    return false;
}
bool BotTick(unsigned index, uint32_t entity, const coop_bot::Vec3& self, DWORD now, coop_bot::Command& command) {
    if (!installed || index >= kMaxBots || !entity) return false;
    const Body* own = Find(BotKey(index));
    if (own && own->owned && own->entity == entity && cd::Held(own->state)) {
        if (botRev[index].target != kNobody) StopBot(index, "it went down itself", now);
        command = coop_bot::Command{};
        return true;
    }
    BotRev& r = botRev[index];
    const float at[3] = {self.x, self.y, self.z};
    if (r.target == kNobody) {
        if (now - r.pickAt < 500) return false;
        r.pickAt = now;
        uint8_t best = kNobody;
        float bestD = 1e9f;
        for (const Body& b : bodies) {
            if (!b.used || b.key == BotKey(index) || !cd::Lying(b.state)) continue;
            const bool human = !IsBotKey(b.key);
            if ((human && !botReviveHumans) || (!human && !botReviveBots)) continue;
            if (TakenByOtherBot(index, b.key)) continue;
            const uint8_t rv = b.owned ? b.hold.reviver : b.wireReviver;
            if (rv != kNobody && rv != BotKey(index)) continue;
            const uint32_t e = EntityOf(b.key);
            float bp[3];
            if (!e || !Pos(e, bp)) continue;
            const float d = Flat(at, bp);
            if (d < bestD) { bestD = d; best = b.key; }
        }
        if (best == kNobody) return false;
        r = BotRev{};
        r.target = best;
        r.entity = entity;
        r.startedAt = r.closerAt = now ? now : 1;
        r.health = Health(entity);
        r.bestDist = bestD;
        InterlockedIncrement(&botOrders);
        char who[48];
        Line("bot %u goes to revive %s (%.1f m)", index + 1, KeyName(best, who, sizeof(who)), bestD);
    }
    const State s = StateOf(r.target);
    const uint32_t e = EntityOf(r.target);
    float bp[3];
    if (!cd::Lying(s) || !e || !Pos(e, bp)) { StopBot(index, s == State::GettingUp || s == State::Up ? "done" : "the body is gone or no longer down", now); return false; }
    if (r.entity != entity) { StopBot(index, "its body changed", now); return false; }
    const uint8_t rv = ReviverOf(r.target);
    if (rv != kNobody && rv != BotKey(index)) { StopBot(index, "someone else revives", now); return false; }
    const float h = Health(entity);
    if (const char* grab = GrabbedNow(entity)) {
        InterlockedIncrement(&reviversGrabbed);
        StopBot(index, grab, now);
        return false;
    }
    // damage only turns a bot back on its way there; once it revives it holds on, as in L4D2
    if (!r.playing && botReviveAbortDamage > 0.0f && h >= 0.0f && r.health - h > botReviveAbortDamage) {
        InterlockedIncrement(&botAborts);
        StopBot(index, "took too much damage", now);
        return false;
    }
    if (h > r.health) r.health = h;
    if (!r.playing && !r.braved && !botReviveUnderFire && botReviveSafeM > 0.0f && now - r.enemyAt >= 250) {
        r.enemyAt = now;
        float nearest = 0.0f;
        const bool wasNear = r.enemyNear;
        r.enemyNear = emotes::EnemyWithinRaw(bp, botReviveSafeM, nearest);
        if (!r.enemyNear) r.waitSince = 0;
        else if (!r.waitSince) r.waitSince = now;
        if (r.enemyNear && botReviveWaitMaxMs && now - r.waitSince >= botReviveWaitMaxMs) {
            r.enemyNear = false;
            r.braved = true;
            InterlockedIncrement(&botWaitsGivenUp);
            Line("bot %u stops waiting after %lu ms (enemy %.1f m from the body) and revives anyway", index + 1, static_cast<unsigned long>(botReviveWaitMaxMs), nearest);
        }
        if (r.enemyNear && !wasNear) {
            InterlockedIncrement(&botWaitsUnderFire);
            Line("bot %u waits with the revive: enemy %.1f m from the body (ReviveUnderFire=0)", index + 1, nearest);
            if (r.asked) { Ask(cd::kAskCancel, r.target, BotKey(index), entity, now); r.asked = false; }
        }
    }
    if (r.enemyNear && !r.playing) return false;   // fights first; a started revive holds
    const float d = Flat(at, bp);
    command = coop_bot::Command{};
    command.mode = coop_bot::Mode::Follow;
    command.look = true;
    command.lookAt = coop_bot::Vec3{bp[0], bp[1], bp[2]};
    float chest[3];
    if (ChestOf(EntityOf(r.target), chest)) command.lookAt = coop_bot::Vec3{chest[0], chest[1], chest[2]};
    if (d > cfg.reviveRangeM * 0.75f) {
        if (r.asked) { Ask(cd::kAskCancel, r.target, BotKey(index), entity, now); r.asked = false; }
        command.move = true;
        command.moveTo = command.lookAt;
        command.run = d > 4.0f;
        if (d < r.bestDist - 0.5f) { r.bestDist = d; r.closerAt = now; }
        if (now - r.closerAt > 15000) {
            InterlockedIncrement(&botPathFails);
            StopBot(index, "no way to the body for 15 s", now);
            r.pickAt = now + 5000;
            return false;
        }
        return true;
    }
    if (!r.asked) { r.asked = true; InterlockedIncrement(&botArrivals); Line("bot %u at the body (%.2f m), starts the revive", index + 1, d); }
    if (now - r.askedAt >= 150) { r.askedAt = now; Ask(r.playing ? cd::kAskHold : cd::kAskStart, r.target, BotKey(index), entity, now); }
    if (ReviverOf(r.target) == BotKey(index) && s == State::Reviving) {
        bool fb = false;
        if (!r.playing) PickVariant(entity, kReviver);
        const uint32_t id = PickClip(entity, kReviver, fb);
        if (!r.playing) {
            r.saved = scenepartner::CurrentState(entity);
            emotes::Guard(entity, id ? id : 0xFFFFFFFEu);
            if (id) PlayBlended(entity, id, blendSeconds);
            r.playing = true;
        } else if (id && (scenepartner::CurrentState(entity) != id || scenepartner::AnimDone(entity))) {
            emotes::Play(entity, id);
        }
        if (ChestOf(EntityOf(r.target), chest)) TurnToward(botTurns[index], entity, chest);
    }
    return true;
}

// --- the overlay ---
}  // namespace downed
namespace overlay {
struct DownedMark { float pos[3]; float bleed; uint8_t state; char text[24]; };
struct DownedView {
    bool self = false, last = false;
    float bleed = 0.0f, progress = -1.0f, promptProgress = -1.0f;
    int downsLeft = 0;
    char title[48] = "", line[96] = "", prompt[96] = "";
    int marks = 0;
    DownedMark m[8]{};
};
SRWLOCK downedLock = SRWLOCK_INIT;
DownedView downedShared{}, downedView{};
volatile LONG downedVisible = 0, downedFrames = 0;
bool downedNow = false;
void PublishDowned(const DownedView& v, bool show) {
    if (show) {
        AcquireSRWLockExclusive(&downedLock);
        downedShared = v;
        ReleaseSRWLockExclusive(&downedLock);
    }
    InterlockedExchange(&downedVisible, show ? 1 : 0);
}
bool TakeDowned() {
    downedNow = InterlockedCompareExchange(&downedVisible, 0, 0) != 0;
    if (!downedNow) return false;
    AcquireSRWLockShared(&downedLock);
    downedView = downedShared;
    ReleaseSRWLockShared(&downedLock);
    return true;
}
// Sized from the screen height and [Shop] Scale, so it keeps its place at any resolution and aspect.
void DrawDowned(int W, int H) {
    if (!downedNow) return;
    InterlockedIncrement(&downedFrames);
    const DownedView& v = downedView;
    float scale = scalePercent / 100.0f;
    scale = scale < 0.5f ? 0.5f : scale > 2.0f ? 2.0f : scale;
    const float lh = static_cast<float>(font.metrics.lineHeight);
    const float cx = W * 0.5f;
    if (v.self) {
        // a red rim that pulses faster as the pool runs out
        const float period = 400.0f + 1200.0f * v.bleed;
        const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(GetTickCount() % 100000) * 6.2831853f / period);
        const uint32_t a = static_cast<uint32_t>(60.0f + 70.0f * pulse * (1.0f - v.bleed * 0.5f));
        const int rim = static_cast<int>(H * 0.06f);
        const uint32_t red = (a << 24) | 0x800000u;
        Rect(0, 0, W, rim, red);
        Rect(0, H - rim, W, rim, red);
        Rect(0, rim, rim, H - 2 * rim, red);
        Rect(W - rim, rim, rim, H - 2 * rim, red);
        const float bw = std::min(W * 0.36f, H * 0.6f) * scale, bh = std::max(6.0f, H * 0.012f * scale);
        const float by = H * 0.80f;
        CenteredText(cx, by - lh * 2.3f, v.title, v.last ? 0xFFFF5040u : 0xFFFFFFFFu);
        Rect(static_cast<int>(cx - bw * 0.5f) - 2, static_cast<int>(by) - 2, static_cast<int>(bw) + 4, static_cast<int>(bh) + 4, 0xC0000000u);
        Rect(static_cast<int>(cx - bw * 0.5f), static_cast<int>(by), static_cast<int>(bw * v.bleed), static_cast<int>(bh), 0xE0D02020u);
        if (v.line[0]) CenteredText(cx, by + bh + lh * 0.4f, v.line, 0xFFE0E0E0u);
        if (v.progress >= 0.0f) {
            Rect(static_cast<int>(cx - bw * 0.5f), static_cast<int>(by + bh + lh * 1.6f), static_cast<int>(bw * v.progress), static_cast<int>(bh * 0.6f), 0xE040E060u);
        }
    }
    if (v.prompt[0]) {
        const float py = H * 0.62f, r = std::max(10.0f, H * 0.022f * scale);
        CenteredText(cx, py, v.prompt, 0xFFFFFFFFu);
        if (v.promptProgress >= 0.0f) {
            Ring(cx, py + lh * 1.2f + r, r, r * 0.3f, 0x80000000u);
            ArcBand(cx, py + lh * 1.2f + r, r * 0.7f, r * 1.0f, 0.0f, 6.2831853f * std::min(1.0f, v.promptProgress), 24, 0xF040E060u);
        }
    }
    if (v.marks) {
        coop_marks::Camera cam{};
        if (!CameraNow(cam, W, H)) return;
        for (int i = 0; i < v.marks && i < 8; ++i) {
            const DownedMark& m = v.m[i];
            const float p[3] = {m.pos[0], m.pos[1] + 0.6f, m.pos[2]};
            const coop_marks::Placed at = coop_marks::Place(cam, p, static_cast<float>(W), static_cast<float>(H), lh * 2.0f);
            const float r = std::max(7.0f, H * 0.012f * scale);
            const uint32_t c = m.state == static_cast<uint8_t>(coop_downed::State::Reviving) ? 0xF040E060u : 0xF0E03030u;
            Diamond(at.x, at.y, r, c);
            CenteredText(at.x, at.y + r * 1.4f, m.text, 0xFFFFFFFFu);
        }
    }
}
}  // namespace overlay
namespace downed {
void Publish(DWORD now) {
    overlay::DownedView v;
    const Body* own = Find(LocalKey());
    bool show = false;
    if (own && own->owned && cd::Held(own->state)) {
        show = v.self = true;
        v.bleed = own->state == State::GettingUp ? 1.0f : own->pool.Left01();
        v.downsLeft = own->downs.Left(cfg.maxDowns);
        v.last = own->downs.LastChance(cfg.maxDowns);
        std::snprintf(v.title, sizeof(v.title), "%s", own->state == State::GettingUp ? "GETTING UP" : v.last ? "DOWN - LAST CHANCE" : "DOWN");
        char who[48] = "";
        if (own->hold.reviver != kNobody && own->state == State::Reviving) {
            KeyName(own->hold.reviver, who, sizeof(who));
            std::snprintf(v.line, sizeof(v.line), "BEING REVIVED");
            v.progress = static_cast<float>(own->hold.progressMs) / static_cast<float>(cfg.ReviveMs());
        } else if (own->state != State::GettingUp) {
            std::snprintf(v.line, sizeof(v.line), "%lu S   HOLD ON", static_cast<unsigned long>(own->pool.leftMs / 1000));
        }
    }
    if (promptTarget != kNobody && promptText[0]) {
        show = true;
        std::snprintf(v.prompt, sizeof(v.prompt), "%s", promptText);
        v.promptProgress = me.active ? ProgressOf(promptTarget) : -1.0f;
    }
    float self[3]{};
    const uint32_t isaac = inLevel ? LocalCampaignPlayer() : 0;
    const bool haveSelf = isaac && Pos(isaac, self);
    for (const Body& b : bodies) {
        if (!b.used || b.key == LocalKey() || !cd::Held(b.state) || v.marks >= 8) continue;
        const uint32_t e = EntityOf(b.key);
        overlay::DownedMark& m = v.m[v.marks];
        if (!e || !Pos(e, m.pos)) continue;
        m.state = static_cast<uint8_t>(b.state);
        m.bleed = b.owned ? b.pool.Left01() : b.wireBleed / 65535.0f;
        const unsigned seconds = static_cast<unsigned>(m.bleed * cfg.BleedMs() / 1000.0f);
        if (haveSelf) std::snprintf(m.text, sizeof(m.text), "DOWN %us %.0fm", seconds, Flat(self, m.pos));
        else std::snprintf(m.text, sizeof(m.text), "DOWN %us", seconds);
        ++v.marks;
        show = true;
    }
    (void)now;
    overlay::PublishDowned(v, show);
}

// --- the tick ---
void ClearAll(const char* why) {
    const DWORD now = GetTickCount();
    for (unsigned i = 0; i < kMaxBots; ++i) StopBot(i, why, now);
    StopReviving(why, now);
    for (Body& b : bodies) {
        if (!b.used) continue;
        if (b.owned && (cd::Held(b.state) || b.dying)) {
            if (EntityOf(b.key) == b.entity && emotes::Vtable(b.entity) == b.vtable) InstantUp(b, now, why);
            else Forget(b, why);
        }
        if (!b.owned) ReleaseGhost(b, why);
        b = Body{};
    }
    focusrate::PanelHolds(kVictimBit, false);
    focusrate::PanelHolds(kReviverBit, false);
    overlay::PublishDowned(overlay::DownedView{}, false);
}
void OnRestart() {
    if (!installed) return;
    Line("a checkpoint restart clears every downed body, input hold and downs count");
    ClearAll("a checkpoint restart");
}
void LogResidency(uint32_t isaac);   // below
// The pause menu needs its input: the holds step aside while it is open (the game's own pause
// stops the sim clock; in co-op the menu runs over a live world and shows in pausefree's stack).
uint32_t menuSim = 0;
DWORD menuSimAt = 0;
bool menuOpen = false;
volatile LONG menuOpens = 0;
void MenuGate(DWORD now) {
    const uint32_t sim = turret::SimMs();
    if (sim != menuSim) { menuSim = sim; menuSimAt = now; }
    const bool open = now - menuSimAt > 300 || (pausefree::installed && pausefree::stackDepth > 0);
    const Body* own = Find(LocalKey());
    const bool victim = own && own->owned && own->inputHeld;
    if (open != menuOpen) {
        menuOpen = open;
        if (open) InterlockedIncrement(&menuOpens);
        if (victim || me.inputHeld)
            Line("%s: input holds %s (Esc and Start passed through: %ld)", open ? "pause menu open" : "pause menu closed", open ? "released for the menu" : "back",
                 InterlockedCompareExchange(&focusrate::menuKeysPassed, 0, 0));
    }
    focusrate::PanelHolds(kVictimBit, victim && !menuOpen);
    focusrate::PanelHolds(kReviverBit, me.inputHeld && !menuOpen);
}
void TickInner(DWORD now) {
    const uint32_t isaac = inLevel ? LocalCampaignPlayer() : 0;
    if (isaac) { OwnedBodyFor(isaac); LogResidency(isaac); }   // tracks the local body and its life
    if (IsHost() && cfg.bots)
        for (unsigned i = 0; i < kMaxBots; ++i)
            if (bot::units[i].entity) OwnedBodyFor(bot::units[i].entity);
    for (Body& b : bodies) {
        if (!b.used) continue;
        if (b.owned) StepOwned(b, now);
        else StepRemote(b, now);
    }
    TickReviver(now);
    gun::Tick(now);
    MenuGate(now);
    Publish(now);
}
int TickFilter(unsigned code) {
    InterlockedIncrement(&tickFaults);
    gate::Event("downed: FAULT in the tick, code %08X", code);
    return EXCEPTION_EXECUTE_HANDLER;
}
__declspec(noinline) void TickGuarded(DWORD now) {
    __try {
        TickInner(now);
    } __except (TickFilter(GetExceptionCode())) {
        // the input must never stay held behind a fault
        focusrate::PanelHolds(kVictimBit, false);
        focusrate::PanelHolds(kReviverBit, false);
        if (InterlockedCompareExchange(&tickFaults, 0, 0) >= 5) {
            installed = false;
            gate::Event("downed: five faulted ticks, switched off for the session (bodies stand, holds released)");
            for (Body& b : bodies)
                if (b.used && b.entity) emotes::guards.Remove(b.entity);
        }
    }
}
void Tick(DWORD now) {
    if (!installed) return;
    static bool wasInLevel = false;
    if (wasInLevel && !inLevel) ClearAll("level left");
    wasInLevel = inLevel;
    if (inLevel) TickGuarded(now);
}

// --- setup ---
float IniFloat(const std::string& ini, const char* section, const char* name, float fallback, float low, float high) {
    char text[32]{}, def[32]{};
    std::snprintf(def, sizeof(def), "%g", fallback);
    GetPrivateProfileStringA(section, name, def, text, sizeof(text), ini.c_str());
    const float v = static_cast<float>(std::atof(text));
    return v >= low && v <= high ? v : fallback;
}
int IniInt(const std::string& ini, const char* section, const char* name, int fallback, int low, int high) {
    const int v = GetPrivateProfileIntA(section, name, fallback, ini.c_str());
    return v < low ? low : v > high ? high : v;
}
void Install(FILE* log, const std::string& ini) {
    cfg.enabled = GetPrivateProfileIntA("Downed", "Enabled", 0, ini.c_str()) != 0;
    if (!cfg.enabled) { std::fprintf(log, "downed off ([Downed] Enabled=0)\n"); return; }
    cfg.campaign = GetPrivateProfileIntA("Downed", "Campaign", 1, ini.c_str()) != 0;
    cfg.survival = GetPrivateProfileIntA("Downed", "Survival", 1, ini.c_str()) != 0;
    cfg.arenas = GetPrivateProfileIntA("Downed", "Arenas", 1, ini.c_str()) != 0;
    cfg.soloWithBots = GetPrivateProfileIntA("Downed", "SoloWithBots", 1, ini.c_str()) != 0;
    cfg.maxDowns = IniInt(ini, "Downed", "MaxDowns", 2, 0, 20);
    cfg.bleedSeconds = IniFloat(ini, "Downed", "BleedSeconds", 45.0f, 1.0f, 600.0f);
    cfg.hitBleedFactor = IniFloat(ini, "Downed", "HitBleedFactor", 0.35f, 0.0f, 20.0f);
    cfg.hitGraceMs = static_cast<uint32_t>(IniInt(ini, "Downed", "HitGraceMs", 2000, 0, 30000));
    cfg.hitGapMs = static_cast<uint32_t>(IniInt(ini, "Downed", "HitGapMs", 600, 0, 10000));
    cfg.maxHitShare = IniFloat(ini, "Downed", "MaxHitShare", 0.15f, 0.0f, 1.0f);
    cfg.pauseWhileReviving = GetPrivateProfileIntA("Downed", "PauseWhileReviving", 1, ini.c_str()) != 0;
    cfg.reviveSeconds = IniFloat(ini, "Downed", "ReviveSeconds", 4.0f, 0.2f, 60.0f);
    cfg.reviveDecayPerSecond = IniFloat(ini, "Downed", "ReviveDecayPerSecond", 0.5f, 0.0f, 100.0f);
    cfg.reviveRangeM = IniFloat(ini, "Downed", "ReviveRangeM", 1.6f, 0.5f, 5.0f);
    cfg.reviveAngleDeg = IniFloat(ini, "Downed", "ReviveAngleDeg", 70.0f, 5.0f, 180.0f);
    cfg.reviveHealthPercent = IniInt(ini, "Downed", "ReviveHealthPercent", 30, 1, 100);
    botReviveHealthPercent = IniInt(ini, "Downed", "BotReviveHealthPercent", 100, 1, 100);
    invulnMs = static_cast<DWORD>(IniInt(ini, "Downed", "ReviveInvulnMs", 2000, 0, 30000));
    cfg.resetDownsAbovePercent = IniInt(ini, "Downed", "ResetDownsAbovePercent", 0, 0, 100);
    GetPrivateProfileStringA("Downed", "EnemyMode", "finish", enemyMode, sizeof(enemyMode), ini.c_str());
    refuseScriptedDeaths = GetPrivateProfileIntA("Downed", "RefuseScriptedDeaths", 0, ini.c_str()) != 0;
    ds1NoDeath = GetPrivateProfileIntA("Downed", "Ds1LevelNoDeath", 1, ini.c_str()) != 0;
    reviveKey = IniInt(ini, "Downed", "ReviveKey", 0, 0, 255);
    if (!reviveKey) reviveKey = 'E';
    GetPrivateProfileStringA("Downed", "RevivePadButton", "A", revivePadText, sizeof(revivePadText), ini.c_str());
    if (!coop_camtools::ParseBind(revivePadText, revivePad)) {
        std::fprintf(log, "downed RevivePadButton '%s' unknown: no pad button\n", revivePadText);
        revivePad = coop_camtools::PadBind{};
    }
    lookWhileDown = GetPrivateProfileIntA("Downed", "LookWhileDown", 1, ini.c_str()) != 0;
    if (lookWhileDown) InterlockedOr(&focusrate::lookThroughBits, kVictimBit | kReviverBit);
    InterlockedOr(&focusrate::menuThroughBits, kVictimBit | kReviverBit);   // Esc and Start still open the pause menu
    ghostFallback = GetPrivateProfileIntA("Downed", "GhostFallback", 1, ini.c_str()) != 0;
    audio = GetPrivateProfileIntA("Downed", "Audio", 1, ini.c_str()) != 0;
    fallMaxMs = static_cast<DWORD>(IniInt(ini, "Downed", "FallMaxMs", 3000, 200, 10000));
    syncGetUp = GetPrivateProfileIntA("Downed", "SyncGetUp", 1, ini.c_str()) != 0;
    InitKnockdownIds();
    for (int r = 0; r < kRoles; ++r) clips[r].seconds = static_cast<float>(IniInt(ini, "Downed", kFrameKeys[r], kFrameDefaults[r], 1, 3000)) / 30.0f;
    // push ebx / push esi / mov esi,ecx / mov eax,[esi+194h] / xor bl,bl; at +0xCD: mov al,bl / pop ebx / ret 14h
    static const unsigned char kDynamic[] = {0x53, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x94, 0x01, 0x00, 0x00, 0x32, 0xDB};
    static const unsigned char kDynamicRet[] = {0x8A, 0xC3, 0x5B, 0xC2, 0x14, 0x00};
    unsigned char dyn[sizeof(kDynamic)]{}, dynRet[sizeof(kDynamicRet)]{};
    dynamicOk = Read(base + kSetAnimDynamicRva, dyn, sizeof(dyn)) && std::memcmp(dyn, kDynamic, sizeof(dyn)) == 0 &&
                Read(base + kSetAnimDynamicRva + 0xCD, dynRet, sizeof(dynRet)) && std::memcmp(dynRet, kDynamicRet, sizeof(dynRet)) == 0;
    std::fprintf(log, "downed seeking: Animated::SetAnimationDynamic %08X %s, synced get-up %d, clip lengths fall/idle/reviver/get-up/bleed-out %.2f/%.2f/%.2f/%.2f/%.2f s; "
                      "the clock's units are measured in game\n",
                 static_cast<unsigned>(base + kSetAnimDynamicRva), dynamicOk ? "ok" : "MISMATCH (no seeking: clips play from the start)", syncGetUp ? 1 : 0,
                 clips[kFall].seconds, clips[kIdle].seconds, clips[kReviver].seconds, clips[kGetUp].seconds, clips[kBleedout].seconds);
    getUpMaxMs = static_cast<DWORD>(IniInt(ini, "Downed", "GetUpMaxMs", 6500, 200, 15000));
    bleedoutMaxMs = static_cast<DWORD>(IniInt(ini, "Downed", "BleedoutMaxMs", 2500, 0, 10000));
    bleedoutRagdoll = IniInt(ini, "Downed", "BleedoutRagdoll", 1, 0, 1) != 0;
    lockFacing = IniInt(ini, "Downed", "LockFacing", 1, 0, 1) != 0;
    seekBlend = IniInt(ini, "Downed", "SeekBlend", 1, 0, 1) != 0;
    blendSeconds = IniFloat(ini, "Downed", "BlendSeconds", 0.25f, 0.0f, 1.5f);
    gridBlendSeconds = IniFloat(ini, "Downed", "AimGridBlendSeconds", 0.12f, 0.0f, 1.0f);
    explosionsKill = IniInt(ini, "Downed", "ExplosionsKill", 1, 0, 1) != 0;
    cameraDropM = IniFloat(ini, "Downed", "CameraDrop", 0.6f, 0.0f, 1.5f);
    cameraMinHeightM = IniFloat(ini, "Downed", "CameraMinHeight", 0.7f, 0.2f, 2.0f);
    aimCameraHeightM = IniFloat(ini, "Downed", "AimCameraHeight", 0.45f, 0.0f, 2.0f);
    aimTurnDeg = IniFloat(ini, "Downed", "AimTurnDeg", 60.0f, 0.0f, 180.0f);
    aimTurnRateDeg = IniFloat(ini, "Downed", "AimTurnRate", 120.0f, 10.0f, 1000.0f);
    reviverTurnRateDeg = IniFloat(ini, "Downed", "ReviverTurnRate", 270.0f, 30.0f, 2000.0f);
    cfg.bots = GetPrivateProfileIntA("Bot", "CampaignDowned", 0, ini.c_str()) != 0;
    botReviveHumans = GetPrivateProfileIntA("Bot", "ReviveHumans", 1, ini.c_str()) != 0;
    botReviveBots = GetPrivateProfileIntA("Bot", "ReviveBots", 1, ini.c_str()) != 0;
    botReviveUnderFire = GetPrivateProfileIntA("Bot", "ReviveUnderFire", 0, ini.c_str()) != 0;
    botReviveSafeM = IniFloat(ini, "Bot", "ReviveSafeM", 6.0f, 0.0f, 50.0f);
    botReviveWaitMaxMs = static_cast<DWORD>(IniInt(ini, "Bot", "ReviveWaitMaxMs", 4000, 0, 60000));
    botReviveAbortDamage = IniFloat(ini, "Bot", "ReviveAbortDamage", 25.0f, 0.0f, 1000.0f);
    for (int r = 0; r < kRoles; ++r) {
        GetPrivateProfileStringA("Downed", kRoleKeys[r], kRoleDefaults[r], clips[r].name, sizeof(clips[r].name), ini.c_str());
        clips[r].id = clips[r].name[0] ? coop_emotes::Sdbm(clips[r].name) : 0;
        if (kFallbackKeys[r]) {
            GetPrivateProfileStringA("Downed", kFallbackKeys[r], kFallbackDefaults[r], clips[r].fallback, sizeof(clips[r].fallback), ini.c_str());
            clips[r].fallbackId = clips[r].fallback[0] ? coop_emotes::Sdbm(clips[r].fallback) : 0;
        }
    }
    for (int r = 0; r < kRoles; ++r) {
        ReadVariants(ini, r);
        if (variantCount[r]) std::fprintf(log, "downed %s: %d variant(s)\n", kVariantKeys[r], variantCount[r]);
    }
    // the fenced calls of the scene partner and the SetAnimation slot, as the emotes check them
    bool ok = true;
    for (const scenepartner::Probe& probe : scenepartner::kProbes) {
        if (probe.rva != scenepartner::kIsValidStateRva && probe.rva != scenepartner::kIsAnimDoneRva && probe.rva != scenepartner::kCurrentStateRva &&
            probe.rva != scenepartner::kSetAnimationRva)
            continue;
        unsigned char seen[8]{};
        const bool match = Read(base + probe.rva, seen, probe.size) && std::memcmp(seen, probe.bytes, probe.size) == 0;
        // the emotes' override trace already checked these bytes and hooked the entry
        const bool ours = !match && probe.rva == scenepartner::kSetAnimationRva && emotes::traceOn;
        if (ours) std::fprintf(log, "downed %s at %08X: hooked by the emote trace (bytes checked there)\n", probe.name, static_cast<unsigned>(base + probe.rva));
        else if (!match) std::fprintf(log, "downed %s at %08X: bytes differ\n", probe.name, static_cast<unsigned>(base + probe.rva));
        ok = ok && (match || ours);
    }
    uint32_t slot = 0;
    const bool slotOk = Read(base + placement::kPlayerPrimaryVtableRva + scenepartner::kSetAnimationSlot, &slot, 4) && slot == base + scenepartner::kSetAnimationRva;
    // HealthComponent::SetHealth: movss xmm3,[...] / movss xmm0,[esp+4] / xorps xmm1,xmm1 / sub esp,18h (ends ret 4)
    static const unsigned char kSetHealth[] = {0xF3, 0x0F, 0x10, 0x1D};
    static const unsigned char kSetHealthTail[] = {0xF3, 0x0F, 0x10, 0x44, 0x24, 0x04, 0x0F, 0x57, 0xC9, 0x83, 0xEC, 0x18};
    unsigned char head[sizeof(kSetHealth)]{}, tail[sizeof(kSetHealthTail)]{};
    const bool setHealthOk = Read(base + kSetHealthRva, head, sizeof(head)) && std::memcmp(head, kSetHealth, sizeof(head)) == 0 &&
                             Read(base + kSetHealthRva + 8, tail, sizeof(tail)) && std::memcmp(tail, kSetHealthTail, sizeof(tail)) == 0;
    // CanNPCPairAttackPlayer reads +0x3DC bit 30: mov ecx,[ecx+3DCh] / mov eax,ecx / shr eax,1Eh / test al,1
    static const unsigned char kPairCheck[] = {0x8B, 0x89, 0xDC, 0x03, 0x00, 0x00, 0x8B, 0xC1, 0xC1, 0xE8, 0x1E, 0xA8, 0x01};
    unsigned char pair[sizeof(kPairCheck)]{};
    const bool pairOk = Read(base + 0xBEEEAC, pair, sizeof(pair)) && std::memcmp(pair, kPairCheck, sizeof(pair)) == 0;
    const bool healthHook = static_cast<bool>(bot::healthApplyHook);
    codeOk = ok && slotOk;
    guardsOk = codeOk && emotes::InstallGuards(log);
    installed = codeOk && healthHook && setHealthOk && overlay::Install(log, ini);
    std::fprintf(log, "downed %s: modes campaign=%d survival=%d arenas=%d, solo with bots %d, max downs %d, bleed %.1f s (hit factor %.2f), pause while reviving %d, "
                      "revive %.1f s (decay %.2f/s, range %.1f m, angle %.0f deg), up with %d%% and %lu ms invulnerable, downs reset above %d%%, enemy mode %s%s, "
                      "refuse scripted deaths %d, DS1 level no death %d, key %d, pad '%s' (%s), look %d, ghost fallback %d, audio %d, fall/get-up/bleed-out max %lu/%lu/%lu ms\n",
                 installed ? "on" : "NOT installed", cfg.campaign ? 1 : 0, cfg.survival ? 1 : 0, cfg.arenas ? 1 : 0, cfg.soloWithBots ? 1 : 0, cfg.maxDowns, cfg.bleedSeconds,
                 cfg.hitBleedFactor, cfg.pauseWhileReviving ? 1 : 0, cfg.reviveSeconds, cfg.reviveDecayPerSecond, cfg.reviveRangeM, cfg.reviveAngleDeg, cfg.reviveHealthPercent,
                 static_cast<unsigned long>(invulnMs), cfg.resetDownsAbovePercent, enemyMode, std::strcmp(enemyMode, "finish") == 0 ? "" : " (only finish exists yet; finish used)",
                 refuseScriptedDeaths ? 1 : 0, ds1NoDeath ? 1 : 0, reviveKey, revivePadText, revivePad.buttons ? "ok" : "none", lookWhileDown ? 1 : 0, ghostFallback ? 1 : 0,
                 audio ? 1 : 0, static_cast<unsigned long>(fallMaxMs), static_cast<unsigned long>(getUpMaxMs), static_cast<unsigned long>(bleedoutMaxMs));
    std::fprintf(log, "downed bots: campaign downed %d, revive humans %d, revive bots %d, under fire %d, safe %.1f m, abort after %.0f damage\n", cfg.bots ? 1 : 0,
                 botReviveHumans ? 1 : 0, botReviveBots ? 1 : 0, botReviveUnderFire ? 1 : 0, botReviveSafeM, botReviveAbortDamage);
    std::fprintf(log, "downed hooks: health apply (bot floor hook) %s, damage gate (cutscene hook) shared, death state machine (bot hook) shared, start sequence (cutscene hook) "
                      "shared, idle guard %s, SetAnimation trace %s; code %s, Player vtable +0x%X %s, SetHealth %08X %s, CanNPCPairAttackPlayer +0x3DC check %s; "
                      "packets DOWN %u bytes, RVIV %u bytes\n",
                 healthHook ? "on" : "NOT installed (nothing can be floored)", emotes::idleGuardOn ? "on" : "OFF (the idle takes the clips back)", emotes::traceOn ? "on" : "off",
                 ok ? "ok" : "MISMATCH", scenepartner::kSetAnimationSlot, slotOk ? "ok" : "MISMATCH", static_cast<unsigned>(base + kSetHealthRva), setHealthOk ? "ok" : "MISMATCH",
                 pairOk ? "ok" : "MISMATCH (NO_PAIRED may not stop grabs)", static_cast<unsigned>(sizeof(cd::StatePacket)), static_cast<unsigned>(sizeof(cd::RevivePacket)));
    for (int r = 0; r < kRoles; ++r)
        std::fprintf(log, "downed %s=%s %08X%s%s%s\n", kRoleKeys[r], clips[r].name, clips[r].id, kRoleLoops[r] ? " loop" : " once", clips[r].fallback[0] ? ", fallback " : "",
                     clips[r].fallback);
    gun::Install(log, ini);
}
// Which clips are resident, once per local body (the anim set hooks up a few frames after the body).
uint32_t residencyFor = 0;
void LogResidency(uint32_t isaac) {
    if (!isaac || isaac == residencyFor) return;
    const uint32_t current = scenepartner::CurrentState(isaac);
    if (!current || current == 0xFFFFFFFFu || !scenepartner::ValidState(isaac, current)) return;
    residencyFor = isaac;
    char line[400];
    size_t used = 0;
    for (int r = 0; r < kRoles; ++r) {
        const int n = std::snprintf(line + used, sizeof(line) - used, "%s%s=%s", r ? ", " : "", clips[r].name, scenepartner::ValidState(isaac, clips[r].id) ? "resident" : "MISSING");
        if (n > 0 && used + static_cast<size_t>(n) < sizeof(line)) used += static_cast<size_t>(n);
        if (clips[r].fallbackId) {
            const int m = std::snprintf(line + used, sizeof(line) - used, " (fallback %s %s)", clips[r].fallback, scenepartner::ValidState(isaac, clips[r].fallbackId) ? "resident" : "missing");
            if (m > 0 && used + static_cast<size_t>(m) < sizeof(line)) used += static_cast<size_t>(m);
        }
    }
    Line("clips on Isaac %08X: %s", isaac, line);
}
void WriteDiagnostics(FILE* log) {
    if (!installed) return;
    gun::WriteDiagnostics(log);
    LONG sum = 0;
    for (LONG d : decisions) sum += d;
    const LONG sig = lethalHits * 3 + sum * 5 + downs * 7 + revives * 11 + bleedouts * 13 + instantUps * 17 + gateRefused * 19 + hitsWhileDown * 23 + pastGate * 29 +
                     bypassDeaths * 31 + plays * 37 + mismatchFrames * 41 + claimsTaken * 43 + claimsRefused * 47 + cancels * 53 + sentStates * 59 + received * 61 +
                     botOrders * 67 + botAborts * 71 + ghostMissing * 73 + tickFaults * 79 + faults * 83 + watchdogs * 89 + stillOnly * 97 + seeks * 101 + seekFails * 103 + calibTries * 107 + fallReshows * 109 + fallBacks * 113 + knockdownsStripped * 127 + knockdownAfterUp * 131 + decidedDeaths * 137 + corpseHits * 139 + otherKills * 149;
    static LONG last = -1;
    if (sig == last) return;
    last = sig;
    std::fprintf(log, "downed lethal=%ld downs=%ld revives=%ld bleedouts=%ld (death seen %ld, SetHealth failed %ld) instant_ups=%ld watchdogs=%ld ds1_standups=%ld | "
                      "gate refused=%ld invuln=%ld hits_down=%ld past_gate=%ld clamped=%ld bypass_deaths=%ld scripted_refused=%ld | plays=%ld failed=%ld still_only=%ld "
                      "fallback=%ld mismatch_frames=%ld replays=%ld loop_restarts=%ld | no_paired set=%ld restored=%ld | ragdoll_flag set=%ld cleared=%ld | faults=%ld tick_faults=%ld\n",
                 lethalHits, downs, revives, bleedouts, bleedoutDeathsSeen, setHealthFails, instantUps, watchdogs, ds1StandUps, gateRefused, gateInvuln, hitsWhileDown, pastGate,
                 clampedHits, bypassDeaths, scriptedRefused, plays, playFails, stillOnly, fallbackPlays, mismatchFrames, replays, loopRestarts, noPairedSet, noPairedRestored, ragdollSet,
                 ragdollCleared, faults, tickFaults);
    std::fprintf(log, "downed decisions");
    for (int i = 0; i < static_cast<int>(cd::Why::Count); ++i)
        if (decisions[i]) std::fprintf(log, " [%s]=%ld", cd::WhyName(static_cast<cd::Why>(i)), decisions[i]);
    std::fprintf(log, " | revive claims sent=%ld taken=%ld refused=%ld cancels=%ld timeouts=%ld moved_away=%ld | net states=%ld asks=%ld received=%ld relayed=%ld stale=%ld "
                      "rejected=%ld ignored_off=%ld | ghosts replicated=%ld missing=%ld puppets=%ld refused=%ld | bots orders=%ld arrivals=%ld aborts=%ld path_fails=%ld "
                      "waits_under_fire=%ld given_up=%ld | audio starts=%ld overlay frames=%ld | pause menu opens=%ld keys passed=%ld\n",
                 claimsSent, claimsTaken, claimsRefused, cancels, holdTimeouts, movedAway, sentStates, sentAsks, received, relayed, stale, rejected, ignoredOff, ghostReplicated,
                 ghostMissing, ghostPuppets, ghostRefused, botOrders, botArrivals, botAborts, botPathFails, botWaitsUnderFire, botWaitsGivenUp, audioStarts,
                 InterlockedCompareExchange(&overlay::downedFrames, 0, 0), menuOpens, InterlockedCompareExchange(&focusrate::menuKeysPassed, 0, 0));
    std::fprintf(log, "downed clip time: clock units %s (rate %.3f/s, %ld tries), seeks=%ld failed=%ld, fall clip shown again=%ld, get-up drift fixes=%ld, fall backs=%ld | knockdown bits stripped=%ld, knockdown after stand-up=%ld | deaths decided=%ld, hits on dying bodies=%ld, deaths without a HandleDamage hit=%ld\n",
                 cd::TimeUnitName(calib.unit), calib.rate, calibTries, seeks, seekFails, fallReshows, syncDrifts, fallBacks, knockdownsStripped, knockdownAfterUp, decidedDeaths,
                 corpseHits, otherKills);
    std::fprintf(log, "downed view: facing lock %s restores=%ld | camera drop %.2f m (now %.2f) frames=%ld | immortal bots given their downs back=%ld | lethal blasts that killed natively=%ld\n", lockFacing ? "on" : "off",
                 facingRestores, cameraDropM, cameraDropNow, cameraDropFrames, botDownsRefilled, explosionDeaths);
    std::fprintf(log, "downed blends: %s, %.2f s (aim grid %.2f s) = %.1f clock units, blended plays=%ld | held before the draw=%ld | reviver turns=%ld at %.0f deg/s\n",
                 seekBlend ? "on" : "off", blendSeconds, gridBlendSeconds, BlendUnits(blendSeconds), blendedPlays, renderHolds, reviverTurns, reviverTurnRateDeg);
    std::fprintf(log, "downed aim: turn limit %.0f deg at %.0f deg/s, clamped frames=%ld, aim camera %.2f m above the feet\n", aimTurnDeg, aimTurnRateDeg, aimTurnClamps,
                 aimCameraHeightM);
    std::fprintf(log, "downed variants: fall=%d reviver=%d getup=%d picks=%ld | revives ended by a grab=%ld\n", variantCount[kFall], variantCount[kReviver],
                 variantCount[kGetUp], variantPicks, reviversGrabbed);
}
}  // namespace downed
