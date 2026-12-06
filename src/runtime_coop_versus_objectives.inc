// Dead Space 2 United by Richard Hafer.
// Retail contracts and catalog provenance: UNITED_VERSUS_GRABS_OBJECTIVES_AUDIT_2026-12-01.md.
namespace objective_net {
bool Active();
void Request(coop_versus_objectives::Action action, coop_versus_objectives::Guid item, coop_versus_objectives::Guid lock);
void ObservedDrop(coop_versus_objectives::Guid item, coop_versus_objectives::Position position);
}
namespace objective_native {
namespace obj = coop_versus_objectives;
namespace cat = coop_versus_catalog;
namespace wire = coop_versus_objective_protocol;
unsigned mapIndex = 7, lines = 0;
bool installed = false, projecting = false;
safetyhook::InlineHook pickupHook, useHook, dropHook, unlockHook;
struct Hidden { obj::Key key{}; uint32_t object = 0; bool hidden = false, localCarrier = false; };
Hidden hiddenItems[15]{};
struct Lifetime { obj::Guid guid{}; uint32_t object = 0, handle = 0; };
Lifetime lifetimes[30]{};
uint32_t pickups = 0, uses = 0, drops = 0, projections = 0, rejected = 0, faults = 0;
constexpr uint32_t kItemVtable = 0x174EAC0, kLockVtable = 0x1743488;
constexpr unsigned char kPickup[] = {0x53,0x56,0x57,0x8B,0x3D,0x58,0x14,0x02,0x02,0x32,0xDB,0x8B,0xF1,0x85,0xFF,0x74,0x72};
constexpr unsigned char kUse[] = {0x51,0x56,0x57,0x68,0xC0,0xD8,0xB4,0x01,0x8B,0xF1,0xE8,0x61,0xD9,0xDA,0xFF};
constexpr unsigned char kDrop[] = {0x8B,0x44,0x24,0x04,0x56,0x50,0x8B,0xF1,0xE8,0xB3,0xFC,0xFF,0xFF};
constexpr unsigned char kUnlock[] = {0x83,0xEC,0x6C,0x53,0x56,0x68,0x40,0x4C,0xB4,0x01,0x8B,0xF1,0x32,0xDB};
constexpr unsigned char kItemPickup[] = {0x55,0x8B,0xEC,0x83,0xE4,0xF0,0x83,0xEC,0x14,0x8B,0x45,0x08,0x53,0x56,0x57,0x8B,0xF1};
constexpr unsigned char kConsume[] = {0x51,0x56,0x57,0x8B,0xF9,0x8B,0x87,0x60,0x02,0x00,0x00,0xB9,0x01,0x00,0x00,0x00};
constexpr unsigned char kHide[] = {0x56,0x8B,0xF1,0xE8,0xF8,0xB8,0x9A,0xFF};
constexpr unsigned char kShow[] = {0x55,0x8B,0xEC,0x83,0xE4,0xF0,0x83,0xEC,0x1C,0x56,0x8B,0xF1};
constexpr unsigned char kMatrix[] = {0x8B,0x44,0x24,0x04,0x56,0x50,0x8B,0xF1,0xE8,0xC3,0x14,0xA1,0xFF};
constexpr unsigned char kHandle[] = {0x8B,0x41,0x20,0x56,0x8D,0x71,0x20,0x8B,0xD0,0x57,0x8B,0x3D,0x8C,0x16,0x02,0x02};
void* P(uint32_t p) { return reinterpret_cast<void*>(static_cast<uintptr_t>(p)); }
bool Fail(const char*& reason, const char* text) {
    reason = text; ++rejected;
    if (lines++ < 160) gate::Event("versus objective native rejected: %s map=%u projection=%d", text, mapIndex, projecting ? 1 : 0);
    return false;
}
bool Installed() { return installed; }
void WriteDiagnostics(FILE* log) {
    std::fprintf(log,"versus objective native: installed=%d map=%u pickup=%u use=%u drop=%u projection=%u rejected=%u faults=%u\n",
        installed ? 1 : 0, mapIndex, pickups, uses, drops, projections, rejected, faults);
}
bool CatalogReady(unsigned map) { return map < 7; }
void Reset() {
    for (auto& h : hiddenItems) h = Hidden{};
    for (auto& life : lifetimes) life = Lifetime{};
    mapIndex = 7; projecting = false;
    gate::Event("versus objective native reset: pickup=%u use=%u drop=%u project=%u rejected=%u faults=%u",
                pickups, uses, drops, projections, rejected, faults);
}
void SetMap(unsigned map) { mapIndex = map < 7 ? map : 7; }
uint32_t Body(unsigned machine) {
    const uint32_t body = machine == machineIndex ? LocalCampaignPlayer() : GhostForMachine(machine);
    uint32_t vt = 0;
    return body && Read(body, &vt, 4) && vt == base + placement::kPlayerPrimaryVtableRva &&
        (machine == machineIndex || MachineOf(body) == machine) ? body : 0;
}
bool Position(uint32_t object, obj::Position& p) { return object && Read(object + 0xC0, &p, sizeof(p)) && p.Valid(); }
const cat::Record* Identity(uint32_t object, bool lock, obj::Guid& guid, unsigned selectedMap = 7) {
    uint32_t vt = 0, attrs = 0; obj::Guid shared{};
    if (!object || !Read(object, &vt, 4) || vt != base + (lock ? kLockVtable : kItemVtable) ||
        !Read(object + 0x24, &guid, sizeof(guid)) || !Read(object + 0x0C, &attrs, 4) || !attrs ||
        !Read(attrs + (lock ? 0x78 : 0x138), &shared, sizeof(shared))) return nullptr;
    const unsigned map = selectedMap < 7 ? selectedMap : mapIndex;
    const auto* row = lock ? cat::Find(cat::kLocks, map, guid) : cat::Find(cat::kItems, map, guid);
    if (!row || !(shared == row->shared)) return nullptr;
    if (lock) { uint32_t message = 0; if (!Read(attrs + 0x88, &message, 4) || message != row->unlock) return nullptr; }
    else {
        uint32_t maximum = 0, inventory = 0;
        if (!Read(attrs + 0xB0, &maximum, 4) || maximum != 1 || !Read(object + 0x308, &inventory, 4) || inventory != 3) return nullptr;
    }
    return row;
}
uint32_t Resolve(obj::Guid guid, bool lock) {
    const uint32_t object = mirror::ObjectByGuid(guid.words); obj::Guid actual{};
    if (!Identity(object, lock, actual) || !(actual == guid)) return 0;
    uint32_t handle = 0, table = 0, target = 0, generation = 0;
    __try { reinterpret_cast<uint32_t*(__thiscall*)(void*, uint32_t*)>(base+0x3CF6C0)(P(object), &handle); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ++faults; return 0; }
    // This is the Base handle table (19 index shift), not the RWS message handle table.
    if (!Read(base+0x1C2168C,&table,4) || !table || !Read(table+(handle>>19)*8,&target,4) ||
        !Read(table+(handle>>19)*8+4,&generation,4) || target != object || generation != handle) return 0;
    for (auto& life : lifetimes) if (life.guid == guid)
        return life.object == object && life.handle == handle ? object : 0;
    for (auto& life : lifetimes) if (!life.object) { life = {guid,object,handle}; return object; }
    return 0;
}
bool Owner(uint32_t item, uint32_t& owner) {
    uint32_t ref = 0;
    if (!Read(item + 0x240, &ref, 4) || (ref && ref < 0x10010)) return false;
    owner = ref ? ref - 0x10 : 0; return true;
}
bool CountOne(uint32_t item) { uint32_t count = 0; return Read(item + 0x260, &count, 4) && count == 1; }
bool Near(uint32_t body, uint32_t object, float maximum) {
    obj::Position a{}, b{};
    if (!Position(body, a) || !Position(object, b)) return false;
    const float x=a.x-b.x, y=a.y-b.y, z=a.z-b.z;
    return x*x+y*y+z*z <= maximum*maximum;
}
bool ValidateIntent(unsigned machine, obj::Command& command, const char*& reason) {
    reason = "ok";
    if (!installed || !objective_net::Active() || !versus::GameplayReady() || machine >= 8 ||
        wire::Machine(command.player) != static_cast<int>(machine)) return Fail(reason, "inactive or actor identity mismatch");
    const uint32_t body = Body(machine), item = Resolve(command.item.guid, false);
    if (!body || versus::TeamOf(machine) != coop_mpnative::kHuman) return Fail(reason, "human body unavailable");
    const uint32_t health = hits::FindHealthComponent(body); float current = 0;
    if (command.action != obj::Action::Drop && (!health || !Read(health + hits::kHealthCurrent, &current, 4) || !std::isfinite(current) || current <= 0))
        return Fail(reason, "actor dead or health unavailable");
    if (!item || !CountOne(item)) return Fail(reason, "item missing or count mismatch");
    if (command.action == obj::Action::Claim) {
        uint32_t owner = 0;
        if (!Owner(item, owner) || owner || !Near(body, item, 3.0f)) return Fail(reason, "claim owner or range mismatch");
        if (!Position(item, command.position)) return Fail(reason, "item position unavailable");
    } else if (command.action == obj::Action::Drop) {
        if (!Position(body, command.position)) return Fail(reason, "drop body position unavailable");
    } else if (command.action == obj::Action::Consume) {
        const uint32_t lock = Resolve(command.lock.guid, true);
        const auto* itemRow = cat::Find(cat::kItems, mapIndex, command.item.guid);
        const auto* lockRow = cat::Find(cat::kLocks, mapIndex, command.lock.guid);
        uint8_t unlocked = 1;
        if (!lock || !itemRow || !lockRow || itemRow->type != lockRow->type || !Read(lock + 0x268, &unlocked, 1) || unlocked ||
            !Near(body, lock, 3.0f)) return Fail(reason, "lock type, state or range mismatch");
        if (!Position(body, command.position)) return Fail(reason, "actor position unavailable");
    } else return Fail(reason, "unknown action");
    return true;
}
Hidden* HiddenFor(obj::Key key) {
    for (auto& h : hiddenItems) if (h.key == key) return &h;
    for (auto& h : hiddenItems) if (!h.key.Valid()) { h.key = key; return &h; }
    return nullptr;
}
bool Visible(uint32_t item, obj::Key key, bool visible, const char*& reason) {
    Hidden* h = HiddenFor(key);
    if (!h || (h->object && h->object != item)) return Fail(reason, "item lifetime changed within generation");
    h->object = item;
    if (h->hidden == !visible) return true;
    reinterpret_cast<void(__thiscall*)(void*)>(base + (visible ? 0x9C0DC0 : 0x9A8E50))(P(item));
    h->hidden = !visible; return true;
}
bool Move(uint32_t item, const obj::Position& position) {
    alignas(16) float matrix[16]{};
    uint32_t parent = 0;
    // Entity::SetMatrix calls LLTransform::SetLocal. World coordinates require no parent.
    if (!position.Valid() || !Read(item + 0x110, &parent, 4) || parent || !Read(item + 0x90, matrix, sizeof(matrix))) return false;
    for (float v : matrix) if (!std::isfinite(v)) return false;
    matrix[12] = position.x; matrix[13] = position.y; matrix[14] = position.z;
    reinterpret_cast<void(__thiscall*)(void*, const float*)>(base + 0x9BFDC0)(P(item), matrix);
    obj::Position after{};
    return Position(item, after) && std::fabs(after.x-position.x)<0.02f && std::fabs(after.y-position.y)<0.02f && std::fabs(after.z-position.z)<0.02f;
}
bool ProjectUnsafe(const obj::Item& before, const obj::Item& after, const char*& reason) {
    if (!installed || !objective_net::Active()) return Fail(reason, "projection inactive");
    const auto* row = cat::Find(cat::kItems, mapIndex, after.key.guid);
    if (!row || after.type != row->type) return Fail(reason, "projection catalog mismatch");
    if (after.state == obj::State::Available && after.revision == 1 && !before.key.Valid()) return true;
    const uint32_t item = Resolve(after.key.guid, false);
    if (!item || !CountOne(item)) return Fail(reason, "projection item missing or count mismatch");
    uint32_t owner = 0;
    if (!Owner(item, owner)) return Fail(reason, "projection owner unreadable");
    const bool ownBefore = wire::Machine(before.owner) == static_cast<int>(machineIndex);
    const bool ownAfter = wire::Machine(after.owner) == static_cast<int>(machineIndex);
    if (after.state == obj::State::Carried) {
        if (!ownAfter) return !owner ? Visible(item, after.key, false, reason) : Fail(reason, "foreign inventory already owns item");
        const uint32_t body = Body(machineIndex);
        if (!body || owner) return Fail(reason, "local pickup body or owner mismatch");
        // Balance our replica hide before native Pickup adds its own hide.
        if (!Visible(item, after.key, true, reason)) return false;
        const bool picked = reinterpret_cast<bool(__thiscall*)(void*, void*, bool)>(base + 0x9EF170)(P(item), P(body), false);
        const uint32_t current = Resolve(after.key.guid, false);
        if (!picked || !current || current != item || !Owner(current, owner) || owner != body || !CountOne(current))
            return Fail(reason, "native Item::Pickup did not retain the single authored item");
        HiddenFor(after.key)->localCarrier = true;
    } else if (after.state == obj::State::Dropped) {
        if (ownBefore && owner) {
            const uint32_t body = Body(machineIndex);
            if (!body || owner != body) return Fail(reason, "native drop owner mismatch");
            dropHook.thiscall<void>(P(item), 0);
        } else if (owner) return Fail(reason, "drop has unexpected native owner");
        const uint32_t current = Resolve(after.key.guid, false);
        if (!current || !Owner(current, owner) || owner || !Move(current, after.position)) return Fail(reason, "native drop or transform failed");
        if (!Visible(current, after.key, true, reason)) return false;
        HiddenFor(after.key)->localCarrier = false;
    } else if (after.state == obj::State::Consumed) {
        if (ownBefore) {
            const uint32_t body = Body(machineIndex);
            if (!body || owner != body) return Fail(reason, "consume inventory owner mismatch");
            reinterpret_cast<void(__thiscall*)(void*)>(base + 0x9C0000)(P(item));
            // RemoveItem may delete the item. Never dereference the old pointer again.
            const uint32_t current = Resolve(after.key.guid, false); uint32_t count = 1;
            if (current && (!Read(current + 0x260, &count, 4) || count)) return Fail(reason, "native consumption retained quantity");
            if (Hidden* h = HiddenFor(after.key)) h->localCarrier = false;
        } else if (owner || !Visible(item, after.key, false, reason)) return Fail(reason, "consumed replica visibility failed");
    } else return Fail(reason, "unsupported projection transition");
    return true;
}
bool Project(const obj::Item& before, const obj::Item& after, obj::Key, uint64_t, bool, const char*& reason) {
    reason = "ok"; bool ok = false; projecting = true;
    __try { ok = ProjectUnsafe(before, after, reason); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ++faults; reason = "native projection exception"; }
    projecting = false; ++projections;
    if (lines++ < 160) gate::Event("versus objective projection: guid=%08X-%08X-%08X-%08X generation=%u revision=%u state=%u ok=%d reason=%s",
        after.key.guid.words[0], after.key.guid.words[1], after.key.guid.words[2], after.key.guid.words[3], after.key.generation,
        after.revision, static_cast<unsigned>(after.state), ok ? 1 : 0, reason);
    return ok;
}
bool FinalizeConsume(const obj::Item& consumed, obj::Key key, uint64_t actor, const char*& reason) {
    reason = "ok";
    const int machine = wire::Machine(actor);
    const uint32_t lock = Resolve(key.guid, true), body = machine >= 0 ? Body(static_cast<unsigned>(machine)) : 0;
    const auto* row = cat::Find(cat::kLocks, mapIndex, key.guid); uint8_t unlocked = 1;
    if (!installed || !objective_net::Active() || !IsHost() || consumed.state != obj::State::Consumed || !row || row->type != consumed.type ||
        !lock || !body || !Read(lock + 0x268, &unlocked, 1) || unlocked) return Fail(reason, "final unlock state or actor mismatch");
    bool ok = false; projecting = true;
    __try { ok = unlockHook.thiscall<bool>(P(lock), P(body), false); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ++faults; reason = "native unlock exception"; }
    projecting = false;
    // The authored message can delete the lock synchronously.
    return ok ? true : Fail(reason, "native Unlock(false) failed");
}
unsigned HookMap() { return mpmap::mapIndex >= 0 && mpmap::mapIndex < 7 ? static_cast<unsigned>(mpmap::mapIndex) : 7u; }
bool Intercept(uint32_t object, bool lock, obj::Guid& guid) {
    if (!installed || projecting || !objective_net::Active() || !Read(object+0x24,&guid,sizeof(guid))) return false;
    const unsigned selected = HookMap();
    if (!(lock ? cat::Find(cat::kLocks,selected,guid) : cat::Find(cat::kItems,selected,guid))) return false;
    obj::Guid checked{};
    if (!Identity(object,lock,checked,selected)) {
        gate::Event("versus objective tracked object rejected: object=%08X guid=%08X-%08X-%08X-%08X lock=%d",
            object,guid.words[0],guid.words[1],guid.words[2],guid.words[3],lock ? 1 : 0);
        versus::AbortMatch(GetTickCount(),"objective catalog object has incompatible native layout");
    }
    return true;
}
bool __fastcall OnPickup(void* self, void*, void* owner, bool effects) {
    obj::Guid guid{};
    if (!Intercept(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)), false, guid))
        return pickupHook.thiscall<bool>(self, owner, effects);
    ++pickups;
    if (reinterpret_cast<uintptr_t>(owner) == Body(machineIndex)) objective_net::Request(obj::Action::Claim, guid, {});
    return false;
}
void __fastcall OnUse(void* self, void*) {
    const uint32_t item = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)); obj::Guid guid{}, lockGuid{};
    if (!Intercept(item, false, guid)) { useHook.thiscall<void>(self); return; }
    ++uses; uint32_t lock = 0, owner = 0;
    if (Owner(item, owner) && owner == Body(machineIndex) && Read(item + 0x350, &lock, 4) && Identity(lock, true, lockGuid, HookMap()))
        objective_net::Request(obj::Action::Consume, guid, lockGuid);
}
void __fastcall OnDrop(void* self, void*, int argument) {
    const uint32_t item = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)); obj::Guid guid{}; uint32_t owner = 0;
    Hidden* carried = nullptr;
    const bool intercept = Intercept(item, false, guid);
    if (intercept) for (auto& h : hiddenItems) if (h.localCarrier && h.object == item && h.key.guid == guid) { carried = &h; break; }
    // The old owner can already be leaving PlayerManager during destruction.
    const bool track = intercept && (carried || (Owner(item, owner) && owner && owner == Body(machineIndex)));
    // Destruction must release the inventory immediately, even while the network is busy.
    dropHook.thiscall<void>(self, argument);
    if (track) {
        if (carried) carried->localCarrier = false;
        ++drops; obj::Position position{}; const uint32_t current = Resolve(guid, false);
        if (current && Owner(current, owner) && !owner && Position(current, position)) objective_net::ObservedDrop(guid, position);
        else versus::AbortMatch(GetTickCount(), "objective native drop could not be reconciled");
    }
}
bool __fastcall OnUnlock(void* self, void*, void* actor, bool checkKey) {
    obj::Guid guid{};
    if (Intercept(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)), true, guid)) return false;
    return unlockHook.thiscall<bool>(self, actor, checkKey);
}
template<size_t N> bool Check(FILE* log, const char* name, uint32_t rva, const unsigned char (&bytes)[N]) {
    unsigned char actual[N]{};
    const bool ok = Read(base + rva, actual, N) && std::memcmp(actual, bytes, N) == 0;
    std::fprintf(log, "versus objective native %s address=%08X signature=%s\n", name, base+rva, ok ? "verified" : "MISMATCH");
    return ok;
}
bool Install(FILE* log) {
    if (installed) return true;
    if (base != 0x00400000u) {
        std::fprintf(log,"versus objective native unsupported image base=%08X; absolute signature operands require 00400000\n",base);
        return false;
    }
    bool ok = Check(log,"Item::Pickup",0x9EF170,kItemPickup);
    ok = Check(log,"SignalUnlockComplete",0x9C0000,kConsume) && ok;
    ok = Check(log,"Item::HideModel",0x9A8E50,kHide) && ok;
    ok = Check(log,"Item::ShowModel",0x9C0DC0,kShow) && ok;
    ok = Check(log,"Item::SetMatrix",0x9BFDC0,kMatrix) && ok;
    ok = Check(log,"Base::GetHandle",0x3CF6C0,kHandle) && ok;
    if (!ok) return false;
    ok = hook_site::Install(log,"versus KeyItem::Pickup",base+0x9EF210,kPickup,sizeof(kPickup),reinterpret_cast<void*>(OnPickup),pickupHook);
    ok = hook_site::Install(log,"versus KeyItem::Use",base+0x9CE140,kUse,sizeof(kUse),reinterpret_cast<void*>(OnUse),useHook) && ok;
    ok = hook_site::Install(log,"versus KeyItem::Drop",base+0x9D79A0,kDrop,sizeof(kDrop),reinterpret_cast<void*>(OnDrop),dropHook) && ok;
    ok = hook_site::Install(log,"versus KeyLock::Unlock",base+0x7B4670,kUnlock,sizeof(kUnlock),reinterpret_cast<void*>(OnUnlock),unlockHook) && ok;
    installed = ok;
    std::fprintf(log,"versus objective native installed=%d catalog_items=15 catalog_locks=15; host unlock after all projection acknowledgements\n",ok ? 1 : 0);
    return ok;
}
} // namespace objective_native
