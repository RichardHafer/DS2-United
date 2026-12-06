// Dead Space 2 United by Richard Hafer.
// Scripts that name an authored enemy reach its replacement (decisions in script_links.h).
//
// A replacement is built from the donor's record: it carries the donor's GUID, the
// donor's entity group and the donor's attribute blocks. The level reaches the
// authored enemy three ways, and each is handled here instead of locking the source:
//
// By GUID. SimManager::FindBase (0x00776CA0, thiscall(guid*, after), ret 8) asks the
// record table (0x00776310) for the record and returns its first live instance
// (record+0x40, then the record chain at +0x38). The source's record is loaded but has
// no instance, so the loop at 0x00776D40 runs off the chain with eax 0. There the
// answer becomes our replacement for two callers: ScriptedSequenceSM taking its actor
// (0x00EB82A0, CMD_SetScriptedSequenceTarget at attributes+0x60, call 0x00EB82F0) and
// MultiRemoveTarget::HandleEvents (0x007E5E50, first lookup 0x007E5F05; the walk with
// `after` at 0x007E5F28 finds nothing past it). After each removal slot (0x007E5F33,
// esi = the slot's GUID) the extras of that source are deleted the same way the
// engine deletes (0x00756900 pending check, Base::Delete 0x007568B0).
//
// By group. Entity::SpawnInit adds the entity to attributes+0x10 (0x007D4B68,
// GroupManager [0x02050E18] AddToGroupByGroupID 0x007A8030 thiscall(entity, id) ret 8),
// so a replacement sat in the donor's group (balcony_slashers, group_anticamp) and not
// the source's (slasher_crashcar_1_group, pack_boy_curtain_N, hunter_end). The donor's
// group is left (RemoveFromGroupByGroupID 0x007A8130) and the source's joined. A
// membership is one bit per group at entity+0x150 (a dump: Isaac in group 22, bit 22).
//
// By message. A death message is decided per actor at the dispatch: the dying member
// of that hash is found (health 0 or dead table); an authored arrival passes, a copy is
// swallowed. Message fields the donor sends from its own level (OnSleep, PostInfection,
// MSG_ONAWARE, stasis thresholds, dismember and zone health) are cleared when the source
// does not carry the same value.
namespace script_links {
using namespace ds2_links;
bool enabled = true;        // [DS2Randomizer] ScriptLinks
bool attribution = true;    // [DS2Randomizer] KillAttribution
bool retireExtras = true;   // [DS2Randomizer] HangingFightRetireExtras
bool allCallers = false;    // [DS2Randomizer] ScriptGuidRedirectAllCallers (experimental)
unsigned fallbackSeconds = 90;   // [DS2Randomizer] HangingFightFallbackSeconds, 0 = the game's 240 s
bool installed = false, findHooked = false, removeHooked = false, groupsReady = false, deleteReady = false;

constexpr uint32_t kFindLoopRva = 0x376D40;          // mov ecx,[ecx+38h] / test ecx,ecx / je miss
constexpr uint32_t kFindBaseRva = 0x376CA0;
constexpr uint32_t kSequenceCallRva = 0xAB82F0, kRemoveCallRva = 0x3E5F05, kRemoveWalkRva = 0x3E5F28, kSequenceWalkRva = 0xAB838D;
constexpr uint32_t kRemoveSlotDoneRva = 0x3E5F33;     // add esi,10h / cmp esi,[esp+14h] / jne
constexpr uint32_t kPendingDeleteRva = 0x356900, kBaseDeleteRva = 0x3568B0, kPendingListRva = 0x1C4CDA4;
constexpr uint32_t kGroupManagerRva = 0x1C50E18, kAddToGroupRva = 0x3A8030, kRemoveFromGroupRva = 0x3A8130;
constexpr uint32_t kEntityGuid = 0x24, kEntityAttributes = 0x0C, kEntityGroup = 0x10, kGroupBits = 0x150;
constexpr uint32_t kHealthCurrent = 0xE8, kSimMsRva = 0x1C4D3C0;
safetyhook::MidHook findHook, removeHook, sequenceWalkHook, removeWalkHook;
volatile LONG walksEnded = 0;

constexpr uint32_t kHangingStart = NameHash("mm_start_hanging_combat");
constexpr uint32_t kHangingReveal = NameHash("mm_hanging_brute_reveal_start");
constexpr uint32_t kHangingDone = NameHash("mm_hanging_combat_done");
constexpr uint32_t kHangingKill = NameHash("var_op_incr_hanging_npc_killed");
constexpr uint32_t kGameFallbackSeconds = 240;   // MultiManager 30CA7DD8-61A5D7AD Delay9

// Message fields a donor sends; descriptor 0 = the entity's own attributes (any NPC class).
struct LeakField { const char* name; uint32_t descriptorRva, offset; bool entity; };
constexpr LeakField kLeakFields[] = {
    {"CMD_SetOnSleepMessage", 0, 0x84, true},
    {"CMD_SetPostInfectionMsgName", 0x1CA84D0, 0x154, true},   // Infector only
    {"MSG_ONAWARE", 0x1CA4D98, 0x2C, false},                   // AwarenessComponent
    {"MSG_BelowThreshold0", 0x1CA4028, 0x0C, false},           // StasisComponent
    {"MSG_AboveThreshold0", 0x1CA4028, 0x18, false},
    {"MSG_BelowThreshold1", 0x1CA4028, 0x28, false},
    {"CMD_DismemberMessage", 0x1CA4208, 0x9C, false},          // DismemberableHealthComponent
    {"CMD_SetZoneHealthModifedMsg", 0x1CA4208, 0xBC, false},
};
// Every class whose attributes carry CMD_SetOnSleepMessage at +0x84 (field 0x020AA230).
constexpr uint32_t kNpcClassRvas[] = {
    0x1CA7BC8, 0x1CA7CE0, 0x1CA7F78, 0x1CA8068, 0x1CA8280, 0x1CA84D0, 0x1CA8660, 0x1CA86B8, 0x1CA8760, 0x1CAAFA0,
    0x1CAB098, 0x1CB3188, 0x1CB34C8, 0x1CB35C0, 0x1CB37B0, 0x1CB3DE0, 0x1CB4230, 0x1CB4280, 0x1CB4488, 0x1CB4540,
    0x1CB4610, 0x1CB4718, 0x1CB4768, 0x1CB4830, 0x1CB4880, 0x1CB49B0, 0x1CB4A08, 0x1CB4AB8};

constexpr size_t kMembers = 256;
Member members[kMembers]{};
SRWLOCK registryLock = SRWLOCK_INIT;
volatile LONG deathBits[32]{}, sourceBits[32]{};   // never cleared; a hit only means "look"

volatile LONG registered = 0, registeredCopies = 0, registryFull = 0;
volatile LONG redirectSequence = 0, redirectRemoval = 0, redirectOther = 0, redirectEmpty = 0, otherCallerMisses = 0;
volatile LONG removalExtras = 0, removalReplacements = 0, removalNative = 0, removalFaults = 0;
volatile LONG groupJoined = 0, groupLeft = 0, groupSame = 0, groupLayout = 0, groupFaults = 0;
volatile LONG leakCleared[std::size(kLeakFields)]{};
volatile LONG leakKeptHome = 0, leakShared = 0, leakFaults = 0;
volatile LONG attributedPass = 0, attributedSwallow = 0, unattributed = 0;
volatile LONG hangingArmed = 0, hangingFired = 0, hangingEnded = 0, hangingRetired = 0, hangingDropped = 0, hangingKills = 0, hangingKillsSwallowed = 0;

struct OtherCaller { uint32_t ret; LONG count; };
OtherCaller otherCallers[16]{};
SRWLOCK otherLock = SRWLOCK_INIT;

// Lines for the log; the worker writes them with the diagnostics.
constexpr unsigned kLines = 64, kLineSize = 240;
constexpr LONG kLineBudget = 400;
char lines[kLines][kLineSize];
unsigned lineHead = 0, lineCount = 0;
SRWLOCK lineLock = SRWLOCK_INIT;
volatile LONG linesWritten = 0, linesLost = 0;
void Note(const char* format, ...) {
    if (InterlockedIncrement(&linesWritten) > kLineBudget) { InterlockedIncrement(&linesLost); return; }
    char text[kLineSize];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    AcquireSRWLockExclusive(&lineLock);
    if (lineCount == kLines) { lineHead = (lineHead + 1) % kLines; --lineCount; InterlockedIncrement(&linesLost); }
    std::memcpy(lines[(lineHead + lineCount) % kLines], text, sizeof(text));
    ++lineCount;
    ReleaseSRWLockExclusive(&lineLock);
}
// A capped line per category, so one busy room cannot use the session's budget.
bool Allow(volatile LONG& counter, LONG cap) { return InterlockedIncrement(&counter) <= cap; }
volatile LONG lineRedirect = 0, lineRemoval = 0, lineGroup = 0, lineLeak = 0, lineDeath = 0, lineHanging = 0;

void SetBit(volatile LONG* bits, uint32_t key) { InterlockedOr(&bits[(key >> 5) & 31], static_cast<LONG>(1u << (key & 31))); }
bool HasBit(const volatile LONG* bits, uint32_t key) { return (static_cast<uint32_t>(bits[(key >> 5) & 31]) >> (key & 31)) & 1u; }
uint32_t SourceKey(const uint32_t* g) { return g[0] ^ g[1] ^ g[2] ^ g[3]; }

const char* FamilyOf(const uint32_t* guid) {
    Guid g{guid[0], guid[1], guid[2], guid[3]};
    const auto found = std::lower_bound(pool.begin(), pool.end(), g, [](const auto& r, const Guid& x) { return r.guid < x; });
    return found != pool.end() && found->guid == g ? found->family.c_str() : "?";
}

LONG Generation() { return InterlockedCompareExchange(&hordeGeneration, 0, 0); }
// Game time, still in the pause menu (the MultiManager delays run on it).
uint32_t GameMs() {
    uint32_t ms = 0;
    return Read(base + kSimMsRva, &ms, 4) ? ms : GetTickCount();
}
bool SameObject(const Member& m) {
    uint32_t vtable = 0, guid[4]{};
    return m.actor && m.generation == Generation() && Read(m.actor, &vtable, 4) && vtable == m.vtable &&
           Read(m.actor + kEntityGuid, guid, 16) && SameGuid(guid, m.self);
}
uint32_t HealthComponent(uint32_t actor) {
    const uint32_t health = static_cast<uint32_t>(base + ds2_watchdog_runtime::kHealthVtableRva);
    const uint32_t dismemberable = static_cast<uint32_t>(base + ds2_watchdog_runtime::kDismemberableVtableRva);
    uint32_t found = 0;
    ds2_watchdog_runtime::ForEachOwnedObject(actor, [&](uint32_t component, uint32_t vtable) {
        if (vtable != health && vtable != dismemberable) return true;
        found = component;
        return false;
    });
    return found;
}
bool Dying(const Member& m) {
    uint32_t owner = 0;
    float health = 1.0f;
    if (m.health && Read(m.health + 0x10, &owner, 4) && owner == m.actor && Read(m.health + kHealthCurrent, &health, 4) && health <= 0.0f) return true;
    bool dead = false;
    auto reader = [](uint32_t address, void* out, size_t size) { return Read(address, out, size); };
    ds2_watchdog_runtime::ForEachMachine(m.actor, reader, [&](uint32_t sm) {
        uint32_t id = 0;
        if (Read(sm + ds2::watchdog::machine::kTableId, &id, 4) && id == ds2::watchdog::machine::kDeadTable) dead = true;
    });
    return dead;
}
__declspec(noinline) bool PendingDelete(uint32_t actor) {
    __try {
        return reinterpret_cast<bool(__thiscall*)(uint32_t)>(base + kPendingDeleteRva)(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}
__declspec(noinline) bool DeleteRaw(uint32_t actor) {
    __try {
        reinterpret_cast<void(__cdecl*)(uint32_t)>(base + kBaseDeleteRva)(actor);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
Live LiveOf(const Member& m, bool checkPending) {
    Live l;
    l.valid = SameObject(m);
    if (!l.valid) return l;
    l.pending = checkPending && deleteReady && PendingDelete(m.actor);
    l.dying = Dying(m);
    return l;
}

// ---------------------------------------------------------------- registry

// Game thread, from OnCreated for every new actor: an older member at the same address
// is gone (the heap hands the address of a dead replacement to the next spawn of its donor).
void ForgetAddress(uint32_t actor) {
    if (!enabled || !actor) return;
    AcquireSRWLockExclusive(&registryLock);
    for (auto& m : members)
        if (m.actor == actor) m = Member{};
    ReleaseSRWLockExclusive(&registryLock);
}

// Game thread, from OnCreated: an arrival of an authored FuncSpawn target.
void NoteArrival(uint32_t actor, const Guid& source, uint32_t deathHash, bool replaced, bool copy) {
    if (!enabled || !actor || source == Guid{}) return;
    Member m;
    m.actor = actor;
    m.generation = Generation();
    if (!Read(actor, &m.vtable, 4) || !Read(actor + kEntityGuid, m.self, 16)) return;
    std::memcpy(m.source, source.data(), 16);
    m.deathHash = deathHash;
    m.replaced = replaced && !SameGuid(m.self, m.source);
    if (!deathHash && !m.replaced) return;   // nothing to redirect, nothing to count
    m.kind = copy ? Kind::Copy : Kind::Primary;
    m.born = GetTickCount();
    m.health = HealthComponent(actor);
    AcquireSRWLockExclusive(&registryLock);
    size_t slot = kMembers, oldest = 0;
    for (size_t i = 0; i < kMembers && slot == kMembers; ++i)
        if (!members[i].actor) slot = i;
    if (slot == kMembers) {
        // a slot whose actor is gone, else the oldest
        for (size_t i = 0; i < kMembers; ++i) {
            if (!SameObject(members[i])) { slot = i; break; }
            if (static_cast<LONG>(members[i].born - members[oldest].born) < 0) oldest = i;
        }
        if (slot == kMembers) { slot = oldest; InterlockedIncrement(&registryFull); }
    }
    members[slot] = m;
    ReleaseSRWLockExclusive(&registryLock);
    if (deathHash) SetBit(deathBits, deathHash);
    if (m.replaced) SetBit(sourceBits, SourceKey(m.source));
    InterlockedIncrement(copy ? &registeredCopies : &registered);
}

// ---------------------------------------------------------------- GUID lookups

void NoteOtherCaller(uint32_t ret) {
    InterlockedIncrement(&otherCallerMisses);
    AcquireSRWLockExclusive(&otherLock);
    for (auto& c : otherCallers) {
        if (c.ret == ret) { ++c.count; ReleaseSRWLockExclusive(&otherLock); return; }
        if (!c.ret) { c = OtherCaller{ret, 1}; ReleaseSRWLockExclusive(&otherLock); return; }
    }
    ReleaseSRWLockExclusive(&otherLock);
}

// 0x00776D40, every step of FindBase's record chain with no live instance so far.
// The step that runs off the chain is the miss; eax is the answer.
void OnFindStep(SafetyHookContext& ctx) {
    const uint32_t record = static_cast<uint32_t>(ctx.ecx);
    if (!record || *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(record) + 0x38)) return;
    const auto* guid = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(ctx.esi));
    if (!guid || !HasBit(sourceBits, SourceKey(guid))) return;
    const uint32_t ret = *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(ctx.esp) + 8);
    const bool sequence = ret == base + kSequenceCallRva + 5, removal = ret == base + kRemoveCallRva + 5;
    if (!sequence && !removal && !allCallers) {
        bool known = false;
        AcquireSRWLockShared(&registryLock);
        for (const auto& m : members) if (m.actor && m.replaced && !m.removed && SameGuid(m.source, guid)) { known = true; break; }
        ReleaseSRWLockShared(&registryLock);
        if (known) NoteOtherCaller(ret);
        return;
    }
    Member chosen{};
    AcquireSRWLockShared(&registryLock);
    const int pick = PickRedirect(members, kMembers, guid, [](const Member& m) { return LiveOf(m, true); });
    if (pick >= 0) chosen = members[pick];
    ReleaseSRWLockShared(&registryLock);
    if (pick < 0) { InterlockedIncrement(&redirectEmpty); return; }
    ctx.eax = chosen.actor;
    InterlockedIncrement(sequence ? &redirectSequence : removal ? &redirectRemoval : &redirectOther);
    // A sequence's GUID sits at attributes+0x60: its name hash at +0, settings flags at +0x74.
    uint32_t sequenceName = 0, sequenceFlags = 0;
    if (sequence) {
        Read(reinterpret_cast<uintptr_t>(guid) - 0x60, &sequenceName, 4);
        Read(reinterpret_cast<uintptr_t>(guid) - 0x60 + 0x74, &sequenceFlags, 4);
    }
    if (Allow(lineRedirect, 80))
        Note("script_links redirect %s %08X flags %08X: source %08X-%08X-%08X-%08X (%s) -> actor %08X %08X-%08X-%08X-%08X (%s, %s)",
             sequence ? "sequence" : removal ? "removal" : "other", sequenceName, sequenceFlags, guid[0], guid[1], guid[2], guid[3], FamilyOf(guid), chosen.actor,
             chosen.self[0], chosen.self[1], chosen.self[2], chosen.self[3], FamilyOf(chosen.self), chosen.kind == Kind::Primary ? "replacement" : "extra");
}

// The callers' walk after the first answer, FindBase(guid, previous) at 0x00EB838D and
// 0x007E5F28. FindBase steps to previous+0x54 (the next instance of previous's record) and
// loops on that entry until its GUID matches (0x00776CF5 has no step). An answer of ours
// carries its donor's GUID, so with an older instance of the donor's record alive (another
// replacement or the donor itself) the walk never ended. After such an answer the walk
// starts at an empty entry and ends at once.
uint32_t chainEnd[0x60 / 4]{};
void OnWalkCall(SafetyHookContext& ctx) {
    auto* args = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(ctx.esp));   // guid*, previous
    uint32_t guid[4]{}, mine[4]{};
    if (!args[1] || !Read(args[0], guid, 16) || !Read(args[1] + kEntityGuid, mine, 16) || SameGuid(guid, mine)) return;
    args[1] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(chainEnd));
    InterlockedIncrement(&walksEnded);
}

