// Dead Space 2 United by Richard Hafer.
// Emotes ([Emotes], off by default; analysis/EMOTES_PLAN_2026-11-28.md, coop_emotes.h).
// Holding the wheel key (G) or the pad button (d-pad down, past its hold time) while Isaac
// stands still opens a round wheel in the overlay. The mouse or the right stick picks a slot,
// Q/E or LB/RB the page; letting go plays the picked state, letting go with nothing picked
// plays nothing. Moving closes the wheel and ends an emote.
//  * Play: Player::SetAnimation (vtable +0x150, 0x0086BBB0, thiscall(id, blend, flag800,
//    noMerge), ret 0x10), id = sdbm(state); Animated::IsValidStateId says whether the state
//    is resident on this character; GetCurrentState is saved and played again at the end.
//    The scene partner's fenced calls (runtime_coop_scenepartner.inc) are reused.
//  * Idle guard: PlayerIdleSM's idle state sends PlayIdleAnim (0x00898850, thiscall, plain ret)
//    as an update message every frame, and that plays the idle anim again whenever it is not
//    the playing one (28.11.: every emote was gone within a frame, pistol_s_ready_idle back).
//    While a body plays an emote the hook skips it and keeps the personality idle timer
//    (+0x60) at zero. Player::SetAnimation is traced as well: any other caller that sets a
//    state on an emoting body is logged with its stack.
//  * Input: the wheel and a running emote hold the game's input (focusrate::PanelHolds bit 8),
//    so it sees an idle pad, keyboard and mouse; the wheel reads keys and the real pad itself.
//    The pad button is claimed (focusrate::SetPadClaim slot 1): a short tap still reaches the game.
//  * Partners: the engine's own animation RPC is expected to carry the state to the ghosts.
//    An 'EMOT' packet goes out anyway; 300 ms later the receiver compares the ghost's state
//    and, when the RPC did not arrive, plays it on the ghost itself the way the scene partner
//    drives a puppet (local anim control, bone mods off), until the stop packet comes.
//  * Bots (host): a bot standing near the leader with nothing to do may join in.
// Until the user's mocap clips exist the pages name existing Isaac states (played, not copied).

#include "runtime_coop_emotewheel.inc"
#include "runtime_coop_emote_audio.inc"

namespace emotes {
using coop_emotes::End;
constexpr LONG kPlayBit = 16;   // a running emote: keys held, the mouse look left to the game (LookWhileDancing)
constexpr LONG kHoldBit = 8;   // focusrate::PanelHolds: 1 the shop, 2 the debug menu, 4 the stream hold
constexpr unsigned kClaimSlot = 1, kMaxRemotes = 8;
// The receive loop tries the emote packet early; no packet told apart by size alone may share its size.
constexpr bool SizeFree() {
    for (size_t s : kPacketSizes)
        if (s == sizeof(coop_emotes::Packet)) return false;
    return sizeof(coop_emotes::Packet) != static_cast<size_t>(mesh::kPacketBytes);
}
static_assert(SizeFree(), "the emote packet shares a size with another co-op packet");
bool enabled = false, installed = false, holdInput = true, botsJoin = true, botSame = true, ghostFallback = true;
int key = 'G', prevKey = 'Q', nextKey = 'E', botChance = 60;
DWORD padHoldMs = 250, stillMs = 100, loopLimitMs = 120000;
float enemyRange = 0.0f, botRange = 10.0f;
coop_camtools::PadBind padBind;
char padText[32] = "DpadDown";
coop_emotes::Page pages[coop_emotes::kMaxPages]{};
int pageCount = 0;
coop_emotes::Wheel wheel;
coop_emotes::Still still, playStill;
coop_emotes::MouseVector mouse;
float virtualX = 0.0f, virtualY = 0.0f;   // the wheel's own cursor from DirectInput motion
volatile LONG wheelMotionFrames = 0;
coop_emotes::Dedup dedup;

// --- counters ---
volatile LONG lines = 0, faults = 0, tickFaults = 0;
volatile LONG opens = 0, refusals = 0, closesMoved = 0, closesCancelled = 0, closesBlocked = 0, closesEmpty = 0, picks = 0;
volatile LONG plays = 0, playRefused = 0, notResident = 0, playFailed = 0, overrides = 0, replays = 0, replayFailed = 0;
volatile LONG ends[static_cast<int>(End::Count)]{}, botEndsBy[static_cast<int>(End::Count)]{};
volatile LONG sent = 0, received = 0, relayed = 0, duplicates = 0, rejected = 0, ignoredOff = 0;
volatile LONG replicated = 0, missing = 0, fallbackPlays = 0, fallbackRefused = 0, fallbackReleases = 0, remoteTimeouts = 0, remoteGone = 0;
volatile LONG botJoins = 0, botSkips = 0, botPlays = 0, botEnds = 0, botRefused = 0;
volatile LONG enemyScans = 0, residencyChecks = 0;
void Line(const char* format, ...) {
    if (InterlockedIncrement(&lines) > 2000) return;   // a long dance session wrote past 400 (30.11.)
    char buffer[400];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    gate::Event("emotes: %s", buffer);
}
const coop_emotes::Entry* EntryAt(int page, int slot) {
    if (page < 0 || page >= pageCount || slot < 0 || slot >= coop_emotes::kSlots) return nullptr;
    const coop_emotes::Entry& e = pages[page].entries[slot];
    return coop_emotes::Filled(e) ? &e : nullptr;
}

// --- favourites and the bots' formation (coop_emote_formation.h) ---
// The INI's pages stay in basePages; `pages` is the favourite pages in front of them. Both live in
// plugins\DS2United_emotes\wheel.txt, written whenever they change, so an INI update keeps them.
namespace cf = coop_emote_formation;
extern bool botsAll;   // below, with the bots
coop_emotes::Page basePages[coop_emotes::kMaxPages]{};
int baseCount = 0, favoritePages = 0;
cf::Favorites favorites;
char unknownFavorites[cf::kMaxFavorites][64]{};   // names no INI page has now, written back as they were
int unknownCount = 0;
cf::Shape formation = cf::Shape::Crew;
bool openOnFavorites = true;
int favKey = 'F', formationKey = '3';
float formationSpacing = 1.3f;
DWORD formationWaitMs = 4000;
std::string wheelFile;
char flash[40] = "";
DWORD flashUntil = 0;
volatile LONG favToggles = 0, formationChanges = 0, formationWalks = 0, formationArrived = 0, formationPlaced = 0, formationSpotsRefused = 0, wheelSaves = 0;
void Flash(const char* text) {
    std::snprintf(flash, sizeof(flash), "%s", text);
    flashUntil = GetTickCount() + 1500;
}
void RebuildPages() {
    const int oldFavorites = favoritePages;
    int fp = 0;
    pageCount = cf::BuildPages(basePages, baseCount, favorites, pages, coop_emotes::kMaxPages, &fp);
    favoritePages = fp;
    if (wheel.page >= oldFavorites) wheel.page += favoritePages - oldFavorites;   // the same base page stays in front
    if (wheel.page < 0 || wheel.page >= pageCount || !coop_emotes::PageUsable(pages[wheel.page])) wheel.page = coop_emotes::FirstUsablePage(pages, pageCount);
}
void SaveWheelState() {
    if (wheelFile.empty()) return;
    FILE* f = nullptr;
    if (fopen_s(&f, wheelFile.c_str(), "w") || !f) { Line("wheel file %s could not be written", wheelFile.c_str()); return; }
    std::fprintf(f, "# DS2 United emote wheel: favourites and the bots' formation, written by the game\n");
    std::fprintf(f, "formation=%s\nbots=%s\n", cf::Name(formation), botsAll ? "all" : "some");
    for (int i = 0; i < favorites.count; ++i)
        if (const coop_emotes::Entry* e = cf::FindEntry(basePages, baseCount, favorites.ids[i])) std::fprintf(f, "favorite=%s\n", e->state);
    for (int i = 0; i < unknownCount; ++i) std::fprintf(f, "favorite=%s\n", unknownFavorites[i]);
    std::fclose(f);
    InterlockedIncrement(&wheelSaves);
}
void LoadWheelState(FILE* log, const std::string& ini) {
    const size_t slash = ini.find_last_of("\\/");
    const std::string folder = (slash == std::string::npos ? std::string(".") : ini.substr(0, slash)) + "\\DS2United_emotes";
    CreateDirectoryA(folder.c_str(), nullptr);
    wheelFile = folder + "\\wheel.txt";
    cf::WheelState w;
    w.formation = formation;
    FILE* f = nullptr;
    if (!fopen_s(&f, wheelFile.c_str(), "r") && f) {
        char line[256];
        while (std::fgets(line, sizeof(line), f)) cf::ParseLine(line, w);
        std::fclose(f);
    }
    formation = w.formation;
    if (w.botsAll >= 0) botsAll = w.botsAll != 0;
    favorites = cf::Favorites{};
    unknownCount = 0;
    for (int i = 0; i < w.favoriteCount; ++i) {
        const uint32_t id = coop_emotes::Sdbm(w.favorites[i]);
        if (cf::FindEntry(basePages, baseCount, id)) favorites.Toggle(id);
        else if (unknownCount < cf::kMaxFavorites) std::snprintf(unknownFavorites[unknownCount++], sizeof(unknownFavorites[0]), "%s", w.favorites[i]);
    }
    RebuildPages();
    std::fprintf(log, "emotes wheel file %s: %d favourite(s) (%d not on any page now, kept), formation %s, bots %s\n", wheelFile.c_str(), favorites.count,
                 unknownCount, cf::Name(formation), botsAll ? "all" : "some");
}
void ToggleFavorite() {
    const coop_emotes::Entry* e = wheel.open && wheel.selected >= 0 ? EntryAt(wheel.page, wheel.selected) : nullptr;
    if (!e) return;
    bool full = false;
    const bool added = favorites.Toggle(e->id, &full);
    InterlockedIncrement(&favToggles);
    if (full) { Flash("FAVORITES FULL"); Line("favourite %s not added: %d is the most", e->state, cf::kMaxFavorites); return; }
    char label[24];
    std::snprintf(label, sizeof(label), "%s", e->label);
    const bool onFavoritePage = wheel.page < favoritePages;
    RebuildPages();
    if (!added && onFavoritePage) wheel.selected = -1;   // its slot now holds the next favourite
    Flash(added ? "* FAVORITE ADDED" : "FAVORITE REMOVED");
    Line("favourite %s: %s (%d now, %d favourite page(s))", label, added ? "added" : "removed", favorites.count, favoritePages);
    SaveWheelState();
}
void StepFormation(int step) {
    formation = cf::Next(formation, step);
    InterlockedIncrement(&formationChanges);
    Line("formation: %s", cf::Name(formation));
    SaveWheelState();
}
// A state's name from the pages, for a partner's packet that only has its hash.
const char* StateName(uint32_t id) {
    for (int p = 0; p < pageCount; ++p)
        for (const coop_emotes::Entry& e : pages[p].entries)
            if (coop_emotes::Filled(e) && e.id == id) return e.state;
    return nullptr;
}

// --- the idle guard and the SetAnimation trace (both run on the game thread, like Tick) ---
constexpr uint32_t kPlayIdleAnimRva = 0x498850, kIdleSmOwner = 0x50, kIdleSmPersonalityTimer = 0x60;
safetyhook::InlineHook idleHook, setAnimHook;
bool idleGuardOn = false, traceOn = false, ownCall = false;
// Set by the downed module: a foreign clip on a guarded body it answers true for is not played.
bool (*refuseForeign)(uint32_t entity, uint32_t id) = nullptr;
volatile LONG foreignRefused = 0;
coop_emotes::GuardSet guards;
volatile LONG idleHeldFrames = 0, idleLines = 0, foreignCalls = 0, foreignLines = 0;
// push esi / mov esi,ecx / mov eax,[esi+50h] / push eax
const unsigned char kPlayIdleAnimBytes[] = {0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x50, 0x50};
// push esi / push 0 / mov esi,ecx / call Sentient::SetInterruptable
const unsigned char kSetAnimationBytes[] = {0x56, 0x6A, 0x00, 0x8B, 0xF1, 0xE8};
void __fastcall OnPlayIdleAnim(void* sm, void*) {
    const uint32_t s = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sm));
    uint32_t owner = 0;
    coop_emotes::GuardSet::Slot* g = guards.count && Read(s + kIdleSmOwner, &owner, 4) ? guards.Find(owner) : nullptr;
    if (!g) { idleHook.thiscall<void>(sm); return; }
    // the game just called this on a live machine, so its timer is writable
    *reinterpret_cast<float*>(static_cast<uintptr_t>(s + kIdleSmPersonalityTimer)) = 0.0f;
    g->sm = s;
    InterlockedIncrement(&idleHeldFrames);
    if (++g->held == 1 && InterlockedIncrement(&idleLines) <= 16)
        Line("idle guard: PlayerIdleSM %08X of %08X held its idle anim back (called from %08X)", s, owner,
             static_cast<unsigned>(reinterpret_cast<uintptr_t>(_ReturnAddress())));
}
bool __fastcall OnSetAnimation(void* self, void*, uint32_t id, uint32_t blend, uint32_t flag, uint32_t noMerge) {
    if (guards.count && !ownCall) {
        const uint32_t entity = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self));
        coop_emotes::GuardSet::Slot* g = guards.Find(entity);
        if (g && id != g->id && refuseForeign && refuseForeign(entity, id)) {
            InterlockedIncrement(&foreignRefused);
            return true;
        }
        if (g && id != g->id) {
            InterlockedIncrement(&foreignCalls);
            ++g->foreign;
            g->foreignId = id;
            g->foreignFrom = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(_ReturnAddress()));
            if (InterlockedIncrement(&foreignLines) <= 12) {
                char stack[200];
                laserdiag::StackCallers(_AddressOfReturnAddress(), stack, sizeof(stack));
                Line("Player::SetAnimation(%08X) on %08X while it plays %08X, from %08X | stack %s", id, entity, g->id, g->foreignFrom, stack);
            }
        }
    }
    return setAnimHook.thiscall<bool>(self, id, blend, flag, noMerge);
}
// PlayerHeadTrackingSM (vtable 0x01B27B90) turns the head toward the camera aim. Its CheckTransition
// (0x008824D0) starts and stops tracking through three checks, all thiscall(sm) -> bool, plain ret,
// player at sm+0x50. They answer false for a guarded body, so the head plays the clip.
constexpr uint32_t kHeadTrackStandingRva = 0x4637A0, kHeadTrackRunningRva = 0x463910, kHeadTrackUiRva = 0x463A40;
// push ebx / push esi / mov esi,[ecx+50h] / xor bl,bl
const unsigned char kHeadTrackBytes[] = {0x53, 0x56, 0x8B, 0x71, 0x50, 0x32, 0xDB};
safetyhook::InlineHook headStandHook, headRunHook, headUiHook;
bool stopHeadTracking = true;
int headTrackHooks = 0;
volatile LONG headTrackRefused = 0;
// Bodies in an emote (the downed state uses the guards too, and a lying Isaac should look around)
uint32_t emoteBodies[16]{};
bool EmoteBody(uint32_t entity) {
    for (uint32_t e : emoteBodies)
        if (e && e == entity) return true;
    return false;
}
void SetEmoteBody(uint32_t entity, bool on) {
    for (uint32_t& e : emoteBodies)
        if (e == entity) { if (!on) e = 0; return; }
    if (!on) return;
    for (uint32_t& e : emoteBodies)
        if (!e) { e = entity; return; }
}
bool HeadTrackGuarded(void* sm) {
    uint32_t owner = 0;
    if (!stopHeadTracking || !guards.count || !Read(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sm)) + kIdleSmOwner, &owner, 4)) return false;
    if (!EmoteBody(owner)) return false;
    InterlockedIncrement(&headTrackRefused);
    return true;
}
bool __fastcall OnHeadTrackStanding(void* sm, void*) { return HeadTrackGuarded(sm) ? false : headStandHook.thiscall<bool>(sm); }
bool __fastcall OnHeadTrackRunning(void* sm, void*) { return HeadTrackGuarded(sm) ? false : headRunHook.thiscall<bool>(sm); }
bool __fastcall OnHeadTrackUi(void* sm, void*) { return HeadTrackGuarded(sm) ? false : headUiHook.thiscall<bool>(sm); }
// Both hooks once per session; the downed state (runtime_coop_downed.inc) uses them too.
bool guardsTried = false;
bool InstallGuards(FILE* log) {
    if (guardsTried) return idleGuardOn;
    guardsTried = true;
    idleGuardOn = hook_site::Install(log, "emotes PlayerIdleSM::PlayIdleAnim (idle guard)", base + kPlayIdleAnimRva, kPlayIdleAnimBytes, sizeof(kPlayIdleAnimBytes),
                                     reinterpret_cast<void*>(OnPlayIdleAnim), idleHook);
    traceOn = hook_site::Install(log, "emotes Player::SetAnimation (override trace)", base + scenepartner::kSetAnimationRva, kSetAnimationBytes,
                                 sizeof(kSetAnimationBytes), reinterpret_cast<void*>(OnSetAnimation), setAnimHook);
    headTrackHooks = 0;
    if (stopHeadTracking) {
        headTrackHooks += hook_site::Install(log, "emotes PlayerHeadTrackingSM standing check", base + kHeadTrackStandingRva, kHeadTrackBytes, sizeof(kHeadTrackBytes),
                                             reinterpret_cast<void*>(OnHeadTrackStanding), headStandHook) ? 1 : 0;
        headTrackHooks += hook_site::Install(log, "emotes PlayerHeadTrackingSM running check", base + kHeadTrackRunningRva, kHeadTrackBytes, sizeof(kHeadTrackBytes),
                                             reinterpret_cast<void*>(OnHeadTrackRunning), headRunHook) ? 1 : 0;
        headTrackHooks += hook_site::Install(log, "emotes PlayerHeadTrackingSM UI check", base + kHeadTrackUiRva, kHeadTrackBytes, sizeof(kHeadTrackBytes),
                                             reinterpret_cast<void*>(OnHeadTrackUi), headUiHook) ? 1 : 0;
    }
    return idleGuardOn;
}
// Every emote goes through here, so the trace can tell our own calls from the game's.
bool Play(uint32_t entity, uint32_t id) {
    ownCall = true;
    const bool ok = scenepartner::PlayState(entity, id, true);
    ownCall = false;
    return ok;
}
void Guard(uint32_t entity, uint32_t id) {
    if (!guards.Add(entity, id)) Line("idle guard full: %08X (state %08X) is not guarded", entity, id);
}
// What the guard saw on that body, for the end line.
void Unguard(uint32_t entity, char* note, size_t size) {
    const coop_emotes::GuardSet::Slot s = guards.Remove(entity);
    if (!note || !size) return;
    if (!s.entity) { std::snprintf(note, size, "not guarded"); return; }
    if (s.foreign)
        std::snprintf(note, size, "idle held %lu frames, %lu other SetAnimation calls (last %08X from %08X)", static_cast<unsigned long>(s.held),
                      static_cast<unsigned long>(s.foreign), s.foreignId, s.foreignFrom);
    else
        std::snprintf(note, size, "idle held %lu frames, no other SetAnimation call", static_cast<unsigned long>(s.held));
}

