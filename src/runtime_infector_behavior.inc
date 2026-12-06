// Dead Space 2 United by Richard Hafer.
// Optional Infector behaviour ([DS2Randomizer] InfectorIgnoresPlayer, from Vandal's fork): while a human corpse
// remains for an Infector to infect, Isaac is rejected as its combat target, so it carries on
// with its normal corpse/reanimation behaviour and keeps making Necromorphs; once no human
// corpse remains it takes Isaac as a target again, as it normally would. An Infector infects
// human bodies only, never the body of a dead Necromorph, so those do not count.
//
// A human corpse is judged from the world: a DeadSpaceNPC on the engine's list of NetReflectables
// whose health is used up, within kCorpseRadius of the Infector, that was DEAD WHEN FIRST SEEN. A
// Necromorph is told apart by having been seen alive: every NPC is looked at four times a second
// (Tick), and one that was ever seen alive is a Necromorph corpse once it dies, however it died.
// An NPC that is found dead and was never seen alive was placed dead by the level: a human body.
// The game's own corpse search is not consulted (its code is not mapped here), so a placed body
// the game would not infect still counts, and a Necromorph that died unseen (inside the 250 ms
// between two looks) counts as human. The log shows what was found ("infector_behavior ...").
namespace infector_behavior {
constexpr uint32_t kInfectorVtableRva = 0x176BE80; // primary Infector vtable, checked in npcwatch
constexpr uint32_t kFilterTargetSlot = 0x300;
constexpr uint32_t kBaseFilterTargetRva = 0xBD9B30; // DeadSpaceNPC::FilterTarget
using FilterFn = bool(__thiscall*)(uint32_t, uint32_t);
FilterFn originalFilter = nullptr;
bool enabled = false;
bool installed = false;
volatile LONG refusedPlayers = 0, resumedAttacks = 0, scans = 0, npcsSeen = 0, withHealth = 0, corpsesSeen = 0, necroCorpsesIgnored = 0;

// --- the corpses (game thread: FilterTarget runs there) ---
constexpr uint32_t kReflectableListRva = 0x1C5B744, kNodeNext = 4, kEntityOfNode = 0x5C;
constexpr uint32_t kCodeEnd = 0x16A1000, kNpcClassRep = 0x1CA8328;
constexpr uint32_t kHealthVtableRva = 0x1764760, kDismemberableVtableRva = 0x1764C68;
constexpr uint32_t kComponentOwner = 0x10, kHealthNow = 0xE8, kHealthMax = 0xE4, kActorScanBytes = 0x1000;
constexpr float kCorpseRadius = 40.0f;        // metres from the Infector
constexpr uint32_t kNpcPosition = 0xC0;       // an NPC's world position (the bots read it there too)
constexpr DWORD kRescanMs = 250;
constexpr unsigned kMaxCorpses = 96;
struct CorpseSpot { float at[3]; };
CorpseSpot corpses[kMaxCorpses];
unsigned corpseCount = 0;
ds2::BodyTracker bodies;                      // who was seen alive: their corpses are Necromorph ones (infector_corpses.h)
uint32_t scanPlayer = 0;                      // the player object the set belongs to (a new level builds a new one)
DWORD scannedAt = 0;
bool everScanned = false;

// The network class of a NetReflectable (npcs::ClassRepOf in the co-op half): the getter in
// vtable slot +0x78, behind up to two incremental-link thunks.
uint32_t ClassRepOf(uint32_t reflectable) {
    uint32_t vt = 0, getter = 0;
    if (!Read(reflectable, &vt, 4) || !vt || !Read(vt + 0x78, &getter, 4) || getter < base || getter >= base + kCodeEnd) return 0;
    for (int hop = 0; hop < 2; ++hop) {
        unsigned char op = 0;
        int32_t rel = 0;
        if (!Read(getter, &op, 1) || op != 0xE9 || !Read(getter + 1, &rel, 4)) break;
        getter = static_cast<uint32_t>(getter + 5 + rel);
        if (getter < base || getter >= base + kCodeEnd) return 0;
    }
    unsigned char head[6]{};
    if (!Read(getter, head, sizeof(head)) || head[5] != 0xC3 || (head[0] != 0xA1 && head[0] != 0xB8)) return 0;   // only plain getters are called
    using GetClassRep = uint32_t(__thiscall*)(void*);
    return reinterpret_cast<GetClassRep>(getter)(reinterpret_cast<void*>(reflectable));
}

// The health component of an actor (hits::FindHealthComponent in the co-op half): the pointer
// sits at one offset per class, found by a scan once and checked again on each use.
struct HealthOffset { uint32_t vtable, offset; };
HealthOffset healthOffsets[64]{};
uint32_t HealthComponentOf(uint32_t actor) {
    const uint32_t health = static_cast<uint32_t>(base + kHealthVtableRva);
    const uint32_t dismemberable = static_cast<uint32_t>(base + kDismemberableVtableRva);
    uint32_t actorVtable = 0;
    HealthOffset* cached = Read(actor, &actorVtable, 4) && actorVtable ? &healthOffsets[(actorVtable >> 2) & 63] : nullptr;
    if (cached && cached->vtable == actorVtable) {
        uint32_t candidate = 0, vtable = 0, owner = 0;
        if (Read(actor + cached->offset, &candidate, 4) && candidate >= 0x10000 && Read(candidate, &vtable, 4) &&
            (vtable == health || vtable == dismemberable) && Read(candidate + kComponentOwner, &owner, 4) && owner == actor) return candidate;
    }
    for (uint32_t offset = 0; offset < kActorScanBytes; offset += 4) {
        uint32_t candidate = 0, vtable = 0, owner = 0;
        if (!Read(actor + offset, &candidate, 4) || candidate < 0x10000) continue;
        if (!Read(candidate, &vtable, 4) || (vtable != health && vtable != dismemberable)) continue;
        if (!Read(candidate + kComponentOwner, &owner, 4) || owner != actor) continue;
        if (cached) *cached = HealthOffset{actorVtable, offset};
        return candidate;
    }
    return 0;
}

void RescanCorpses(DWORD now) {
    scannedAt = now;
    everScanned = true;
    InterlockedIncrement(&scans);
    corpseCount = 0;
    const uint32_t player = static_cast<uint32_t>(InterlockedCompareExchange(&placement::playerObject, 0, 0));
    if (player != scanPlayer) {   // a new level or a restart: the entities of the old one are gone
        scanPlayer = player;
        bodies.reset();
    }
    uint32_t node = 0;
    if (!Read(base + kReflectableListRva, &node, 4)) return;
    for (unsigned steps = 0; node && steps < 4096; ++steps) {
        uint32_t next = 0;
        if (ClassRepOf(node) == base + kNpcClassRep) {
            const uint32_t entity = node - kEntityOfNode;
            InterlockedIncrement(&npcsSeen);
            const uint32_t component = HealthComponentOf(entity);
            float current = 0.0f, max = 0.0f, at[3]{};
            if (component && Read(component + kHealthNow, &current, 4) && Read(component + kHealthMax, &max, 4) && max > 0.0f) {
                InterlockedIncrement(&withHealth);
                const ds2::BodyKind kind = bodies.observe(entity, current > 0.0f);
                if (kind == ds2::BodyKind::NecromorphCorpse) {
                    InterlockedIncrement(&necroCorpsesIgnored);   // it was alive once: a dead Necromorph, not for an Infector
                } else if (kind == ds2::BodyKind::HumanCorpse && corpseCount < kMaxCorpses && Read(entity + kNpcPosition, at, sizeof(at)) &&
                           std::isfinite(at[0]) && std::isfinite(at[1]) && std::isfinite(at[2])) {
                    std::copy(at, at + 3, corpses[corpseCount].at);
                    ++corpseCount;
                    InterlockedIncrement(&corpsesSeen);
                }
            }
        }
        if (!Read(node + kNodeNext, &next, 4) || next == node) break;
        node = next;
    }
    bodies.endScan();   // freed since the last look: forgotten
}

// Game thread, from the more-enemies drain: every NPC is looked at often enough to see it alive.
void Tick() {
    if (!enabled) return;
    const DWORD now = GetTickCount();
    if (!everScanned || now - scannedAt >= kRescanMs) RescanCorpses(now);
}

// Is there a body for this Infector to infect, near it?
bool CorpseRemains(uint32_t infector) {
    Tick();   // normally already done by the drain; makes sure there is a recent look
    float at[3]{};
    const bool known = Read(infector + kNpcPosition, at, sizeof(at)) &&
                       std::isfinite(at[0]) && std::isfinite(at[1]) && std::isfinite(at[2]);
    for (unsigned i = 0; i < corpseCount; ++i) {
        if (!known) return true;   // where the Infector stands is not known: any body counts
        const float dx = corpses[i].at[0] - at[0], dy = corpses[i].at[1] - at[1], dz = corpses[i].at[2] - at[2];
        if (dx * dx + dy * dy + dz * dz <= kCorpseRadius * kCorpseRadius) return true;
    }
    return false;
}

bool __fastcall OnFilterTarget(uint32_t npc, void*, uint32_t candidate) {
    uint32_t candidateVtable = 0;
    if (enabled && candidate >= 0x10000 && Read(candidate, &candidateVtable, sizeof(candidateVtable)) &&
        candidateVtable == base + placement::kPlayerPrimaryVtableRva) {
        if (CorpseRemains(npc)) {
            InterlockedIncrement(&refusedPlayers);
            return false;
        }
        InterlockedIncrement(&resumedAttacks);   // nothing left to infect: Isaac is a target again
    }
    return originalFilter ? originalFilter(npc, candidate) : false;
}

void Install(FILE* log, const std::string& ini) {
    enabled = GetPrivateProfileIntA("DS2Randomizer", "InfectorIgnoresPlayer", 0, ini.c_str()) != 0;
    if (!enabled) {
        std::fprintf(log, "infector_behavior ignore_player=0\n");
        return;
    }

    const uintptr_t slot = base + kInfectorVtableRva + kFilterTargetSlot;
    uint32_t current = 0;
    if (!Read(slot, &current, sizeof(current)) || current != base + kBaseFilterTargetRva) {
        std::fprintf(log, "infector_behavior: FilterTarget slot %08X did not match expected %08X; option left inactive\n",
                     static_cast<unsigned>(slot), static_cast<unsigned>(base + kBaseFilterTargetRva));
        enabled = false;
        return;
    }

    originalFilter = reinterpret_cast<FilterFn>(current);
    const uint32_t replacement = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&OnFilterTarget));
    DWORD oldProtect = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(slot), sizeof(replacement), PAGE_READWRITE, &oldProtect)) {
        std::fprintf(log, "infector_behavior: could not make Infector FilterTarget writable; option left inactive\n");
        enabled = false;
        originalFilter = nullptr;
        return;
    }
    std::memcpy(reinterpret_cast<void*>(slot), &replacement, sizeof(replacement));
    DWORD ignored = 0;
    VirtualProtect(reinterpret_cast<void*>(slot), sizeof(replacement), oldProtect, &ignored);
    installed = true;
    std::fprintf(log, "infector_behavior ignore_player=1 installed=%d (an Infector refuses Isaac as a target while a human corpse lies within %.0f m, else it attacks him as usual)\n",
                 installed ? 1 : 0, kCorpseRadius);
}

void WriteDiagnostics(FILE* log) {
    if (!installed) return;
    static LONG last = -1;
    const LONG total = refusedPlayers + resumedAttacks + scans;
    if (total == last) return;
    last = total;
    std::fprintf(log, "infector_behavior refused_isaac=%ld resumed_attacks=%ld corpse_scans=%ld npcs_seen=%ld with_health=%ld human_corpses_seen=%ld necromorph_corpses_ignored=%ld "
                      "(npcs_seen > 0 with with_health = 0 means no body is ever found: the Infector then always attacks)\n",
                 refusedPlayers, resumedAttacks, scans, npcsSeen, withHealth, corpsesSeen, necroCorpsesIgnored);
}
} // namespace infector_behavior