// After a removal slot, the source's other arrivals go too. Engine deleted ones (the
// redirected replacement, unreplaced copies) are only marked.
struct Taken { uint32_t actor, deathHash; Kind kind; bool attributed, deleteIt; };
void RemoveMembers(const uint32_t* guid, const char* why) {
    Taken taken[48];
    size_t count = 0;
    AcquireSRWLockExclusive(&registryLock);
    for (auto& m : members) {
        if (!m.actor || m.removed || !SameGuid(m.source, guid) || count == std::size(taken)) continue;
        if (!SameObject(m)) continue;
        const bool pending = PendingDelete(m.actor);
        if (!pending && !m.replaced) continue;   // still standing under its own GUID: the engine's walk had its chance
        m.removed = true;
        taken[count++] = Taken{m.actor, m.deathHash, m.kind, m.attributed, !pending};
    }
    ReleaseSRWLockExclusive(&registryLock);
    unsigned deleted = 0, marked = 0;
    for (size_t i = 0; i < count; ++i) {
        const auto& t = taken[i];
        ds2_watchdog_runtime::ForgetActor(t.actor);
        // a removed member never dies: its share of the pass/swallow budget goes with it
        if (t.deathHash && !t.attributed) SettleHordeSilence(t.deathHash, t.kind == Kind::Copy);
        if (!t.deleteIt) { ++marked; InterlockedIncrement(&removalNative); continue; }
        if (DeleteRaw(t.actor)) {
            ++deleted;
            InterlockedIncrement(t.kind == Kind::Copy ? &removalExtras : &removalReplacements);
        } else {
            InterlockedIncrement(&removalFaults);
        }
    }
    if ((deleted || marked) && Allow(lineRemoval, 60))
        Note("script_links %s: source %08X-%08X-%08X-%08X (%s): deleted %u of ours, %u already going (engine removal or redirect)",
             why, guid[0], guid[1], guid[2], guid[3], FamilyOf(guid), deleted, marked);
}