// [Emotes] HideWeapon: the gun in hand is hidden while its body dances, through the same hide and
// show slots the cutscene module uses for partners' items (a counted pair). Shown again only while
// that gun is still in that body's hands; otherwise it was freed or swapped and took its count along.
struct HiddenGun { uint32_t body = 0, item = 0, vtable = 0; };
HiddenGun hiddenGuns[8]{};
bool hideWeapon = true;
volatile LONG gunsHidden = 0, gunsShown = 0, gunsShowSkipped = 0;
void HideGun(uint32_t body) {
    if (!hideWeapon || !body) return;
    for (const HiddenGun& h : hiddenGuns)
        if (h.body == body) return;
    const uint32_t item = cutscene::ActiveItem(body);
    if (!item) return;
    for (HiddenGun& h : hiddenGuns)
        if (!h.body) {
            if (!cutscene::HideQuiet(item, h.vtable)) return;
            h.body = body;
            h.item = item;
            InterlockedIncrement(&gunsHidden);
            return;
        }
}
void ShowGun(uint32_t body) {
    for (HiddenGun& h : hiddenGuns)
        if (h.body && h.body == body) {
            // in hand, or still this body's gun after a switch during the emote (Item +0x240 holds
            // the owner as a safe pointer, owner + 0x10): either way it gets its count back
            uint32_t vt = 0, ownerRef = 0;
            const bool owned = Read(h.item, &vt, 4) && vt == h.vtable && Read(h.item + 0x240, &ownerRef, 4) && ownerRef == body + 0x10;
            if (cutscene::ActiveItem(body) == h.item || owned) {
                cutscene::ShowQuiet(h.item, h.vtable);
                InterlockedIncrement(&gunsShown);
            } else {
                InterlockedIncrement(&gunsShowSkipped);
            }
            h = HiddenGun{};
        }
}
void ShowAllGuns() {
    for (HiddenGun& h : hiddenGuns)
        if (h.body) ShowGun(h.body);
}
void GuardEmote(uint32_t entity, uint32_t id) {
    Guard(entity, id);
    SetEmoteBody(entity, true);
    HideGun(entity);
}
void UnguardEmote(uint32_t entity, char* note, size_t size) {
    ShowGun(entity);
    SetEmoteBody(entity, false);
    Unguard(entity, note, size);
}

