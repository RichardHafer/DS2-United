// Dead Space 2 United by Richard Hafer.
// Blind pool copies ([DS2Randomizer] RepairBlindCopies). Four pool templates are copies of
// records the level authored with CMD_SetTrackingGroup1 = 0: pack_boy (the crash room scare,
// 37CA8E5B), leaper (the mass exodus runner, 31CB1192), slasher_var1 and slashersecurity. The
// leaper variants copy 31CB1192 too. Such a template reads all four tracking groups as -1 live,
// so its enemy never takes a player as a target and only wanders, even next to Isaac. Survival
// already repairs these per run (AwareTemplate); the campaign did not.
//
// Every live NPC whose authored GUID (+0x24) is one of our copies (third word 'RNDM', never in
// retail data) and whose awareness packet tracks nobody gets GroupPlayer in its first slot, the
// value every working template reads there. The level's own blind records stay as authored.
bool WriteBytes(uintptr_t address, const void* input, size_t bytes);   // runtime_more_enemies.inc
namespace blind_copies {
bool enabled = true;
constexpr uint32_t kReflectableListRva = 0x1C5B744, kNodeNext = 4, kEntityOfNode = 0x5C, kNpcClassRep = 0x1CA8328;
constexpr uint32_t kEntityGuid = 0x24, kNpcAwareness = 0x71C, kAwareVtableRva = 0x17646B0, kAwAttr = 0x0C, kAwOwner = 0x10;
constexpr uint32_t kAttrGroups = 0x50, kOurGuidWord = 0x4D444E52;   // 'RNDM' in the pool and variant GUIDs
constexpr uint32_t kGroupPlayer = 0x3A574BC0;
constexpr DWORD kRescanMs = 500;
DWORD scannedAt = 0;
volatile LONG scans = 0, copiesSeen = 0, noComponent = 0, repaired = 0, repairFailed = 0;
// Repairs for the log thread to write: filled on the game thread, published by `filled`.
struct Repair { uint32_t actor, guid[4], attr; bool ok; };
constexpr LONG kMaxRepairLines = 32;
Repair repairs[kMaxRepairLines]{};
volatile LONG filled = 0;
LONG printed = 0;

void Tick() {
    if (!enabled) return;
    const DWORD now = GetTickCount();
    if (scans && now - scannedAt < kRescanMs) return;
    scannedAt = now;
    InterlockedIncrement(&scans);
    uint32_t node = 0;
    if (!Read(base + kReflectableListRva, &node, 4)) return;
    for (unsigned steps = 0; node && steps < 4096; ++steps) {
        uint32_t next = 0, guid[4]{};
        const uint32_t entity = node - kEntityOfNode;
        if (Read(entity + kEntityGuid, guid, sizeof(guid)) && guid[2] == kOurGuidWord &&
            infector_behavior::ClassRepOf(node) == base + kNpcClassRep) {
            InterlockedIncrement(&copiesSeen);
            uint32_t comp = 0, vtable = 0, owner = 0, attr = 0, groups[4]{};
            if (!Read(entity + kNpcAwareness, &comp, 4) || !comp || !Read(comp, &vtable, 4) || vtable != base + kAwareVtableRva ||
                !Read(comp + kAwOwner, &owner, 4) || owner != entity || !Read(comp + kAwAttr, &attr, 4) || !attr ||
                !Read(attr + kAttrGroups, groups, sizeof(groups))) {
                InterlockedIncrement(&noComponent);
            } else if (groups[0] == 0xFFFFFFFFu && groups[1] == 0xFFFFFFFFu && groups[2] == 0xFFFFFFFFu && groups[3] == 0xFFFFFFFFu) {
                // the packet is shared by every copy of the template, so this happens once per template and level
                const bool ok = WriteBytes(attr + kAttrGroups, &kGroupPlayer, 4);
                InterlockedIncrement(ok ? &repaired : &repairFailed);
                const LONG at = InterlockedCompareExchange(&filled, 0, 0);
                if (at < kMaxRepairLines) {
                    repairs[at] = Repair{entity, {guid[0], guid[1], guid[2], guid[3]}, attr, ok};
                    InterlockedExchange(&filled, at + 1);   // only the game thread writes
                }
            }
        }
        if (!Read(node + kNodeNext, &next, 4) || next == node) break;
        node = next;
    }
}

void Install(FILE* log, const std::string& ini) {
    enabled = GetPrivateProfileIntA("DS2Randomizer", "RepairBlindCopies", 1, ini.c_str()) != 0;
    std::fprintf(log, "blind_copies enabled=%d (pool and variant copies of blind authored records track the players)\n", enabled ? 1 : 0);
}

void WriteDiagnostics(FILE* log) {
    if (!enabled) return;
    for (const LONG upTo = InterlockedCompareExchange(&filled, 0, 0); printed < upTo; ++printed) {
        const Repair& r = repairs[printed];
        std::fprintf(log, "blind_copies %s actor=%08X guid=%08X-%08X-%08X-%08X attr=%08X groups=[FFFFFFFF x4] -> GroupPlayer\n", r.ok ? "repaired" : "repair FAILED",
                     r.actor, r.guid[0], r.guid[1], r.guid[2], r.guid[3], r.attr);
    }
    static LONG last = -1;
    if (repaired + repairFailed + noComponent == last) return;
    last = repaired + repairFailed + noComponent;
    std::fprintf(log, "blind_copies scans=%ld copies_seen=%ld repaired=%ld failed=%ld no_component=%ld\n", scans, copiesSeen, repaired, repairFailed, noComponent);
}
}  // namespace blind_copies