// 0x007E5F33, MultiRemoveTarget::HandleEvents after one GUID slot; esi is the slot.
void OnRemoveSlotDone(SafetyHookContext& ctx) {
    const auto* guid = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(ctx.esi));
    if (!guid || !(guid[0] | guid[1] | guid[2] | guid[3]) || !HasBit(sourceBits, SourceKey(guid))) return;
    RemoveMembers(guid, "MultiRemoveTarget");
}

// ---------------------------------------------------------------- group and donor fields

__declspec(noinline) uint32_t GroupCall(uint32_t rva, uint32_t manager, uint32_t actor, uint32_t group) {
    __try {
        return reinterpret_cast<uint32_t(__thiscall*)(uint32_t, uint32_t, uint32_t)>(base + rva)(manager, actor, group);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedIncrement(&groupFaults);
        return 0xFFFFFFFFu;
    }
}
uint64_t GroupBitsOf(uint32_t actor) {
    uint64_t bits = 0;
    Read(actor + kGroupBits, &bits, 8);
    return bits;
}

void FixGroup(uint32_t actor, uint32_t sourceAttributes, uint32_t donorAttributes, const Guid& source) {
    uint32_t data = 0, donorGroup = 0, sourceGroup = 0;
    if (!Read(actor + kEntityAttributes, &data, 4) || !data || !donorAttributes || data != donorAttributes + ds2::kAttributesBias ||
        !sourceAttributes || !Read(data + kEntityGroup, &donorGroup, 4) ||
        !Read(sourceAttributes + ds2::kAttributesBias + kEntityGroup, &sourceGroup, 4)) {
        InterlockedIncrement(&groupLayout);
        return;
    }
    const GroupFix fix = DecideGroup(donorGroup, sourceGroup);
    if (!fix.leave && !fix.join) { InterlockedIncrement(&groupSame); return; }
    uint32_t manager = 0;
    if (!Read(base + kGroupManagerRva, &manager, 4) || !manager) { InterlockedIncrement(&groupFaults); return; }
    const uint64_t before = GroupBitsOf(actor);
    if (fix.leave) { GroupCall(kRemoveFromGroupRva, manager, actor, donorGroup); InterlockedIncrement(&groupLeft); }
    uint32_t handle = 0xFFFFFFFFu;
    if (fix.join) {
        // AddToGroupByGroupID returns the group's id (entry +0), -1 when it failed
        handle = GroupCall(kAddToGroupRva, manager, actor, sourceGroup);
        InterlockedIncrement(handle != 0xFFFFFFFFu ? &groupJoined : &groupFaults);
    }
    const uint64_t after = GroupBitsOf(actor);
    if (Allow(lineGroup, 60))
        Note("script_links group: actor %08X for source %08X-%08X (%s): donor group %08X %s, source group %08X %s (returned %08X) bits %08X%08X -> %08X%08X",
             actor, source[0], source[1], FamilyOf(source.data()), donorGroup, fix.leave ? "left" : "none", sourceGroup,
             fix.join ? (handle != 0xFFFFFFFFu ? "joined" : "JOIN FAILED") : "none", handle,
             static_cast<unsigned>(before >> 32), static_cast<unsigned>(before), static_cast<unsigned>(after >> 32), static_cast<unsigned>(after));
}