// --- reading the game ---
uint32_t Vtable(uint32_t entity) { uint32_t v = 0; return entity && Read(entity, &v, 4) ? v : 0; }
float HealthOf(uint32_t entity) {
    const uint32_t health = entity ? hits::FindHealthComponent(entity) : 0;
    float current = 0.0f;
    return health && Read(health + hits::kHealthCurrent, &current, 4) ? current : -1.0f;
}
bool PosOf(uint32_t entity, float* out) {
    if (!entity || !Read(entity + 0xC0, out, 12)) return false;
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}
// PlayerMasterSM [P+0x24C] state and the lower body machine below it (runtime_coop_scenekind.inc).
struct Body { uint32_t master = 0xFFFFFFFFu; int32_t lower = -1; char lowerName[24] = ""; uint8_t seqFlags = 0; };
bool ReadBody(uint32_t p, Body& b) {
    uint32_t root = 0;
    if (!Read(p + 0x24C, &root, 4) || !root || Vtable(root) != base + scenekind::kMasterVtableRva) return false;
    Read(root + 0xC, &b.master, 4);
    for (uint32_t child = 0, hops = 0; hops < 16; ++hops) {
        if (!Read(hops ? child + 0x28 : root + 0x20, &child, 4) || !child) break;
        if (Vtable(child) == base + scenekind::kLowerVtableRva) {
            Read(child + 0xC, &b.lower, 4);
            scenekind::StateName(child, b.lowerName, sizeof(b.lowerName));
            break;
        }
    }
    Read(p + 0x240, &b.seqFlags, 1);
    return true;
}
const char* BodyBlock(const Body& b) {
    if (b.master != 0) return "scripted mode";
    if (b.seqFlags & 5) return "a scripted sequence";
    if (b.lower == 20) return "zero-G";
    static const char* const kBusy[] = {"pairedAnim", "swarmShakeOff", "kong", "eyePoke", "stationaryShooting", "hackingStation", "hanging", "dragged"};
    for (const char* name : kBusy)
        if (std::strcmp(b.lowerName, name) == 0) return "busy (lower body state)";
    return nullptr;
}
// A living necromorph within range of `at` (ghost enemies count too: on a client they are all ghosts).
__declspec(noinline) bool EnemyWithinRaw(const float* at, float range, float& nearest) {
    nearest = 1e9f;
    __try {
        uint32_t node = 0;
        if (!Read(base + bot_sense::kReflectableListRva, &node, 4)) return false;
        for (unsigned steps = 0; node && steps < 8192; ++steps) {
            const uint32_t entity = node - bot_sense::kEntityReflectable;
            uint32_t next = 0;
            const bool more = Read(node + 4, &next, 4) && next != node;
            float p[3];
            if (npcs::IsNpcReflectable(node) && !IsPlayerOrNecroEntity(entity) && PosOf(entity, p)) {
                const float dx = p[0] - at[0], dy = p[1] - at[1], dz = p[2] - at[2];
                const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
                const uint32_t vtable = Vtable(entity);
                if (d < range && d < nearest && !bot_sense::Hidden(entity) && HealthOf(entity) > 0.0f && !bot_sense::Neutral(entity, vtable)) nearest = d;
            }
            node = more ? next : 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedIncrement(&faults);
        return false;
    }
    return nearest < range;
}
bool enemyNear = false;
float enemyDistance = 0.0f;
DWORD enemyAt = 0;
void ScanEnemies(uint32_t isaac, DWORD now, bool force) {
    if (enemyRange <= 0.0f) { enemyNear = false; return; }
    if (!force && enemyAt && now - enemyAt < 250) return;
    enemyAt = now ? now : 1;
    float at[3];
    InterlockedIncrement(&enemyScans);
    enemyNear = PosOf(isaac, at) && EnemyWithinRaw(at, enemyRange, enemyDistance);
}
// Game time stands still in the pause menu.
uint32_t lastSim = 0;
DWORD simStillSince = 0;
bool Paused(DWORD now) {
    const uint32_t sim = turret::SimMs();
    if (sim != lastSim) { lastSim = sim; simStillSince = now; return false; }
    return now - simStillSince > 300;
}
// Why nothing may start on this Isaac now; null when everything is free.
const char* Blocked(uint32_t isaac, DWORD now) {
    if (!inLevel) return "not in a level";
    if (!isaac) return "no local Isaac";
    if (necro::LocalRole() != 0) return "playing a necromorph";
    if (downed::Owns(isaac)) return "downed";
    if (spectate::Active()) return "spectating";
    if (HealthOf(isaac) <= 0.0f) return "dead";
    if (Paused(now)) return "game paused";
    if (camtools::PadTaken()) return "free camera";
    if (InterlockedCompareExchange(&focusrate::panelHolds, 0, 0) & ~(kHoldBit | kPlayBit)) return "another panel is open";
    if (scenekind::local != scenekind::kNone || cutscene::SequenceRunningNow()) return "a scene";
    Body b;
    if (!ReadBody(isaac, b)) return "no player state machine";
    if (const char* why = BodyBlock(b)) return why;
    ScanEnemies(isaac, now, false);
    if (enemyNear) return "enemy near";
    return nullptr;
}

// --- input ---
struct PadRaw { bool ok = false; uint16_t buttons = 0; int16_t lx = 0, ly = 0, rx = 0, ry = 0; uint8_t lt = 0, rt = 0; };
PadRaw ReadPadRaw(bool focused) {
    PadRaw out;
    if (!focused || !focusrate::realPad || camtools::PadTaken()) return out;
    if (panelinput::padUser < 0) panelinput::ReadPad(focused);   // looks for a pad once a second
    if (panelinput::padUser < 0) return out;
    struct State { DWORD packet; uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; } s{};
    if (focusrate::realPad(static_cast<DWORD>(panelinput::padUser), &s) != ERROR_SUCCESS) return out;
    out.ok = true;
    out.buttons = s.buttons;
    out.lx = s.lx; out.ly = s.ly; out.rx = s.rx; out.ry = s.ry;
    out.lt = s.lt; out.rt = s.rt;
    return out;
}
constexpr int kLeftStickDeadZone = 12000;
const int kMoveKeys[] = {'W', 'A', 'S', 'D', VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT};
bool MovingInput(bool focused, const PadRaw& pad) {
    for (int vk : kMoveKeys)
        if (focused && (GetAsyncKeyState(vk) & 0x8000)) return true;
    return pad.ok && (std::abs(pad.lx) > kLeftStickDeadZone || std::abs(pad.ly) > kLeftStickDeadZone);
}
// Movement keys held when the hold ends go straight back to the game instead of waiting for a new press.
void ReleaseHold(bool movedOut) {
    focusrate::PanelHolds(kHoldBit, false);
    focusrate::PanelHolds(kPlayBit, false);
    if (!movedOut) return;
    for (int vk : kMoveKeys) focusrate::swallowed[vk] = false;
}
DWORD padHeldSince = 0;
float mouseDx = 0.0f, mouseDy = 0.0f;
bool animControlOk = false;   // Sentient::SetLocalAnimControlAndCacheNetRPCs, for the ghost fallback
coop_shop::Edge prevEdge, nextEdge, lbEdge, rbEdge, cancelPadEdge, playPadEdge, playClickEdge, modePadEdge, modeKeyEdge;
coop_shop::Edge favKeyEdge, favPadEdge, formKeyEdge, formLeftEdge, formRightEdge;
// Bots join: false the chance roll (idle bots, staggered), true every bot near at once (X / Square or R in the wheel).
bool botsAll = false;
int modeKey = 'R';
volatile LONG modeToggles = 0;
uint16_t playButtonsWas = 0;
bool playMouseWas = false, playEscWas = false;

// --- the local Isaac's emote ---
struct Run {
    uint32_t entity = 0, vtable = 0, id = 0, saved = 0, seq = 0;
    bool loop = false;
    DWORD startedAt = 0, slideSince = 0;
    float health = 0.0f;
    int page = -1, slot = -1;
    char label[24] = "";
    char state[64] = "";
};
Run local;
uint32_t sendSeq = 0;
struct Resend { coop_emotes::Packet p; DWORD at; bool due; };
Resend resends[6]{};
void Send(uint8_t kind, uint8_t actor, uint32_t state, bool loop, int page, int slot, uint32_t seq, DWORD lengthMs, DWORD now, uint32_t audioId = 0, uint16_t audioSpeed = 0) {
    if (!network || !peerTable.Count()) return;
    coop_emotes::Packet p{};
    p.magic = coop_emotes::kMagic;
    p.version = coop_emotes::kVersion;
    p.kind = kind;
    p.actor = actor;
    p.slot = static_cast<uint8_t>(slot < 0 ? 0xFF : slot);
    p.token = peerReadiness.token;
    p.state = state;
    p.seq = seq;
    p.page = static_cast<uint8_t>(page < 0 ? 0xFF : page);
    p.loop = loop ? 1 : 0;
    p.lengthMs = lengthMs;
    p.audioId = audioId;
    p.audioSpeed = audioSpeed;
    if (!p.token) return;
    if (SendToPeers(&p, sizeof(p)) > 0) InterlockedIncrement(&sent);
    for (Resend& r : resends)
        if (!r.due) { r.p = p; r.at = now + 150; r.due = true; break; }
}
void SendResends(DWORD now) {
    for (Resend& r : resends) {
        if (!r.due || static_cast<LONG>(now - r.at) < 0) continue;
        r.due = false;
        if (network && SendToPeers(&r.p, sizeof(r.p)) > 0) InterlockedIncrement(&sent);
    }
}

// --- bots (host) ---
struct BotRun {
    uint32_t entity = 0, id = 0, saved = 0, seq = 0;
    bool pending = false, playing = false, loop = false;
    DWORD startAt = 0, startedAt = 0;
    float health = 0.0f;
    int page = -1, slot = -1;
    // the formation: walking to `goal`, then turned to `face` (world x, z) and started with the others
    bool walking = false, arrived = false, formed = false, gliding = false;
    float goal[3]{}, face[2]{}, glideFrom[3]{}, glideYaw = 0.0f;
    DWORD walkSince = 0, glideAt = 0, glideLength = 0;
};
BotRun botRuns[kMaxBots]{};
// A bot walking to its formation spot is not frozen: its pad must carry the walk (bot::emoteWalk).
const char* BotBusyWhy(unsigned index) {
    return index < kMaxBots && ((botRuns[index].pending && (!botRuns[index].walking || botRuns[index].arrived || botRuns[index].gliding)) || botRuns[index].playing) ? "emote" : nullptr;
}
bool BotWalk(unsigned index, coop_bot::Vec3& to) {
    if (index >= kMaxBots || !botRuns[index].pending || !botRuns[index].walking || botRuns[index].arrived || botRuns[index].gliding) return false;
    to = coop_bot::Vec3{botRuns[index].goal[0], botRuns[index].goal[1], botRuns[index].goal[2]};
    return true;
}
bool BotIdle(const bot::Unit& unit) {
    return unit.command.mode == coop_bot::Mode::Idle || unit.command.mode == coop_bot::Mode::Follow;
}
void EndBot(unsigned i, End e, const char* why) {
    BotRun& b = botRuns[i];
    if (!b.pending && !b.playing) return;
    const bool wasPlaying = b.playing;
    bool replayed = false;
    if (wasPlaying && coop_emotes::ReplaysSavedState(e) && b.entity == bot::units[i].entity && b.saved && b.saved != 0xFFFFFFFFu && b.saved != b.id &&
        scenepartner::ValidState(b.entity, b.saved))
        replayed = Play(b.entity, b.saved);
    char guardNote[160] = "";
    UnguardEmote(b.entity, guardNote, sizeof(guardNote));
    emote_audio::Stop(emote_audio::KeyFor(0, static_cast<uint8_t>(i + 1)), coop_emotes::EndName(e), e == End::Finished);
    if (wasPlaying) {
        InterlockedIncrement(&botEnds);
        InterlockedIncrement(&botEndsBy[static_cast<int>(e)]);
        Send(coop_emotes::kStop, static_cast<uint8_t>(i + 1), b.id, b.loop, b.page, b.slot, b.seq, 0, GetTickCount());
        Line("bot %u (%s): emote ends (%s%s%s) after %lu ms%s; %s", i + 1, bot::units[i].name, coop_emotes::EndName(e), why ? ", " : "", why ? why : "",
             static_cast<unsigned long>(GetTickCount() - b.startedAt), replayed ? ", its state from before played again" : "", guardNote);
    }
    b = BotRun{};
}
void EndAllBots(End e, const char* why) {
    for (unsigned i = 0; i < kMaxBots; ++i) EndBot(i, e, why);
}
// Is the world spot usable: no wall between the leader and it at chest height, a floor under it
// within 1 m up or 2 m down (its height in floorY). Without the ray casts it is taken as it is.
bool SpotUsable(uint32_t leaderEntity, const float* leader, const float* spot, float& floorY) {
    floorY = spot[1];
    if (!bot_sense::losReady) return true;
    float from[3] = {leader[0], leader[1] + 1.0f, leader[2]}, to[3] = {spot[0], spot[1] + 1.0f, spot[2]};
    float fraction = 1.0f;
    uint32_t hit = 0;
    if (bot_sense::CastRaw(from, to, leaderEntity, fraction, hit) && fraction < 0.97f && Vtable(hit) != base + placement::kPlayerPrimaryVtableRva) return false;
    float up[3] = {spot[0], spot[1] + 1.0f, spot[2]}, down[3] = {spot[0], spot[1] - 2.0f, spot[2]};
    fraction = 1.0f;
    hit = 0;
    if (!bot_sense::CastRaw(up, down, leaderEntity, fraction, hit) || !(fraction < 1.0f)) return false;
    floorY = up[1] - 3.0f * fraction;
    return true;
}
// The bots that just joined get their spots of the chosen formation around the leader, the
// nearest bot the nearest free spot. A spot behind a wall or over no floor is tried once more
// at 60 % of its distance; failing that, that bot dances where it stands.
void AssignFormation(const Run& leader, DWORD now) {
    if (formation == cf::Shape::Free) return;
    unsigned joined[kMaxBots]{};
    int n = 0;
    for (unsigned i = 0; i < kMaxBots; ++i)
        if (botRuns[i].pending && !botRuns[i].walking) joined[n++] = i;
    alignas(16) float m[16]{};
    float at[3];
    if (!n || !PosOf(leader.entity, at) || !Read(leader.entity + 0xD0, m, sizeof(m))) return;
    float fx = m[8], fz = m[10], rx = m[0], rz = m[2];
    const float fl = std::sqrt(fx * fx + fz * fz), rl = std::sqrt(rx * rx + rz * rz);
    if (!(fl > 0.01f) || !(rl > 0.01f)) return;
    fx /= fl; fz /= fl; rx /= rl; rz /= rl;
    float spots[kMaxBots][3]{}, faces[kMaxBots][2]{};
    bool taken[kMaxBots]{};
    for (int k = 0; k < n; ++k) {
        const cf::Spot s = cf::Place(formation, k, n, formationSpacing);
        spots[k][0] = at[0] + rx * s.x + fx * s.z;
        spots[k][1] = at[1];
        spots[k][2] = at[2] + rz * s.x + fz * s.z;
        faces[k][0] = rx * s.faceX + fx * s.faceZ;
        faces[k][1] = rz * s.faceX + fz * s.faceZ;
    }
    for (int round = 0; round < n; ++round) {
        // the closest remaining bot and spot pair
        int bestBot = -1, bestSpot = -1;
        float best = 1e9f;
        for (int a = 0; a < n; ++a) {
            BotRun& b = botRuns[joined[a]];
            float p[3];
            if (b.walking || b.formed || !PosOf(b.entity, p)) continue;
            for (int k = 0; k < n; ++k) {
                if (taken[k]) continue;
                const float dx = p[0] - spots[k][0], dz = p[2] - spots[k][2], d = dx * dx + dz * dz;
                if (d < best) { best = d; bestBot = a; bestSpot = k; }
            }
        }
        if (bestBot < 0) break;
        taken[bestSpot] = true;
        const unsigned i = joined[bestBot];
        BotRun& b = botRuns[i];
        float spot[3] = {spots[bestSpot][0], spots[bestSpot][1], spots[bestSpot][2]}, floorY = spot[1];
        bool ok = SpotUsable(leader.entity, at, spot, floorY);
        if (!ok) {
            spot[0] = at[0] + (spot[0] - at[0]) * 0.6f;
            spot[2] = at[2] + (spot[2] - at[2]) * 0.6f;
            ok = SpotUsable(leader.entity, at, spot, floorY);
        }
        if (!ok) {
            InterlockedIncrement(&formationSpotsRefused);
            b.formed = true;   // dances where it stands, with the others
            Line("bot %u: no usable %s spot (wall or no floor), dances where it stands", i + 1, cf::Name(formation));
            continue;
        }
        b.walking = true;
        b.arrived = false;
        b.goal[0] = spot[0];
        b.goal[1] = floorY;
        b.goal[2] = spot[2];
        b.face[0] = faces[bestSpot][0];
        b.face[1] = faces[bestSpot][1];
        b.walkSince = now;
        InterlockedIncrement(&formationWalks);
        Line("bot %u walks to its %s spot (%.1f %.1f %.1f), %.1f m away", i + 1, cf::Name(formation), b.goal[0], b.goal[1], b.goal[2], std::sqrt(best));
    }
    // nobody walks: the ones refused a spot start now, all together
    bool walking = false;
    for (int a = 0; a < n; ++a) walking = walking || botRuns[joined[a]].walking;
    if (walking) {
        for (int a = 0; a < n; ++a) if (!botRuns[joined[a]].walking) botRuns[joined[a]].startAt = now + 600000;   // held for the group (FormationTick)
    }
}
void JoinBots(const Run& leader, DWORD now) {
    if (!botsJoin || !IsHost()) return;
    float at[3];
    if (!PosOf(leader.entity, at)) return;
    for (unsigned i = 0; i < bot::wantedBots && i < kMaxBots; ++i) {
        const bot::Unit& unit = bot::units[i];
        if (!unit.entity) continue;
        float p[3];
        coop_emotes::BotView view;
        view.alive = unit.state == bot::State::Active && !botDown[i] && HealthOf(unit.entity) > 0.0f && PosOf(unit.entity, p);
        view.distance = view.alive ? std::sqrt((p[0] - at[0]) * (p[0] - at[0]) + (p[2] - at[2]) * (p[2] - at[2])) : 1e9f;
        view.idle = BotIdle(unit);
        view.moving = unit.command.move;
        view.busy = downed::Owns(unit.entity) || unit.brain.AnticNow() != coop_bot::Antic::None || unit.sceneSince || unit.zeroG || unit.flying || unit.kioskVisit != bot::KioskStep::None;
        const int roll = static_cast<int>(coop_emotes::Roll(now ^ (i * 7919u) ^ leader.seq) % 100u);
        const bool may = botsAll ? view.alive && !view.busy && view.distance <= botRange : coop_emotes::BotMayJoin(view, botRange, botChance, roll);
        if (!may) {
            InterlockedIncrement(&botSkips);
            Line("bot %u (%s) does not join: %s (%.1f m, roll %d of %d)", i + 1, unit.name,
                 !view.alive ? "not standing alive" : view.distance > botRange ? "too far" : view.busy ? "busy" : view.moving || !view.idle ? "on the move" : "the roll",
                 view.distance < 1e8f ? view.distance : -1.0f, roll, botChance);
            continue;
        }
        int page = leader.page, slot = leader.slot;
        if (!botSame) {
            int filled[coop_emotes::kSlots], n = 0;
            for (int s = 0; s < coop_emotes::kSlots; ++s)
                if (EntryAt(page, s)) filled[n++] = s;
            if (n) slot = filled[coop_emotes::Roll(now + i) % static_cast<uint32_t>(n)];
        }
        const coop_emotes::Entry* e = EntryAt(page, slot);
        if (!e) continue;
        BotRun& b = botRuns[i];
        b = BotRun{};
        b.pending = true;
        b.entity = unit.entity;
        b.id = e->id;
        b.loop = e->loop;
        b.page = page;
        b.slot = slot;
        b.startAt = botsAll ? now : now + 300 + 250 * i;   // all at once: the same moment as the leader
        InterlockedIncrement(&botJoins);
        Line("bot %u (%s) joins with %s (%s) in %lu ms, %.1f m from the leader", i + 1, unit.name, e->label, e->state, static_cast<unsigned long>(b.startAt - now),
             view.distance);
    }
    AssignFormation(leader, now);
}
// The joined bots walk to their spots. The player's own locomotion is made for "about there":
// waypoints count from 0.8 m, no thrust inside 1 m, a turn on the spot first, half stick under
// 1.5 m; on 30.11. most bots stood just short of a spot that close and were put on it after the
// wait. So a bot walks only to GlideFromM of its spot and glides the rest, position and facing
// eased over GlideMs plus a bit per metre; one still farther away when the wait runs out glides
// too while nothing stands between it and its spot, and is put there only otherwise. Once every
// bot has its spot, all start together.
float glideFromM = 1.5f;
DWORD glideMs = 250;
volatile LONG formationGlides = 0;
float YawOf(float x, float z) { return std::atan2(x, z); }
// The bot's camera heading set to its spot's facing: the game turns a standing Isaac toward his
// camera, and a bot's camera still pointed where it looked before (30.11., user: a bot dancing
// sideways in the formation). With the camera agreeing, nothing turns it away again.
volatile LONG formationAimAligned = 0;
void AlignAim(uint32_t entity, const float* face) {
    float heading = 0.0f, pitch = 0.0f;
    if (!bot::AimAngles(entity, bot::kCamAim, heading, pitch)) return;
    const float turn = bot::Wrap(YawOf(face[0], face[1]) - heading);
    if (std::fabs(turn) > 0.005f && bot_aim::Turn(entity, bot::kCamAim, -pitch, turn)) InterlockedIncrement(&formationAimAligned);
}
void StartGlide(BotRun& b, const float* p, DWORD now) {
    alignas(16) float m[16]{};
    b.gliding = true;
    b.glideAt = now;
    std::memcpy(b.glideFrom, p, sizeof(b.glideFrom));
    b.glideYaw = Read(b.entity + 0xD0, m, sizeof(m)) ? YawOf(m[8], m[10]) : YawOf(b.face[0], b.face[1]);
    const float dx = b.goal[0] - p[0], dz = b.goal[2] - p[2];
    b.glideLength = static_cast<DWORD>(glideMs + 300.0f * std::sqrt(dx * dx + dz * dz));
    AlignAim(b.entity, b.face);
    if (b.glideLength > 1500) b.glideLength = 1500;
    InterlockedIncrement(&formationGlides);
}
// One glide step; true once it is on the spot.
bool GlideStep(BotRun& b, DWORD now) {
    float t = b.glideLength ? static_cast<float>(now - b.glideAt) / static_cast<float>(b.glideLength) : 1.0f;
    if (t > 1.0f) t = 1.0f;
    const float e = t * t * (3.0f - 2.0f * t);
    float yaw = YawOf(b.face[0], b.face[1]), delta = yaw - b.glideYaw;
    while (delta > 3.14159265f) delta -= 6.2831853f;
    while (delta < -3.14159265f) delta += 6.2831853f;
    yaw = b.glideYaw + delta * e;
    alignas(16) float m[16]{};
    if (!Read(b.entity + 0xD0, m, sizeof(m))) return true;
    const float face[2] = {std::sin(yaw), std::cos(yaw)};
    lifecycle::TurnRows(m, face);
    for (int k = 0; k < 3; ++k) m[12 + k] = b.glideFrom[k] + (b.goal[k] - b.glideFrom[k]) * e;
    m[15] = 1.0f;
    mpmap::PlaceRaw(b.entity, m);
    return t >= 1.0f;
}
bool ClearBetween(uint32_t entity, const float* from, const float* to) {
    if (!bot_sense::losReady) return true;
    float a[3] = {from[0], from[1] + 1.0f, from[2]}, c[3] = {to[0], to[1] + 1.0f, to[2]};
    float fraction = 1.0f;
    uint32_t hit = 0;
    return !bot_sense::CastRaw(a, c, entity, fraction, hit) || fraction >= 0.97f || Vtable(hit) == base + placement::kPlayerPrimaryVtableRva;
}
void FormationTick(DWORD now) {
    bool any = false, all = true;
    DWORD since = now;
    for (unsigned i = 0; i < kMaxBots; ++i) {
        BotRun& b = botRuns[i];
        if (!b.pending || !b.walking) continue;
        any = true;
        since = b.walkSince;
        if (b.arrived) continue;
        all = false;
        if (b.gliding) {
            if (GlideStep(b, now)) { b.gliding = false; b.arrived = true; InterlockedIncrement(&formationArrived); }
            continue;
        }
        float p[3];
        if (!PosOf(b.entity, p)) continue;
        const float dx = p[0] - b.goal[0], dz = p[2] - b.goal[2], d = std::sqrt(dx * dx + dz * dz);
        const bool late = now - b.walkSince >= formationWaitMs;
        if (d <= glideFromM || (late && d <= 6.0f && ClearBetween(b.entity, p, b.goal))) {
            Line("bot %u glides the last %.1f m to its %s spot (%s)", i + 1, d, cf::Name(formation), late ? "the wait ran out" : "walked close");
            StartGlide(b, p, now);
        }
    }
    if (!any || (!all && now - since < formationWaitMs + 1600)) return;
    for (unsigned i = 0; i < kMaxBots; ++i) {
        BotRun& b = botRuns[i];
        if (!b.pending || !b.walking) continue;
        int placed = 0;
        if (!b.arrived) {   // too far or behind something when the wait ran out: put on its spot
            alignas(16) float m[16]{};
            if (Read(b.entity + 0xD0, m, sizeof(m))) {
                lifecycle::TurnRows(m, b.face);
                m[12] = b.goal[0];
                m[13] = b.goal[1];
                m[14] = b.goal[2];
                m[15] = 1.0f;
                placed = mpmap::PlaceRaw(b.entity, m);
            }
            if (placed > 0) InterlockedIncrement(&formationPlaced);
        }
        Line("bot %u: %s its %s spot after %lu ms%s", i + 1, b.arrived ? "on" : "put on", cf::Name(formation), static_cast<unsigned long>(now - b.walkSince),
             b.arrived ? "" : placed > 0 ? " (too far or blocked to glide)" : " (placing FAILED)");
        AlignAim(b.entity, b.face);
        b.walking = b.gliding = false;
        b.formed = true;
    }
    for (BotRun& b : botRuns)
        if (b.pending && b.formed) b.startAt = now;   // with the ones that waited where they stood
}
void TickBots(DWORD now) {
    FormationTick(now);
    for (unsigned i = 0; i < kMaxBots; ++i) {
        BotRun& b = botRuns[i];
        if (!b.pending && !b.playing) continue;
        const bot::Unit& unit = bot::units[i];
        if (!unit.entity || unit.entity != b.entity || Vtable(unit.entity) != base + placement::kPlayerPrimaryVtableRva) { EndBot(i, End::Gone, "its body changed"); continue; }
        if (b.pending) {
            if (b.walking || static_cast<LONG>(now - b.startAt) < 0) continue;
            // a formed bot has just walked: its last move is no reason to stay out
            if (!botsAll && !b.formed && (unit.command.move || !BotIdle(unit) || unit.brain.AnticNow() != coop_bot::Antic::None)) { b = BotRun{}; InterlockedIncrement(&botRefused); continue; }
            if (!scenepartner::ValidState(b.entity, b.id)) {
                InterlockedIncrement(&botRefused);
                Line("bot %u: state %08X is not resident on its Isaac", i + 1, b.id);
                b = BotRun{};
                continue;
            }
            b.saved = scenepartner::CurrentState(b.entity);
            GuardEmote(b.entity, b.id);
            if (!Play(b.entity, b.id)) { UnguardEmote(b.entity, nullptr, 0); InterlockedIncrement(&botRefused); b = BotRun{}; continue; }
            b.pending = false;
            b.playing = true;
            b.startedAt = now;
            b.health = HealthOf(b.entity);
            b.seq = ++sendSeq;
            InterlockedIncrement(&botPlays);
            const coop_emotes::Entry* be = EntryAt(b.page, b.slot);
            const char* bstate = be ? be->state : StateName(b.id);
            Send(coop_emotes::kStart, static_cast<uint8_t>(i + 1), b.id, b.loop, b.page, b.slot, b.seq, 0, now, emote_audio::IdFor(bstate, b.id),
                 emote_audio::SpeedHint(bstate, b.id, b.loop));
            Line("bot %u (%s) plays %08X (state before %08X)", i + 1, unit.name, b.id, b.saved);
            char bwho[48];
            std::snprintf(bwho, sizeof(bwho), "bot %u (%s)", i + 1, unit.name);
            emote_audio::Start(emote_audio::KeyFor(0, static_cast<uint8_t>(i + 1)), coop_emote_audio::kBot, b.entity, b.id, bstate, b.loop, false, 0, 0, true, bwho);
            continue;
        }
        coop_emotes::RunInput r;
        r.elapsedMs = now - b.startedAt;
        r.id = b.id;
        r.stateNow = scenepartner::CurrentState(b.entity);
        r.loop = b.loop;
        r.animDone = !b.loop && scenepartner::AnimDone(b.entity);
        // the bot holds still while it dances (neutral pad, no look turns): its brain does not end it
        r.moving = false;
        const float health = HealthOf(b.entity);
        r.damaged = health < b.health - 0.01f;
        if (health > b.health) b.health = health;
        r.scene = unit.sceneSince != 0;
        r.loopLimitMs = b.loop ? loopLimitMs : 60000;
        const End e = coop_emotes::Check(r);
        if (e == End::Overridden) InterlockedIncrement(&overrides);
        if (e != End::None) {
            char why[160];
            if (e == End::Overridden)
                std::snprintf(why, sizeof(why), "its state machine took over: state now %08X, %s, health %.0f", r.stateNow, b.loop ? "a loop" : "a one-shot", health);
            else if (e == End::Damage)
                std::snprintf(why, sizeof(why), "hit: health %.0f -> %.0f", b.health, health);
            else
                std::snprintf(why, sizeof(why), "%s", e == End::Moved ? "its brain wants to move or fight" : coop_emotes::EndName(e));
            EndBot(i, e, why);
        }
    }
}

// --- start and end on the local Isaac ---
void LogOverride(uint32_t stateNow) {
    if (InterlockedIncrement(&overrides) > 12) return;
    const coop_emotes::GuardSet::Slot* g = guards.Find(local.entity);
    char who[120] = "not through Player::SetAnimation";
    if (!traceOn) std::snprintf(who, sizeof(who), "SetAnimation trace off");
    else if (g && g->foreign) std::snprintf(who, sizeof(who), "last Player::SetAnimation(%08X) from %08X", g->foreignId, g->foreignFrom);
    Line("the game switched Isaac to state %08X while %s (%08X) played: emote ended, nothing played back (%s; idle guard %s, held %lu frames)", stateNow,
         local.label, local.id, who, idleGuardOn ? "on" : "OFF", static_cast<unsigned long>(g ? g->held : 0));
}
void EndLocal(End e, DWORD now) {
    if (!local.entity) return;
    InterlockedIncrement(&ends[static_cast<int>(e)]);
    bool replayed = false, tried = false;
    if (coop_emotes::ReplaysSavedState(e) && LocalCampaignPlayer() == local.entity) {
        uint32_t back = local.saved;
        if (back == 0xFFFFFFFFu || back == local.id || !scenepartner::ValidState(local.entity, back)) back = coop_emotes::Sdbm("unarmed_s_baseidle");
        if (back != local.id && scenepartner::ValidState(local.entity, back)) {
            tried = true;
            replayed = Play(local.entity, back);
            InterlockedIncrement(replayed ? &replays : &replayFailed);
        }
    }
    char guardNote[160] = "";
    UnguardEmote(local.entity, guardNote, sizeof(guardNote));
    emote_audio::Stop(emote_audio::KeyFor(0, 0), coop_emotes::EndName(e), e == End::Finished);
    if (!wheel.open) ReleaseHold(e == End::Moved);
    Send(coop_emotes::kStop, 0, local.id, local.loop, local.page, local.slot, local.seq, 0, now);
    Line("%s (%s) ends: %s after %lu ms; %s; %s", local.label, local.state, coop_emotes::EndName(e), static_cast<unsigned long>(now - local.startedAt),
         replayed ? "the state from before played again" : tried ? "playing the state from before FAILED" : "nothing played back (the game has Isaac)", guardNote);
    local = Run{};
    EndAllBots(End::Cancelled, "the leader stopped");
}
bool StartLocal(int page, int slot, DWORD now) {
    const coop_emotes::Entry* e = EntryAt(page, slot);
    const uint32_t isaac = LocalCampaignPlayer();
    if (!e) return false;
    if (const char* why = Blocked(isaac, now)) {
        InterlockedIncrement(&playRefused);
        Line("%s not played: %s", e->label, why);
        return false;
    }
    if (!scenepartner::ValidState(isaac, e->id)) {
        InterlockedIncrement(&notResident);
        Line("%s not played: state %s (%08X) is not resident on Isaac (bank not loaded here)", e->label, e->state, e->id);
        return false;
    }
    uint32_t saved = scenepartner::CurrentState(isaac);
    if (local.entity == isaac) {
        saved = local.saved;   // a new pick over a running emote returns to the state from before both
        InterlockedIncrement(&ends[static_cast<int>(End::Replaced)]);
        Line("%s replaced by %s after %lu ms", local.label, e->label, static_cast<unsigned long>(now - local.startedAt));
        emote_audio::Stop(emote_audio::KeyFor(0, 0), "replaced", false);
        Send(coop_emotes::kStop, 0, local.id, local.loop, local.page, local.slot, local.seq, 0, now);
        local = Run{};
        EndAllBots(End::Cancelled, "the leader picked another emote");
    }
    GuardEmote(isaac, e->id);   // before the call: the idle must not take the first frame
    if (!Play(isaac, e->id)) {
        UnguardEmote(isaac, nullptr, 0);
        InterlockedIncrement(&playFailed);
        Line("%s not played: Player::SetAnimation refused or faulted (vtable slot %08X)", e->label, scenepartner::Slot(isaac, scenepartner::kSetAnimationSlot));
        return false;
    }
    local = Run{};
    local.entity = isaac;
    local.vtable = Vtable(isaac);
    local.id = e->id;
    local.saved = saved;
    local.loop = e->loop;
    local.startedAt = now;
    local.health = HealthOf(isaac);
    local.page = page;
    local.slot = slot;
    local.seq = ++sendSeq;
    std::snprintf(local.label, sizeof(local.label), "%s", e->label);
    std::snprintf(local.state, sizeof(local.state), "%s", e->state);
    playStill.Reset();
    // whatever is held now (the click or A that picked) counts only after it was let go
    playMouseWas = playEscWas = true;
    playButtonsWas = 0xFFFF;
    if (holdInput) focusrate::PanelHolds(kPlayBit, true);
    InterlockedIncrement(&plays);
    Body b;
    ReadBody(isaac, b);
    float pos[3]{};
    PosOf(isaac, pos);
    Line("%s plays %s (%08X, %s, resident): state before %08X, now %08X, lower body %s, at (%.2f %.2f %.2f), input %s; through Player::SetAnimation, idle guard %s, "
         "trace %s",
         e->label, e->state, e->id, e->loop ? "loop" : "once", saved, scenepartner::CurrentState(isaac), b.lowerName[0] ? b.lowerName : "-", pos[0], pos[1], pos[2],
         holdInput ? "held from the game" : "left to the game", idleGuardOn ? "on" : "OFF (the idle will take it back)", traceOn ? "on" : "off");
    Send(coop_emotes::kStart, 0, e->id, e->loop, page, slot, local.seq, 0, now, emote_audio::IdFor(e->state, e->id), emote_audio::SpeedHint(e->state, e->id, e->loop));
    emote_audio::Start(emote_audio::KeyFor(0, 0), coop_emote_audio::kLocal, isaac, e->id, e->state, e->loop, false, 0, 0, true, "you");
    JoinBots(local, now);
    return true;
}
void TickLocal(DWORD now, bool focused, const PadRaw& pad, bool wheelOpen) {
    if (!local.entity) return;
    const uint32_t isaac = LocalCampaignPlayer();
    coop_emotes::RunInput r;
    r.gone = isaac != local.entity || Vtable(isaac) != local.vtable || !inLevel || HealthOf(isaac) <= 0.0f;
    if (r.gone) {
        InterlockedIncrement(&ends[static_cast<int>(End::Gone)]);
        UnguardEmote(local.entity, nullptr, 0);
        emote_audio::Stop(emote_audio::KeyFor(0, 0), "Isaac gone or dead", false);
        if (!wheel.open) ReleaseHold(false);
        Send(coop_emotes::kStop, 0, local.id, local.loop, local.page, local.slot, local.seq, 0, now);
        Line("%s ends: Isaac is gone or dead after %lu ms", local.label, static_cast<unsigned long>(now - local.startedAt));
        local = Run{};
        EndAllBots(End::Cancelled, "the leader is gone");
        return;
    }
    Body b;
    const bool body = ReadBody(isaac, b);
    r.elapsedMs = now - local.startedAt;
    r.id = local.id;
    r.stateNow = scenepartner::CurrentState(isaac);
    r.loop = local.loop;
    r.animDone = !local.loop && scenepartner::AnimDone(isaac);
    r.scene = scenekind::local != scenekind::kNone || cutscene::SequenceRunningNow() || !body || b.master != 0 || (b.seqFlags & 5);
    r.paused = Paused(now);
    const float health = HealthOf(isaac);
    r.damaged = health < local.health - 0.01f;
    if (health > local.health) local.health = health;   // regeneration is no hit
    r.moving = MovingInput(focused, pad);
    // a push or a slide (root motion in a clip) counts as moving once it lasts 250 ms
    float pos[3];
    if (PosOf(isaac, pos)) {
        playStill.Update(pos, now, false, 0.6f, 0);
        if (playStill.movedAt == now) { if (!local.slideSince) local.slideSince = now ? now : 1; }
        else if (now - playStill.movedAt > 100) local.slideSince = 0;
        if (local.slideSince && r.elapsedMs > 400 && now - local.slideSince >= 250) r.moving = true;
    }
    // new presses only: the click or A that picked from the wheel does not end it at once
    const bool mouseDown = focused && ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000));
    const bool escDown = focused && (GetAsyncKeyState(VK_ESCAPE) & 0x8000);
    constexpr uint16_t kCancelButtons = coop_camtools::kA | coop_camtools::kB | coop_camtools::kX | coop_camtools::kY | coop_camtools::kLb | coop_camtools::kRb |
                                        coop_camtools::kStart | coop_camtools::kBack;
    const uint16_t buttons = static_cast<uint16_t>(((pad.ok ? pad.buttons : 0) & kCancelButtons) | (pad.ok && (pad.lt > 64 || pad.rt > 64) ? 0x0400 : 0));
    if (!wheelOpen) r.cancel = (mouseDown && !playMouseWas) || (escDown && !playEscWas) || (buttons & ~playButtonsWas) != 0;
    playMouseWas = mouseDown;
    playEscWas = escDown;
    playButtonsWas = buttons;
    ScanEnemies(isaac, now, false);
    r.enemy = enemyNear;
    r.loopLimitMs = local.loop ? loopLimitMs : 60000;
    const End e = coop_emotes::Check(r);
    if (e == End::Overridden) LogOverride(r.stateNow);
    if (e != End::None) EndLocal(e, now);
}