bool NpcClass(uint32_t descriptor) {
    for (const auto rva : kNpcClassRvas) if (descriptor == base + rva) return true;
    return false;
}
// The address of `field` in the actor (0 when it has no such field) and its value.
uint32_t DonorField(uint32_t actor, const LeakField& field, const uint32_t* componentData, size_t componentCount) {
    if (field.entity) {
        uint32_t data = 0, descriptor = 0;
        if (!Read(actor + kEntityAttributes, &data, 4) || data <= ds2::kAttributesBias || !Read(data - ds2::kAttributesBias, &descriptor, 4)) return 0;
        if (field.descriptorRva ? descriptor != base + field.descriptorRva : !NpcClass(descriptor)) return 0;
        return data + field.offset;
    }
    uint32_t target = 0;
    unsigned matches = 0;
    for (size_t i = 0; i < componentCount; ++i) {
        uint32_t descriptor = 0;
        if (!Read(componentData[i] - ds2::kAttributesBias, &descriptor, 4) || descriptor != base + field.descriptorRva) continue;
        target = componentData[i] + field.offset;
        ++matches;
    }
    return matches == 1 ? target : 0;
}
// The source's value of `field`; false when it cannot be told.
bool SourceField(uint32_t attributes, uint32_t components, const LeakField& field, uint32_t& value) {
    value = 0;
    if (!attributes) return true;   // no source (survival): nothing of the donor's level belongs here
    if (field.entity) {
        uint32_t descriptor = 0;
        if (!Read(attributes, &descriptor, 4)) return false;
        if (field.descriptorRva ? descriptor != base + field.descriptorRva : !NpcClass(descriptor)) return true;
        return Read(attributes + ds2::kAttributesBias + field.offset, &value, 4);
    }
    auto reader = [](uint32_t address, void* out, size_t size) { return Read(address, out, size); };
    ds2::native::ComponentListCopy list{};
    ds2::native::SpawningEntry entry{};
    const auto result = ds2::native::inspectComponents(components, static_cast<uint32_t>(base + field.descriptorRva), reader, list, entry);
    if (result == ds2::native::RebindResult::MissingSpawning) return true;
    if (result != ds2::native::RebindResult::Ready) return false;
    return Read(entry.header + ds2::kAttributesBias + field.offset, &value, 4);
}

void SanitizeFields(uint32_t actor, uint32_t sourceAttributes, uint32_t sourceComponents, const Guid& source, const char* donorFamily) {
    uint32_t componentData[64]{};
    size_t componentCount = 0;
    ds2_watchdog_runtime::ForEachComponent(actor, [&](uint32_t component) {
        uint32_t data = 0;
        if (componentCount < std::size(componentData) && Read(component + ds2::kComponentAttributes, &data, 4) && data > ds2::kAttributesBias)
            componentData[componentCount++] = data;
    });
    for (size_t f = 0; f < std::size(kLeakFields); ++f) {
        const auto& field = kLeakFields[f];
        const uint32_t target = DonorField(actor, field, componentData, componentCount);
        uint32_t donorValue = 0, sourceValue = 0;
        if (!target || !Read(target, &donorValue, 4) || !donorValue) continue;
        if (!SourceField(sourceAttributes, sourceComponents, field, sourceValue)) { InterlockedIncrement(&leakFaults); continue; }
        if (!LeakToClear(donorValue, sourceValue)) { InterlockedIncrement(&leakKeptHome); continue; }
        // The field sits in the attribute block every actor of this donor shares and is read
        // when the message is sent: with another holder alive (the donor at home, a second
        // replacement whose source carries it) a clear would silence that one too.
        uint16_t holders = 0;
        if (!Read(target + ds2::kOwnerCountOffset, &holders, 2) || holders > 1) {
            InterlockedIncrement(&leakShared);
            if (Allow(lineLeak, 60))
                Note("script_links donor field: %s %08X kept on actor %08X (%s), the block has %u holders", field.name, donorValue, actor, donorFamily,
                     static_cast<unsigned>(holders));
            continue;
        }
        // Zero is the value the engine's release checks for; the donor's reference stays
        // counted (one leaked reference, never an unbalanced release).
        const uint32_t zero = 0;
        if (!WriteBytes(target, &zero, 4)) { InterlockedIncrement(&leakFaults); continue; }
        InterlockedIncrement(&leakCleared[f]);
        if (Allow(lineLeak, 60))
            Note("script_links donor field: %s %08X cleared on actor %08X (%s) for source %08X-%08X (%s carries %08X)", field.name, donorValue, actor, donorFamily,
                 source[0], source[1], sourceAttributes ? FamilyOf(source.data()) : "survival", sourceValue);
    }
}

// Game thread, from OnCreated, for a replacement (its donor record is in the pool).
void FixReplacement(uint32_t actor, const Guid& source, bool haveSource, uint32_t sourceAttributes, uint32_t sourceComponents,
                    uint32_t donorAttributes, const char* donorFamily) {
    if (!enabled || !actor) return;
    if (haveSource && groupsReady) FixGroup(actor, sourceAttributes, donorAttributes, source);
    SanitizeFields(actor, haveSource ? sourceAttributes : 0, haveSource ? sourceComponents : 0, source, donorFamily);
}

// ---------------------------------------------------------------- deaths and the hanging fight

std::mutex fightLock;
Fallback fallback;
volatile LONG retireRequest = 0;   // the hanging fight is over: its extras go
uint32_t retiredHash = 0;
LONG retiredGeneration = -1;
thread_local int lastVerdict = 0;