// --- partners: the receiving side ---
struct Remote {
    uint32_t token = 0, ghost = 0, vtable = 0, machine = 0, id = 0, saved = 0, view = 0, body = 0, seq = 0;
    uint8_t actor = 0, savedBoneMods = 0;
    bool active = false, checked = false, puppet = false, animControl = false, loop = false;
    DWORD startedAt = 0, checkAt = 0, limitAt = 0;
};
Remote remotes[kMaxRemotes]{};
bool RemoteThere(const Remote& r) {
    return r.ghost && Vtable(r.ghost) == r.vtable && IsGhostPlayer(r.ghost) && MachineOf(r.ghost) == r.machine;
}
void ReleaseRemote(Remote& r, const char* why) {
    if (!r.active) return;
    bool there = RemoteThere(r), reapplied = false;
    if (r.puppet && there) {
        if (r.view) WriteBytes(r.view + scenepartner::kBoneMods, &r.savedBoneMods, 1);
        uint32_t cacheA = 0, cacheB = 0;
        uint8_t packing = 0;
        Read(r.ghost + scenepartner::kCacheA, &cacheA, 4);
        Read(r.ghost + scenepartner::kCacheB, &cacheB, 4);
        Read(r.ghost + scenepartner::kPacking, &packing, 1);
        if (r.animControl) scenepartner::AnimControl(r.ghost, false);
        if (!cacheA && !cacheB && !packing && r.saved != 0xFFFFFFFFu && r.saved != r.id && scenepartner::ValidState(r.ghost, r.saved))
            reapplied = Play(r.ghost, r.saved);
        InterlockedIncrement(&fallbackReleases);
    }
    char guardNote[160] = "";
    UnguardEmote(r.ghost, guardNote, sizeof(guardNote));
    emote_audio::Stop(emote_audio::KeyFor(r.token, r.actor), why, false);
    if (r.puppet || !there)
        Line("partner %08X actor %u: emote %08X released (%s)%s%s; %s", r.token, r.actor, r.id, why, there ? "" : ", the ghost is gone",
             reapplied ? ", its state from before played again" : "", guardNote);
    r = Remote{};
}
uint32_t GhostFor(uint32_t token, uint8_t actor, unsigned slot, DWORD now, uint32_t& machine) {
    if (actor) {
        machine = 0xF0u + (actor - 1u);
    } else {
        const unsigned s = SlotForToken(token, slot, static_cast<uint32_t>(now));
        if (s >= coop_peers::kMaxPeers) return 0;
        machine = peerTable.peers[s].machine;
    }
    const uint32_t ghost = GhostForMachine(machine);
    return ghost && IsGhostPlayer(ghost) ? ghost : 0;
}
void OnPacket(const coop_emotes::Packet& p, unsigned slot, DWORD now) {
    Remote* r = nullptr;
    for (Remote& one : remotes)
        if (one.active && one.token == p.token && one.actor == p.actor) r = &one;
    if (p.kind == coop_emotes::kStop) {
        if (r) ReleaseRemote(*r, "stop packet");
        return;
    }
    if (dedup.StopSeen(p)) return;
    if (r) ReleaseRemote(*r, "a new emote");
    for (Remote& one : remotes)
        if (!one.active) { r = &one; break; }
    if (!r) return;
    uint32_t machine = 0;
    const uint32_t ghost = GhostFor(p.token, p.actor, slot, now, machine);
    if (!ghost) {
        InterlockedIncrement(&remoteGone);
        Line("partner %08X actor %u: emote %08X, but no ghost for machine %u here", p.token, p.actor, p.state, machine);
        return;
    }
    *r = Remote{};
    r->active = true;
    r->token = p.token;
    r->actor = p.actor;
    r->ghost = ghost;
    r->vtable = Vtable(ghost);
    r->machine = machine;
    r->id = p.state;
    r->seq = p.seq;
    r->loop = p.loop != 0;
    r->startedAt = now;
    r->checkAt = now + 300;
    r->limitAt = now + (r->loop ? loopLimitMs : 60000) + 5000;
    GuardEmote(ghost, p.state);   // the ghost's own idle machine must not take the state back either
    char who[48];
    if (p.actor) std::snprintf(who, sizeof(who), "partner %08X bot %u", p.token, p.actor);
    else std::snprintf(who, sizeof(who), "partner %08X", p.token);
    emote_audio::Start(emote_audio::KeyFor(p.token, p.actor), p.actor ? coop_emote_audio::kBot : coop_emote_audio::kHuman, ghost, p.state, StateName(p.state), r->loop, true,
                       p.audioId, p.audioSpeed, false, who);
}
void TickRemotes(DWORD now) {
    for (Remote& r : remotes) {
        if (!r.active) continue;
        if (!inLevel || !RemoteThere(r)) { InterlockedIncrement(&remoteGone); ReleaseRemote(r, "ghost gone"); continue; }
        if (r.puppet && scenepartner::BodyOf(r.ghost) != r.body) { ReleaseRemote(r, "its body changed"); continue; }
        if (static_cast<LONG>(now - r.limitAt) >= 0) { InterlockedIncrement(&remoteTimeouts); ReleaseRemote(r, "no stop packet in time"); continue; }
        if (r.checked || static_cast<LONG>(now - r.checkAt) < 0) continue;
        r.checked = true;
        const uint32_t state = scenepartner::CurrentState(r.ghost);
        if (state == r.id) {
            InterlockedIncrement(&replicated);
            const coop_emotes::GuardSet::Slot* g = guards.Find(r.ghost);
            Line("partner %08X actor %u: emote %08X replicated by the engine (ghost %08X, its idle held %lu frames)", r.token, r.actor, r.id, r.ghost,
                 static_cast<unsigned long>(g ? g->held : 0));
            continue;
        }
        InterlockedIncrement(&missing);
        const uint32_t body = scenepartner::BodyOf(r.ghost);
        uint32_t view = 0;
        Read(r.ghost + scenepartner::kView, &view, 4);
        if (!ghostFallback || !animControlOk || !body || !view || !scenepartner::ValidState(r.ghost, r.id)) {
            InterlockedIncrement(&fallbackRefused);
            Line("partner %08X actor %u: emote %08X NOT on the ghost (state %08X) and not played here: %s", r.token, r.actor, r.id, state,
                 !ghostFallback ? "GhostFallback=0" : !animControlOk ? "code mismatch" : !body ? "no body yet" : !view ? "no anim view" : "state not resident here");
            continue;
        }
        r.saved = state;
        r.body = body;
        r.view = view;
        r.animControl = scenepartner::AnimControl(r.ghost, true);
        Read(view + scenepartner::kBoneMods, &r.savedBoneMods, 1);
        const uint8_t off = 0;
        WriteBytes(view + scenepartner::kBoneMods, &off, 1);
        r.puppet = true;
        const bool played = Play(r.ghost, r.id);
        InterlockedIncrement(played ? &fallbackPlays : &fallbackRefused);
        Line("partner %08X actor %u: emote %08X missing on the ghost (state %08X): %s here (anim control %d)", r.token, r.actor, r.id, state,
             played ? "played" : "playing FAILED", r.animControl ? 1 : 0);
        if (!played) ReleaseRemote(r, "play failed");
    }
}
void ForgetRemotes() {
    for (Remote& r : remotes) {
        if (r.active) UnguardEmote(r.ghost, nullptr, 0);
        r = Remote{};
    }
}