// Game thread, from the dispatch hook, before the pass/swallow budget is asked.
// 0 no opinion, 1 pass, 2 swallow.
int OnDispatch(uint32_t hash) {
    lastVerdict = 0;
    if (!enabled) return 0;
    if (hash == kHangingStart || hash == kHangingReveal || hash == kHangingDone) {
        const LONG generation = InterlockedCompareExchange(&hordeGeneration, 0, 0);
        std::lock_guard<std::mutex> guard(fightLock);
        if (hash == kHangingStart) {
            // a restart of the fight in the same level: its new extras are not late ones of the last
            InterlockedExchange(&retireRequest, 0);
            retiredHash = 0;
            ArmFallback(fallback, GameMs(), generation);
            InterlockedIncrement(&hangingArmed);
            if (Allow(lineHanging, 40))
                Note("script_links hanging fight started: the Brute reveal comes after 7 counted kills or at the latest after %u s (game default %u s)",
                     fallbackSeconds ? fallbackSeconds : kGameFallbackSeconds, kGameFallbackSeconds);
        } else {
            if (fallback.armed && !fallback.revealSeen && hash == kHangingDone) {
                InterlockedIncrement(&hangingEnded);
                if (Allow(lineHanging, 40))
                    Note("script_links hanging fight done by kills after %lu s (counted %ld, swallowed %ld)",
                         static_cast<unsigned long>((GameMs() - fallback.startedAt) / 1000), InterlockedCompareExchange(&hangingKills, 0, 0),
                         InterlockedCompareExchange(&hangingKillsSwallowed, 0, 0));
            }
            if (hash == kHangingReveal) fallback.revealSeen = true;
            if (retireExtras && !CoopClient()) InterlockedExchange(&retireRequest, 1);
        }
    }
    if (!attribution || !HasBit(deathBits, hash)) return 0;
    Member chosen{};
    AcquireSRWLockExclusive(&registryLock);
    const int pick = PickDeath(members, kMembers, hash, [](const Member& m) { return LiveOf(m, false); });
    if (pick >= 0) { members[pick].attributed = true; chosen = members[pick]; }
    ReleaseSRWLockExclusive(&registryLock);
    if (pick < 0) { InterlockedIncrement(&unattributed); return 0; }
    const Verdict verdict = VerdictFor(chosen);
    InterlockedIncrement(verdict == Verdict::Pass ? &attributedPass : &attributedSwallow);
    lastVerdict = verdict == Verdict::Pass ? 1 : 2;
    if (Allow(lineDeath, 60))
        Note("script_links death %08X from actor %08X (%s of source %08X-%08X %s): %s", hash, chosen.actor, chosen.kind == Kind::Primary ? "authored" : "extra",
             chosen.source[0], chosen.source[1], FamilyOf(chosen.source), verdict == Verdict::Pass ? "counted" : "swallowed");
    return lastVerdict;
}

// After the dispatch decided (game thread).
void Delivered(uint32_t hash, bool delivered) {
    if (hash != kHangingKill) return;
    const LONG n = InterlockedIncrement(delivered ? &hangingKills : &hangingKillsSwallowed);
    if (Allow(lineHanging, 40))
        Note("script_links hanging kill message %s (%s), counted so far %ld", delivered ? "counted" : "swallowed",
             lastVerdict == 1 ? "authored arrival died" : lastVerdict == 2 ? "an extra died" : "budget, sender unknown",
             delivered ? n : InterlockedCompareExchange(&hangingKills, 0, 0));
}

// The fight's extras that are still up: deleted, never killed, so nothing is counted.
void RetireCopies(uint32_t hash, const char* why) {
    Taken taken[48];
    size_t count = 0;
    AcquireSRWLockExclusive(&registryLock);
    for (auto& m : members) {
        if (!m.actor || m.removed || m.attributed || m.kind != Kind::Copy || m.deathHash != hash || count == std::size(taken)) continue;
        const Live l = LiveOf(m, true);
        if (!l.valid || l.pending || l.dying) continue;
        m.removed = true;
        taken[count++] = Taken{m.actor, m.deathHash, m.kind, false, true};
    }
    ReleaseSRWLockExclusive(&registryLock);
    unsigned deleted = 0;
    for (size_t i = 0; i < count; ++i) {
        ds2_watchdog_runtime::ForgetActor(taken[i].actor);
        SettleHordeSilence(hash, true);
        if (DeleteRaw(taken[i].actor)) ++deleted;
        else InterlockedIncrement(&removalFaults);
    }
    InterlockedExchangeAdd(&hangingRetired, static_cast<LONG>(deleted));
    if (deleted && Allow(lineHanging, 40)) Note("script_links hanging fight %s: %u extras still up removed", why, deleted);
}

// Game thread work (DrainDeferredRepeats).
void GameThread() {
    if (!enabled || !deleteReady) return;
    const LONG generation = InterlockedCompareExchange(&hordeGeneration, 0, 0);
    if (InterlockedExchange(&retireRequest, 0)) {
        retiredHash = kHangingKill;
        retiredGeneration = generation;
        const unsigned dropped = DropDeferredRepeats(kHangingKill);
        InterlockedExchangeAdd(&hangingDropped, static_cast<LONG>(dropped));
        if (dropped && Allow(lineHanging, 40)) Note("script_links hanging fight over: %u queued vent repeats dropped", dropped);
        RetireCopies(kHangingKill, "over");
    } else if (retiredHash && retiredGeneration == generation) {
        // a copy that came out of a vent after the end (checked twice a second)
        static DWORD lastSweep = 0;
        if (GetTickCount() - lastSweep >= 500) { lastSweep = GetTickCount(); RetireCopies(retiredHash, "over (late extra)"); }
    }
    if (!fallbackSeconds || CoopClient()) return;
    bool fire = false;
    uint32_t elapsed = 0;
    {
        std::lock_guard<std::mutex> guard(fightLock);
        const uint32_t now = GameMs();
        if (FallbackDue(fallback, now, fallbackSeconds * 1000u, generation)) {
            fallback.fired = true;
            fire = true;
            elapsed = (now - fallback.startedAt) / 1000u;
        }
    }
    if (!fire) return;
    auto reader = [](uint32_t address, void* out, size_t size) { return Read(address, out, size); };
    const bool registeredName = ds2::messageEntry(static_cast<uint32_t>(base), kHangingReveal, reader) != 0;
    const bool sent = registeredName && ds2_watchdog_runtime::DispatchMessage(base + ds2_watchdog_runtime::kSendMessageRva, kHangingReveal);
    if (sent) InterlockedIncrement(&hangingFired);
    Note("script_links hanging fight fallback after %u s: mm_hanging_brute_reveal_start %s (kills counted %ld of 7)", elapsed,
         sent ? "sent" : registeredName ? "FAILED" : "not registered, not sent", InterlockedCompareExchange(&hangingKills, 0, 0));
}

// ---------------------------------------------------------------- setup

void Load(const std::string& ini) {
    enabled = ConfigInt(ini, "DS2Randomizer", "ScriptLinks", 1, 0, 1) != 0;
    attribution = ConfigInt(ini, "DS2Randomizer", "KillAttribution", 1, 0, 1) != 0;
    retireExtras = ConfigInt(ini, "DS2Randomizer", "HangingFightRetireExtras", 1, 0, 1) != 0;
    allCallers = ConfigInt(ini, "DS2Randomizer", "ScriptGuidRedirectAllCallers", 0, 0, 1) != 0;
    fallbackSeconds = static_cast<unsigned>(ConfigInt(ini, "DS2Randomizer", "HangingFightFallbackSeconds", 90, 0, 600));
    if (fallbackSeconds >= kGameFallbackSeconds) fallbackSeconds = 0;   // the game's own comes first anyway
}
bool NeedsDispatch() { return enabled && (attribution || fallbackSeconds || retireExtras); }

bool CallsFindBase(uint32_t rva) {
    unsigned char op = 0;
    int32_t rel = 0;
    return Read(base + rva, &op, 1) && op == 0xE8 && Read(base + rva + 1, &rel, 4) &&
           base + rva + 5 + static_cast<uint32_t>(rel) == base + kFindBaseRva;
}

void Install(FILE* log) {
    if (!enabled) { std::fprintf(log, "script_links off ([DS2Randomizer] ScriptLinks=0)\n"); return; }
    // Base::Delete may already carry another hook on its first five bytes.
    static const unsigned char kDeleteTail[] = {0x8B, 0x06, 0x8B, 0x50, 0x08, 0x8B, 0xCE, 0xFF, 0xD2, 0x83, 0x3D};
    unsigned char del[16]{}, pending[5]{};
    uint32_t pendingList = 0;
    deleteReady = Read(base + kBaseDeleteRva, del, sizeof(del)) && (del[0] == 0x56 || del[0] == 0xE9) &&
                  std::memcmp(del + 5, kDeleteTail, sizeof(kDeleteTail)) == 0 &&
                  Read(base + kPendingDeleteRva, pending, 1) && pending[0] == 0x68 && Read(base + kPendingDeleteRva + 1, &pendingList, 4) &&
                  pendingList == base + kPendingListRva;
    // mov ecx,[ecx+38h] / test ecx,ecx / je +4A / mov eax,[ecx+40h] / test eax,eax / je -0E
    static const unsigned char kLoop[] = {0x8B, 0x49, 0x38, 0x85, 0xC9, 0x74, 0x4A, 0x8B, 0x41, 0x40, 0x85, 0xC0, 0x74, 0xF2};
    unsigned char loop[sizeof(kLoop)]{};
    const bool loopOk = Read(base + kFindLoopRva, loop, sizeof(loop)) && std::memcmp(loop, kLoop, sizeof(kLoop)) == 0;
    const bool callersOk = CallsFindBase(kSequenceCallRva) && CallsFindBase(kRemoveCallRva) && CallsFindBase(kRemoveWalkRva) &&
                           CallsFindBase(kSequenceWalkRva);
    if (loopOk && callersOk && deleteReady) {
        // no redirect without the walk guards: the walk after an answer of ours can spin forever
        sequenceWalkHook = safetyhook::create_mid(reinterpret_cast<void*>(base + kSequenceWalkRva), OnWalkCall);
        removeWalkHook = safetyhook::create_mid(reinterpret_cast<void*>(base + kRemoveWalkRva), OnWalkCall);
        if (sequenceWalkHook && removeWalkHook) {
            findHook = safetyhook::create_mid(reinterpret_cast<void*>(base + kFindLoopRva), OnFindStep);
            findHooked = static_cast<bool>(findHook);
        }
    }
    // add esi,10h / cmp esi,[esp+14h] / jne
    static const unsigned char kSlot[] = {0x83, 0xC6, 0x10, 0x3B, 0x74, 0x24, 0x14, 0x0F, 0x85};
    unsigned char slot[sizeof(kSlot)]{};
    if (deleteReady && Read(base + kRemoveSlotDoneRva, slot, sizeof(slot)) && std::memcmp(slot, kSlot, sizeof(kSlot)) == 0) {
        removeHook = safetyhook::create_mid(reinterpret_cast<void*>(base + kRemoveSlotDoneRva), OnRemoveSlotDone);
        removeHooked = static_cast<bool>(removeHook);
    }
    static const unsigned char kAdd[] = {0x8B, 0x54, 0x24, 0x08, 0x56, 0x83, 0xCE, 0xFF, 0x57, 0x8B, 0xF9, 0x83, 0xFA, 0xFF, 0x74, 0x16};
    static const unsigned char kRemove[] = {0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x83, 0xFF, 0xFF, 0x74, 0x34, 0x8B, 0x51, 0x04, 0x56};
    unsigned char add[sizeof(kAdd)]{}, rem[sizeof(kRemove)]{};
    groupsReady = Read(base + kAddToGroupRva, add, sizeof(add)) && std::memcmp(add, kAdd, sizeof(kAdd)) == 0 &&
                  Read(base + kRemoveFromGroupRva, rem, sizeof(rem)) && std::memcmp(rem, kRemove, sizeof(kRemove)) == 0;
    installed = true;
    std::fprintf(log, "script_links installed: guid_lookup=%s (FindBase miss %08X; callers sequence %08X removal %08X: %s) removal_extras=%s (%08X) "
                      "group_join=%s delete=%s kill_attribution=%d hanging_fallback_s=%u (game %u) hanging_retire_extras=%d all_callers=%d\n",
                 findHooked ? "hooked" : loopOk ? "HOOK FAILED" : "SIGNATURE MISMATCH", static_cast<unsigned>(base + kFindLoopRva),
                 static_cast<unsigned>(base + kSequenceCallRva), static_cast<unsigned>(base + kRemoveCallRva), callersOk ? "match" : "MISMATCH",
                 removeHooked ? "hooked" : "OFF", static_cast<unsigned>(base + kRemoveSlotDoneRva), groupsReady ? "ready" : "SIGNATURE MISMATCH",
                 deleteReady ? "ready" : "SIGNATURE MISMATCH", attribution ? 1 : 0, fallbackSeconds, kGameFallbackSeconds, retireExtras ? 1 : 0, allCallers ? 1 : 0);
}