// From the side channel's receive loop (any thread state of ExchangePlayerState, the game thread).
bool OnBytes(const void* data, int size, unsigned slot, DWORD now) {
    if (size != static_cast<int>(sizeof(coop_emotes::Packet))) return false;
    coop_emotes::Packet p{};
    std::memcpy(&p, data, sizeof(p));
    if (p.magic != coop_emotes::kMagic) return false;
    if (!coop_emotes::Valid(p) || !KnownPeerToken(p.token) || p.token == peerReadiness.token || (p.actor && IsHost())) {
        InterlockedIncrement(&rejected);
        return true;
    }
    if (!dedup.Fresh(p)) { InterlockedIncrement(&duplicates); return true; }
    InterlockedIncrement(&received);
    if (IsHost()) { RelayToOthers(data, size, slot); InterlockedIncrement(&relayed); }
    if (!installed) { InterlockedIncrement(&ignoredOff); return true; }
    OnPacket(p, slot, now);
    return true;
}

// --- the wheel's view ---
coop_emotes::Page emptyPage{};
void PublishView(DWORD now, bool dirOn, float dirX, float dirY) {
    overlay::WheelView v;
    const coop_emotes::Page& p = wheel.page < pageCount ? pages[wheel.page] : emptyPage;
    v.page = wheel.page;
    v.pageCount = pageCount;
    std::snprintf(v.pageName, sizeof(v.pageName), "%s", p.name[0] ? p.name : "EMOTES");
    for (int s = 0; s < coop_emotes::kSlots; ++s) {
        if (!coop_emotes::Filled(p.entries[s])) continue;
        v.filled |= static_cast<uint8_t>(1u << s);
        if (p.entries[s].loop) v.loops |= static_cast<uint8_t>(1u << s);
        if (favorites.Has(p.entries[s].id)) v.favorites |= static_cast<uint8_t>(1u << s);
        std::snprintf(v.labels[s], sizeof(v.labels[s]), "%s", p.entries[s].label);
    }
    v.selected = wheel.selected;
    v.dirOn = dirOn;
    v.dirX = dirX;
    v.dirY = dirY;
    if (static_cast<LONG>(flashUntil - now) > 0) std::snprintf(v.center, sizeof(v.center), "%s", flash);
    else std::snprintf(v.center, sizeof(v.center), "%s", wheel.selected >= 0 ? p.entries[wheel.selected].label : "NOTHING");
    panelinput::ScanStyle(now);
    v.padStyle = panelinput::HintStyle();
    int usable = 0, index = 0;
    for (int i = 0; i < pageCount; ++i) {
        if (!coop_emotes::PageUsable(pages[i])) continue;
        ++usable;
        if (i == wheel.page) index = usable;
    }

    const bool favoriteNow = wheel.selected >= 0 && favorites.Has(p.entries[wheel.selected].id);
    if (v.padStyle) {
        std::snprintf(v.tabs, sizeof(v.tabs), "%c   PAGE %d/%d   %c      %s FORMATION: %s", coop_shop::kGlyphLb, index, usable, coop_shop::kGlyphRb,
                      v.padStyle == 2 ? "L2/R2" : "LT/RT", cf::Name(formation));
        std::snprintf(v.hint, sizeof(v.hint), "%c SELECT   %c%c PAGE   %c %s   %c BOTS: %s   LET GO PLAY   %c CANCEL", coop_shop::kGlyphR3, coop_shop::kGlyphLb,
                      coop_shop::kGlyphRb, coop_shop::kGlyphY, favoriteNow ? "UNFAVORITE" : "FAVORITE", coop_shop::kGlyphX, botsAll ? "ALL" : "SOME", coop_shop::kGlyphB);
    } else {
        char pa[24], na[24], m[24], f[24], fk[24], kk[24];
        std::snprintf(v.tabs, sizeof(v.tabs), "%s  PAGE %d/%d  %s     %sFORMATION: %s", coop_shop::KeyCap(prevKey, pa), index, usable, coop_shop::KeyCap(nextKey, na),
                      coop_shop::KeyCap(formationKey, fk), cf::Name(formation));
        std::snprintf(v.hint, sizeof(v.hint), COOP_KEYCAP("MOUSE") "SELECT   %s%sPAGE   %s%s   %sBOTS: %s   LET GO OF %sPLAY   " COOP_KEYCAP("RMB") "CANCEL",
                      pa, na, coop_shop::KeyCap(favKey, f), favoriteNow ? "UNFAVORITE" : "FAVORITE", coop_shop::KeyCap(modeKey, m), botsAll ? "ALL" : "SOME",
                      coop_shop::KeyCap(key, kk));
    }
    overlay::PublishWheel(v);
}