void WriteDiagnostics(FILE* log) {
    if (!installed) return;
    {
        AcquireSRWLockExclusive(&lineLock);
        for (unsigned i = 0; i < lineCount; ++i) std::fprintf(log, "%s\n", lines[(lineHead + i) % kLines]);
        lineHead = lineCount = 0;
        ReleaseSRWLockExclusive(&lineLock);
    }
    static LONG last = -1;
    LONG cleared = 0;
    for (auto& c : leakCleared) cleared += InterlockedCompareExchange(&c, 0, 0);
    const LONG now = InterlockedCompareExchange(&registered, 0, 0) + InterlockedCompareExchange(&registeredCopies, 0, 0) +
                     InterlockedCompareExchange(&redirectSequence, 0, 0) + InterlockedCompareExchange(&redirectRemoval, 0, 0) +
                     InterlockedCompareExchange(&redirectEmpty, 0, 0) + InterlockedCompareExchange(&otherCallerMisses, 0, 0) +
                     InterlockedCompareExchange(&removalExtras, 0, 0) + InterlockedCompareExchange(&removalNative, 0, 0) +
                     InterlockedCompareExchange(&groupJoined, 0, 0) + InterlockedCompareExchange(&groupLeft, 0, 0) + cleared +
                     InterlockedCompareExchange(&attributedPass, 0, 0) + InterlockedCompareExchange(&attributedSwallow, 0, 0) +
                     InterlockedCompareExchange(&unattributed, 0, 0) + InterlockedCompareExchange(&hangingArmed, 0, 0) +
                     InterlockedCompareExchange(&hangingFired, 0, 0) + InterlockedCompareExchange(&hangingRetired, 0, 0) +
                     InterlockedCompareExchange(&walksEnded, 0, 0) + InterlockedCompareExchange(&leakShared, 0, 0);
    if (now == last) return;
    last = now;
    std::fprintf(log, "script_links registry authored=%ld extras=%ld full=%ld | redirect sequence=%ld removal=%ld other=%ld none_alive=%ld other_callers_missed=%ld "
                      "| removed extras=%ld replacements=%ld already_going=%ld faults=%ld\n",
                 InterlockedCompareExchange(&registered, 0, 0), InterlockedCompareExchange(&registeredCopies, 0, 0), InterlockedCompareExchange(&registryFull, 0, 0),
                 InterlockedCompareExchange(&redirectSequence, 0, 0), InterlockedCompareExchange(&redirectRemoval, 0, 0), InterlockedCompareExchange(&redirectOther, 0, 0),
                 InterlockedCompareExchange(&redirectEmpty, 0, 0), InterlockedCompareExchange(&otherCallerMisses, 0, 0),
                 InterlockedCompareExchange(&removalExtras, 0, 0), InterlockedCompareExchange(&removalReplacements, 0, 0),
                 InterlockedCompareExchange(&removalNative, 0, 0), InterlockedCompareExchange(&removalFaults, 0, 0));
    std::fprintf(log, "script_links groups joined=%ld left=%ld same=%ld layout_mismatch=%ld faults=%ld | donor fields cleared",
                 InterlockedCompareExchange(&groupJoined, 0, 0), InterlockedCompareExchange(&groupLeft, 0, 0), InterlockedCompareExchange(&groupSame, 0, 0),
                 InterlockedCompareExchange(&groupLayout, 0, 0), InterlockedCompareExchange(&groupFaults, 0, 0));
    for (size_t f = 0; f < std::size(kLeakFields); ++f)
        if (const LONG n = InterlockedCompareExchange(&leakCleared[f], 0, 0)) std::fprintf(log, " %s=%ld", kLeakFields[f].name, n);
    std::fprintf(log, " kept_home=%ld kept_shared=%ld faults=%ld | deaths counted=%ld swallowed=%ld unattributed=%ld (budget decides) | walks ended after our answer=%ld\n",
                 InterlockedCompareExchange(&leakKeptHome, 0, 0), InterlockedCompareExchange(&leakShared, 0, 0), InterlockedCompareExchange(&leakFaults, 0, 0),
                 InterlockedCompareExchange(&attributedPass, 0, 0), InterlockedCompareExchange(&attributedSwallow, 0, 0), InterlockedCompareExchange(&unattributed, 0, 0),
                 InterlockedCompareExchange(&walksEnded, 0, 0));
    if (InterlockedCompareExchange(&hangingArmed, 0, 0))
        std::fprintf(log, "script_links hanging fight starts=%ld ended_by_kills=%ld fallback_fired=%ld kills_counted=%ld kills_swallowed=%ld extras_removed=%ld repeats_dropped=%ld\n",
                     InterlockedCompareExchange(&hangingArmed, 0, 0), InterlockedCompareExchange(&hangingEnded, 0, 0), InterlockedCompareExchange(&hangingFired, 0, 0),
                     InterlockedCompareExchange(&hangingKills, 0, 0), InterlockedCompareExchange(&hangingKillsSwallowed, 0, 0),
                     InterlockedCompareExchange(&hangingRetired, 0, 0), InterlockedCompareExchange(&hangingDropped, 0, 0));
    AcquireSRWLockShared(&otherLock);
    for (const auto& c : otherCallers)
        if (c.ret) std::fprintf(log, "script_links other caller %08X missed a replaced source %ld times (not redirected)\n", c.ret, c.count);
    ReleaseSRWLockShared(&otherLock);
}
}  // namespace script_links

int ScriptLinksOnDispatch(uint32_t hash) { return script_links::OnDispatch(hash); }
void ScriptLinksDelivered(uint32_t hash, bool delivered) { script_links::Delivered(hash, delivered); }
void ScriptLinksGameThread() { script_links::GameThread(); }