// --- the tick ---
// Isaac's body shows up a few frames before his anim set is hooked up; until then
// IsValidStateId says no to every state (28.11.: all eight placeholders "missing", while the
// same states played a minute later and the dumps hold all of them in the player's table).
uint32_t residencyFor = 0;
DWORD residencyAt = 0;
int residencyTries = 0;
void AppendState(char* out, size_t size, size_t& used, const char* state) {
    if (used + 2 >= size) return;
    const int n = std::snprintf(out + used, size - used, "%s%s", used ? " " : "", state);
    used = n < 0 ? used : (used + static_cast<size_t>(n) < size ? used + static_cast<size_t>(n) : size - 1);
}
void CheckResidency(uint32_t isaac, DWORD now) {
    if (!isaac || isaac == residencyFor) return;
    if (residencyAt && now - residencyAt < 1000) return;
    residencyAt = now ? now : 1;
    uint32_t view = 0, character = 0;
    if (Read(isaac + scenepartner::kView, &view, 4) && view) Read(view + 0x70, &character, 4);
    const uint32_t current = scenepartner::CurrentState(isaac);
    const bool ready = view && character && current && current != 0xFFFFFFFFu && scenepartner::ValidState(isaac, current);
    if (!ready && ++residencyTries < 30) return;
    residencyFor = isaac;
    InterlockedIncrement(&residencyChecks);
    char have[280] = "", lack[280] = "";
    size_t h = 0, l = 0;
    for (int p = 0; p < pageCount; ++p)
        for (int s = 0; s < coop_emotes::kSlots; ++s) {
            const coop_emotes::Entry* e = EntryAt(p, s);
            if (!e) continue;
            if (scenepartner::ValidState(isaac, e->id)) AppendState(have, sizeof(have), h, e->state);
            else AppendState(lack, sizeof(lack), l, e->state);
        }
    Line("states on Isaac %08X (anim view %08X, character %08X, current %08X%s, after %d tries): resident [%s]", isaac, view, character, current,
         ready ? "" : ", anim set NOT ready, the lists may be wrong", residencyTries, have);
    Line("states on Isaac %08X: missing [%s] (refused with a log line when picked)", isaac, lack[0] ? lack : "-");
    residencyTries = 0;
}
bool wasOpen = false;
void OnWheelEvent(coop_emotes::WheelEvent ev, DWORD now) {
    using coop_emotes::WheelEvent;
    if (ev == WheelEvent::Opened) {
        InterlockedIncrement(&opens);
        mouse.set = false;
        float staleX = 0.0f, staleY = 0.0f;
        focusrate::TakeMouseMotion(staleX, staleY);   // motion from before the wheel
        emote_audio::Rescan(now);
        focusrate::PanelHolds(kHoldBit, true);
        Line("wheel opened on page %d (%s) after standing %lu ms%s", wheel.page + 1, pages[wheel.page].name, static_cast<unsigned long>(still.StillFor(now)),
             focusrate::panelGate ? "" : "; WARNING: the input gate is not installed, the game still sees the input");
        return;
    }
    if (ev == WheelEvent::Refused) {
        InterlockedIncrement(&refusals);
        Line("wheel not opened: %s", wheel.why);
        return;
    }
    if (ev == WheelEvent::Closed || ev == WheelEvent::Played) {
        overlay::HideWheel();
        const bool moved = std::strcmp(wheel.why, "moved") == 0;
        if (ev == WheelEvent::Closed) {
            InterlockedIncrement(moved ? &closesMoved : std::strcmp(wheel.why, "cancelled") == 0 ? &closesCancelled
                                 : std::strcmp(wheel.why, "released with nothing selected") == 0 ? &closesEmpty : &closesBlocked);
            Line("wheel closed: %s (page switches %d, selection changes %d)", wheel.why, wheel.pageSwitches, wheel.selectionChanges);
            // an emote under the wheel ends on a move; every other reason is the run's own check
            if (moved && local.entity) EndLocal(End::Moved, now);
        } else {
            InterlockedIncrement(&picks);
            Line("wheel %s page %d slot %d", wheel.why, wheel.playPage + 1, wheel.playSlot + 1);
        }
        wheel.pageSwitches = wheel.selectionChanges = 0;
        if (ev == WheelEvent::Played) StartLocal(wheel.playPage, wheel.playSlot, now);
        if (!local.entity || !holdInput) ReleaseHold(moved);
        else focusrate::PanelHolds(kHoldBit, false);   // the wheel is gone; the play hold (kPlayBit) stays
    }
}
void TickInner(DWORD now) {
    const uint32_t isaac = inLevel ? LocalCampaignPlayer() : 0;
    const bool focused = necro::GameWindowFocused();
    const PadRaw pad = ReadPadRaw(focused);
    // the pad button is kept from the game only while it can open the wheel
    focusrate::SetPadClaim(isaac && padHoldMs ? padBind.buttons : 0, padHoldMs, kClaimSlot);
    const bool padHeld = pad.ok && padBind.buttons && coop_camtools::Held(padBind, pad.buttons);
    if (!padHeld) padHeldSince = 0;
    else if (!padHeldSince) padHeldSince = now ? now : 1;
    const bool padKey = padHeld && now - padHeldSince >= padHoldMs;
    const bool keyboardKey = focused && key > 0 && (GetAsyncKeyState(key) & 0x8000);
    if (keyboardKey && !wheel.keyWas) panelinput::UsedKeys();
    if (padKey && !wheel.keyWas) panelinput::UsedPad();
    CheckResidency(isaac, now);

    coop_emotes::WheelInput in;
    in.keyHeld = keyboardKey || padKey;
    in.moving = MovingInput(focused, pad);
    float pos[3];
    in.still = isaac && PosOf(isaac, pos) && still.Update(pos, now, in.moving, 0.3f, stillMs);
    if (!isaac) still.Reset();
    const bool wanted = wheel.open || wheel.waiting || in.keyHeld;
    in.blocked = wanted ? Blocked(isaac, now) : nullptr;
    if (!wanted && isaac && local.entity == 0) enemyAt = 0;   // a fresh scan at the next press
    // a running emote may stay while the wheel is open over it
    bool dirOn = false;
    float dirX = 0.0f, dirY = 0.0f;
    if (wheel.open) {
        in.cancel = (focused && ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) || (GetAsyncKeyState(VK_ESCAPE) & 0x8000))) ||
                    cancelPadEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kB));
        in.playNow = playClickEdge.Pressed(focused && (GetAsyncKeyState(VK_LBUTTON) & 0x8000)) | playPadEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kA));
        const bool prev = prevEdge.Pressed(focused && prevKey > 0 && (GetAsyncKeyState(prevKey) & 0x8000)) | lbEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kLb));
        const bool next = nextEdge.Pressed(focused && nextKey > 0 && (GetAsyncKeyState(nextKey) & 0x8000)) | rbEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kRb));
        in.pageStep = next ? 1 : prev ? -1 : 0;
        if (modePadEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kX)) | modeKeyEdge.Pressed(focused && modeKey > 0 && (GetAsyncKeyState(modeKey) & 0x8000))) {
            botsAll = !botsAll;
            InterlockedIncrement(&modeToggles);
            Line("bots join mode: %s", botsAll ? "all at once" : "by chance");
            SaveWheelState();
        }
        if (favKeyEdge.Pressed(focused && favKey > 0 && (GetAsyncKeyState(favKey) & 0x8000)) | favPadEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kY)))
            ToggleFavorite();
        const bool formKey = formKeyEdge.Pressed(focused && formationKey > 0 && (GetAsyncKeyState(formationKey) & 0x8000));
        // the triggers: L2 back, R2 on (the d-pad stays the game's)
        const bool formLeft = formLeftEdge.Pressed(pad.ok && pad.lt > 128);
        const bool formRight = formRightEdge.Pressed(pad.ok && pad.rt > 128);
        if (formKey || formRight) StepFormation(1);
        else if (formLeft) StepFormation(-1);
        if (pad.ok) {
            in.stickValid = true;
            in.sx = pad.rx / 32767.0f;
            in.sy = pad.ry / 32767.0f;
            if (std::sqrt(in.sx * in.sx + in.sy * in.sy) >= wheel.stickDeadZone) panelinput::UsedPad();
        }
        POINT cursor{};
        // DirectInput motion drives a virtual cursor without screen edges; the OS cursor only as a fallback
        float motionX = 0.0f, motionY = 0.0f;
        const bool haveMotion = focusrate::TakeMouseMotion(motionX, motionY);
        if (haveMotion) {
            if (!mouse.set) virtualX = virtualY = 0.0f;
            virtualX += motionX;
            virtualY += motionY;
            cursor.x = static_cast<LONG>(virtualX);
            cursor.y = static_cast<LONG>(virtualY);
            InterlockedIncrement(&wheelMotionFrames);
        }
        if (focused && (haveMotion || GetCursorPos(&cursor))) {
            LONG h = InterlockedCompareExchange(&overlay::targetH, 0, 0);
            const float dead = (h > 200 ? static_cast<float>(h) : 1080.0f) * 0.035f;
            float dx = 0.0f, dy = 0.0f;
            const bool fresh = !mouse.set;
            mouse.Update(static_cast<float>(cursor.x), static_cast<float>(cursor.y), dead * 3.0f, dx, dy);
            in.mouseMoved = !fresh && (std::fabs(dx - mouseDx) + std::fabs(dy - mouseDy) > 0.5f);
            mouseDx = dx;
            mouseDy = dy;
            in.mx = dx / dead;
            in.my = -dy / dead;
            if (in.mouseMoved && std::fabs(dx) + std::fabs(dy) > dead * 0.5f) panelinput::UsedKeys();
        }
        if (wheel.byStick && in.stickValid && std::sqrt(in.sx * in.sx + in.sy * in.sy) >= 0.25f) {
            const float len = std::sqrt(in.sx * in.sx + in.sy * in.sy);
            dirOn = true;
            dirX = in.sx / (len > 1.0f ? len : 1.0f);
            dirY = -in.sy / (len > 1.0f ? len : 1.0f);
        } else if (!wheel.byStick && std::sqrt(in.mx * in.mx + in.my * in.my) >= 0.3f) {
            const float len = std::sqrt(in.mx * in.mx + in.my * in.my) / 3.0f;
            dirOn = true;
            const float k = len > 1.0f ? 1.0f / len : 1.0f;
            dirX = in.mx / 3.0f * k;
            dirY = -in.my / 3.0f * k;
        }
    } else {
        // keep the edges current, so a button already held at the open is no press
        cancelPadEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kB));
        modePadEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kX));
        modeKeyEdge.Pressed(focused && modeKey > 0 && (GetAsyncKeyState(modeKey) & 0x8000));
        favKeyEdge.Pressed(focused && favKey > 0 && (GetAsyncKeyState(favKey) & 0x8000));
        favPadEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kY));
        formKeyEdge.Pressed(focused && formationKey > 0 && (GetAsyncKeyState(formationKey) & 0x8000));
        formLeftEdge.Pressed(pad.ok && pad.lt > 128);
        formRightEdge.Pressed(pad.ok && pad.rt > 128);
        playPadEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kA));
        playClickEdge.Pressed(focused && (GetAsyncKeyState(VK_LBUTTON) & 0x8000));
        prevEdge.Pressed(focused && prevKey > 0 && (GetAsyncKeyState(prevKey) & 0x8000));
        nextEdge.Pressed(focused && nextKey > 0 && (GetAsyncKeyState(nextKey) & 0x8000));
        lbEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kLb));
        rbEdge.Pressed(pad.ok && (pad.buttons & coop_camtools::kRb));
        mouseDx = mouseDy = 0.0f;
    }
    // a fresh press opens the wheel on the favourites
    if (openOnFavorites && favoritePages && !wheel.open && !wheel.waiting && in.keyHeld && !wheel.keyWas) wheel.page = 0;
    const coop_emotes::WheelEvent ev = wheel.Step(in, pages, pageCount);
    if (ev != coop_emotes::WheelEvent::None) OnWheelEvent(ev, now);
    if (wheel.open) PublishView(now, dirOn, dirX, dirY);
    else if (wasOpen) overlay::HideWheel();
    wasOpen = wheel.open;
    TickLocal(now, focused, pad, wheel.open);
    if (IsHost()) TickBots(now);
    TickRemotes(now);
    SendResends(now);
    // the picked slot's file is decoded while the wheel still shows it
    static int prefetched = -1;
    const int sel = wheel.open && wheel.selected >= 0 ? wheel.page * coop_emotes::kSlots + wheel.selected : -1;
    if (sel != prefetched) {
        prefetched = sel;
        if (const coop_emotes::Entry* e = sel >= 0 ? EntryAt(wheel.page, wheel.selected) : nullptr) emote_audio::Prefetch(e->state, e->id);
    }
    emote_audio::Tick(now);
}
void Shutdown(const char* why) {
    wheel.Close();
    overlay::HideWheel();
    if (local.entity) EndLocal(End::Gone, GetTickCount());
    EndAllBots(End::Gone, why);
    ForgetRemotes();
    emote_audio::StopAll(why);
    ShowAllGuns();   // each one only while it is still in the same hands
    for (uint32_t& e : emoteBodies) e = 0;
    guards.Clear();
    focusrate::PanelHolds(kHoldBit, false);
    focusrate::PanelHolds(kPlayBit, false);
    focusrate::SetPadClaim(0, 0, kClaimSlot);
}
int TickFilter(unsigned code) {
    InterlockedIncrement(&tickFaults);
    gate::Event("emotes: FAULT in the tick, code %08X", code);
    return EXCEPTION_EXECUTE_HANDLER;
}
__declspec(noinline) void TickGuarded(DWORD now) {
    __try {
        TickInner(now);
    } __except (TickFilter(GetExceptionCode())) {
        // the input must never stay held behind a fault
        focusrate::PanelHolds(kHoldBit, false);
        focusrate::PanelHolds(kPlayBit, false);
        overlay::HideWheel();
        wheel.Close();
        local = Run{};
        emote_audio::StopAll("a fault in the emote tick");
        guards.Clear();   // the game's idle gets every body back
        for (HiddenGun& h : hiddenGuns) h = HiddenGun{};   // not called into after a fault
        for (uint32_t& e : emoteBodies) e = 0;
        if (InterlockedCompareExchange(&tickFaults, 0, 0) >= 5) {
            installed = false;
            focusrate::SetPadClaim(0, 0, kClaimSlot);
            gate::Event("emotes: five faulted ticks, switched off for the session");
        }
    }
}
void Tick(DWORD now) {
    if (!installed) return;
    static bool wasInLevel = false;
    if (wasInLevel && !inLevel) {
        Shutdown("level left");
        residencyFor = 0;
        residencyAt = 0;
        residencyTries = 0;
    }
    wasInLevel = inLevel;
    TickGuarded(now);
}

// --- setup ---
float IniFloat(const std::string& ini, const char* name, float fallback, float low, float high) {
    char text[32]{}, def[32]{};
    std::snprintf(def, sizeof(def), "%g", fallback);
    GetPrivateProfileStringA("Emotes", name, def, text, sizeof(text), ini.c_str());
    const float v = static_cast<float>(std::atof(text));
    return v >= low && v <= high ? v : fallback;
}
int IniKey(const std::string& ini, const char* name, int fallback) {
    const int v = GetPrivateProfileIntA("Emotes", name, fallback, ini.c_str());
    return v >= 0 && v <= 255 ? v : fallback;
}
const char* const kDefaultPage1 =
    "Placeholders|Casual:unarmed_s_baseidle_casual:loop, Listen:pc_earpiece_listen, Map:pc_1h_ready_map_loop:loop, Fidget:pistol_s_ready_baseidle_idlepersonality_randomly,"
    " Workbench:pc_1h_ready2workshop_idle_working:loop, Rifle fidget:rifle_s_ready_baseidle_idlepersonality_randomly, Breathe:pistol_s_aim_idle_breath:loop,"
    " Stand:unarmed_s_baseidle:loop";
void ReadPage(FILE* log, const std::string& ini, const char* name, const char* fallback, int index) {
    char text[1024]{}, error[128]{};
    GetPrivateProfileStringA("Emotes", name, fallback, text, sizeof(text), ini.c_str());
    const int bad = coop_emotes::ParsePage(text, pages[index], error, sizeof(error));
    if (bad) std::fprintf(log, "emotes [Emotes] %s: %d entr%s not read (%s)\n", name, bad, bad == 1 ? "y" : "ies", error);
}
void Install(FILE* log, const std::string& ini) {
    enabled = GetPrivateProfileIntA("Emotes", "Enabled", 0, ini.c_str()) != 0;
    if (!enabled) { std::fprintf(log, "emotes off ([Emotes] Enabled=0)\n"); return; }
    key = IniKey(ini, "Key", 'G');
    prevKey = IniKey(ini, "PrevPageKey", 'Q');
    nextKey = IniKey(ini, "NextPageKey", 'E');
    GetPrivateProfileStringA("Emotes", "PadKey", "DpadDown", padText, sizeof(padText), ini.c_str());
    if (!coop_camtools::ParseBind(padText, padBind)) {
        std::fprintf(log, "emotes PadKey '%s' unknown: no pad button\n", padText);
        padBind = coop_camtools::PadBind{};
    }
    const int hold = GetPrivateProfileIntA("Emotes", "PadHoldMs", 250, ini.c_str());
    padHoldMs = static_cast<DWORD>(hold < 0 ? 0 : hold > 2000 ? 2000 : hold);
    const int stillSetting = GetPrivateProfileIntA("Emotes", "StillMs", 100, ini.c_str());
    stillMs = static_cast<DWORD>(stillSetting < 0 ? 0 : stillSetting > 3000 ? 3000 : stillSetting);
    enemyRange = IniFloat(ini, "EnemyRange", 0.0f, 0.0f, 100.0f);
    holdInput = GetPrivateProfileIntA("Emotes", "HoldInput", 1, ini.c_str()) != 0;
    if (GetPrivateProfileIntA("Emotes", "LookWhileDancing", 1, ini.c_str()) != 0) InterlockedOr(&focusrate::lookThroughBits, kPlayBit);
    stopHeadTracking = GetPrivateProfileIntA("Emotes", "StopHeadTracking", 1, ini.c_str()) != 0;
    hideWeapon = GetPrivateProfileIntA("Emotes", "HideWeapon", 1, ini.c_str()) != 0;
    const int loopSeconds = GetPrivateProfileIntA("Emotes", "LoopMaxSeconds", 120, ini.c_str());
    loopLimitMs = static_cast<DWORD>(loopSeconds <= 0 ? 0 : loopSeconds > 3600 ? 3600000 : loopSeconds * 1000);
    botsJoin = GetPrivateProfileIntA("Emotes", "BotsJoin", 1, ini.c_str()) != 0;
    botRange = IniFloat(ini, "BotJoinRange", 10.0f, 0.0f, 50.0f);
    const int chance = GetPrivateProfileIntA("Emotes", "BotJoinChance", 60, ini.c_str());
    botChance = chance < 0 ? 0 : chance > 100 ? 100 : chance;
    botSame = GetPrivateProfileIntA("Emotes", "BotSameEmote", 1, ini.c_str()) != 0;
    botsAll = GetPrivateProfileIntA("Emotes", "BotJoinAll", 0, ini.c_str()) != 0;
    modeKey = GetPrivateProfileIntA("Emotes", "BotModeKey", 'R', ini.c_str());
    ghostFallback = GetPrivateProfileIntA("Emotes", "GhostFallback", 1, ini.c_str()) != 0;
    // Page1..Page160; the wheel ends at the last page with an entry
    pageCount = 1;
    for (int i = 0; i < coop_emotes::kMaxPages; ++i) {
        char name[16];
        std::snprintf(name, sizeof(name), "Page%d", i + 1);
        ReadPage(log, ini, name, i == 0 ? kDefaultPage1 : i == 1 ? "Mocap|" : "", i);
        if (pages[i].count) pageCount = i + 1;
    }
    int entries = 0;
    for (int i = 0; i < pageCount; ++i) entries += pages[i].count;
    wheel.page = coop_emotes::FirstUsablePage(pages, pageCount);
    // favourites in front, the formation and the bots' mode as last left (wheel.txt)
    baseCount = pageCount;
    std::memcpy(basePages, pages, sizeof(basePages));
    openOnFavorites = GetPrivateProfileIntA("Emotes", "OpenOnFavorites", 1, ini.c_str()) != 0;
    favKey = IniKey(ini, "FavoriteKey", 'F');
    formationKey = IniKey(ini, "FormationKey", '3');
    {
        char shape[32] = "";
        GetPrivateProfileStringA("Emotes", "Formation", "CREW", shape, sizeof(shape), ini.c_str());
        formation = cf::FromName(shape);
    }
    formationSpacing = IniFloat(ini, "FormationSpacing", 1.3f, 0.8f, 3.0f);
    formationWaitMs = static_cast<DWORD>(IniFloat(ini, "FormationWaitSeconds", 4.0f, 0.0f, 15.0f) * 1000.0f);
    glideFromM = IniFloat(ini, "FormationGlideFromM", 1.5f, 0.0f, 5.0f);
    LoadWheelState(log, ini);
    // the fenced calls of the scene partner, checked here whether or not [ScenePartner] is on
    bool ok = true;
    for (const scenepartner::Probe& probe : scenepartner::kProbes) {
        if (probe.rva != scenepartner::kIsValidStateRva && probe.rva != scenepartner::kIsAnimDoneRva && probe.rva != scenepartner::kCurrentStateRva &&
            probe.rva != scenepartner::kSetAnimationRva)
            continue;
        unsigned char seen[8]{};
        const bool match = Read(base + probe.rva, seen, probe.size) && std::memcmp(seen, probe.bytes, probe.size) == 0;
        if (!match) std::fprintf(log, "emotes %s at %08X: bytes differ\n", probe.name, static_cast<unsigned>(base + probe.rva));
        ok = ok && match;
    }
    uint32_t slot = 0;
    const bool slotOk = Read(base + placement::kPlayerPrimaryVtableRva + scenepartner::kSetAnimationSlot, &slot, 4) && slot == base + scenepartner::kSetAnimationRva;
    static const unsigned char kAnimControlTail[] = {0x8B, 0xF1, 0x8A, 0x86, 0x90, 0x02, 0x00, 0x00};
    unsigned char tail[sizeof(kAnimControlTail)]{};
    animControlOk = Read(base + scenepartner::kAnimControlRva + 6, tail, sizeof(tail)) && std::memcmp(tail, kAnimControlTail, sizeof(tail)) == 0;
    const bool overlayOk = overlay::Install(log, ini);
    installed = ok && slotOk && overlayOk && entries > 0;
    // after the byte checks above: the trace patches the first bytes of Player::SetAnimation
    if (installed) {
        InstallGuards(log);
        std::fprintf(log, "emotes idle guard %s, override trace %s\n", idleGuardOn ? "on" : "NOT installed: the idle machine takes every emote back within a frame",
                     traceOn ? "on" : "off (overrides are seen, their caller is not)");
    }
    // The key is not hidden from the game for good (28.11.: G did nothing in game while
    // emotes were on). Once the wheel opens, PanelHolds keeps all input away, and the
    // held key stays swallowed until it is let go.
    if (installed) { bot::emoteBusy = &BotBusyWhy; bot::emoteWalk = &BotWalk; }
    char names[3][16];
    std::fprintf(log, "emotes %s: key %s, pages %s/%s, pad '%s' (%s, %lu ms hold, claimed in slot %u), still %lu ms, enemy range %.1f m, input %s, loops end after %lu s, "
                      "bots join %d (%.1f m, %d%%, %s), ghost fallback %d; code %s, Player vtable +0x%X %s, overlay %s, input gate %s, ghost anim control %s; %d entries\n",
                 installed ? "on" : "NOT installed", coop_shop::KeyName(key, names[0]), coop_shop::KeyName(prevKey, names[1]), coop_shop::KeyName(nextKey, names[2]), padText,
                 padBind.buttons ? "ok" : "none", static_cast<unsigned long>(padHoldMs), kClaimSlot, static_cast<unsigned long>(stillMs), enemyRange,
                 holdInput ? "held while the wheel is open and the emote plays" : "held only while the wheel is open", static_cast<unsigned long>(loopLimitMs / 1000),
                 botsJoin ? 1 : 0, botRange, botChance, botSame ? "same emote" : "any of the page", ghostFallback ? 1 : 0, ok ? "ok" : "MISMATCH",
                 scenepartner::kSetAnimationSlot, slotOk ? "ok" : "MISMATCH", overlayOk ? "ready" : "NOT ready", focusrate::panelGate ? "on" : "off (keys reach the game)",
                 animControlOk ? "ok" : "MISMATCH (no ghost fallback)", entries);
    for (int i = 0; i < pageCount; ++i) {
        if (!pages[i].count && !pages[i].name[0]) continue;
        std::fprintf(log, "emotes page %d '%s':", i + 1, pages[i].name);
        for (int s = 0; s < coop_emotes::kSlots; ++s) {
            const coop_emotes::Entry& e = pages[i].entries[s];
            if (coop_emotes::Filled(e)) std::fprintf(log, " [%d] %s=%s %08X%s", s + 1, e.label, e.state, e.id, e.loop ? " loop" : "");
        }
        std::fprintf(log, "\n");
    }
    if (!installed) return;
    emote_audio::Install(log, ini);
    for (int i = 0; i < pageCount; ++i)
        for (const coop_emotes::Entry& e : pages[i].entries)
            if (coop_emotes::Filled(e)) emote_audio::LogEntry(log, e.label, e.state, e.id, e.loop);
}
void WriteDiagnostics(FILE* log) {
    if (!installed) return;
    LONG endSum = 0;
    for (LONG e : ends) endSum += e;
    const LONG sig = opens * 3 + refusals * 5 + closesMoved * 7 + closesCancelled * 11 + closesBlocked * 13 + closesEmpty * 17 + picks * 19 + plays * 23 + playRefused * 29 +
                     notResident * 31 + playFailed * 37 + overrides * 41 + endSum * 43 + sent * 47 + received * 53 + replicated * 59 + missing * 61 + fallbackPlays * 67 +
                     botJoins * 71 + botPlays * 73 + botEnds * 79 + tickFaults * 83 + faults * 89 + rejected * 97 + remoteTimeouts * 101 + residencyChecks * 103 + idleHeldFrames * 107 +
                     foreignCalls * 109;
    static LONG last = -1;
    if (sig == last) return;
    last = sig;
    std::fprintf(log, "emotes wheel opens=%ld refused=%ld closed moved=%ld cancelled=%ld blocked=%ld empty=%ld picks=%ld frames=%ld | plays=%ld refused=%ld not_resident=%ld "
                      "failed=%ld overrides=%ld replays=%ld replay_failed=%ld enemy_scans=%ld residency_checks=%ld faults=%ld tick_faults=%ld | idle guard %s "
                      "held=%ld frames, trace %s foreign_set_animation=%ld guarded_now=%d, head tracking hooks %d/3 refused=%ld, guns hidden=%ld shown=%ld show_skipped=%ld, wheel mouse by DirectInput motion %ld frames\n",
                 opens, refusals, closesMoved, closesCancelled, closesBlocked, closesEmpty, picks, InterlockedCompareExchange(&overlay::wheelFrames, 0, 0), plays, playRefused,
                 notResident, playFailed, overrides, replays, replayFailed, enemyScans, residencyChecks, faults, tickFaults, idleGuardOn ? "on" : "off", idleHeldFrames,
                 traceOn ? "on" : "off", foreignCalls, guards.count, headTrackHooks, headTrackRefused, gunsHidden, gunsShown, gunsShowSkipped, wheelMotionFrames);
    std::fprintf(log, "emotes favourites=%d pages=%d toggles=%ld | formation %s walks=%ld glides=%ld arrived=%ld put_on_spot=%ld spots_refused=%ld aims_aligned=%ld changes=%ld | wheel file saves=%ld\n",
                 favorites.count, favoritePages, favToggles, cf::Name(formation), formationWalks, formationGlides, formationArrived, formationPlaced, formationSpotsRefused,
                 formationAimAligned,
                 formationChanges, wheelSaves);
    std::fprintf(log, "emotes ends");
    for (int i = 1; i < static_cast<int>(End::Count); ++i) std::fprintf(log, " %s=%ld", coop_emotes::EndName(static_cast<End>(i)), ends[i]);
    std::fprintf(log, " | bot ends");
    for (int i = 1; i < static_cast<int>(End::Count); ++i) std::fprintf(log, " %s=%ld", coop_emotes::EndName(static_cast<End>(i)), botEndsBy[i]);
    std::fprintf(log, " | net sent=%ld received=%ld relayed=%ld duplicates=%ld rejected=%ld ignored_off=%ld replicated=%ld missing=%ld fallback plays=%ld refused=%ld "
                      "releases=%ld timeouts=%ld ghost_gone=%ld | bots joins=%ld skips=%ld plays=%ld refused=%ld ends=%ld frozen_frames=%ld\n",
                 sent, received, relayed, duplicates, rejected, ignoredOff, replicated, missing, fallbackPlays, fallbackRefused, fallbackReleases, remoteTimeouts, remoteGone,
                 botJoins, botSkips, botPlays, botRefused, botEnds, bot::emoteFrozenFrames);
    emote_audio::WriteDiagnostics(log);
}
}  // namespace emotes
