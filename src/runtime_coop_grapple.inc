// Dead Space 2 United by Richard Hafer.
// A necromorph whose grab killed its victim stood in that grab for good (29.11., survival with
// bots: "stuck in an attack animation after I died and respawned"). Rules in coop_grapple_release.h.
//  * CadaverousMainSM's grappling state runs DeadSpaceNPCGrappleSM (vtable 0x01B68B70, table
//    built at 0x01010B90). After the paired attack, postGrappleBranch asks condition 0x23 and goes
//    to postGrapplePlayerDead when it holds: enter/update action 8 and no transition at all, so the
//    child never finishes and grappling never reaches postGrapple. Otherwise postGrappleAnim plays
//    and leaves on 7 or 0x22.
//  * Condition 0x23 is case 5 of CheckTransition 0x01000BD0 (thiscall, ret 0x10) at 0x01000C35:
//    false when the level manager's multiplayer bit ([0x0201C0A4]+0x1C bit 1) is set, else
//    IsDead (vtable +0x200, 0x00EB8CF0 -> 0x00F55C70) of the target SafePtr at sm+0x74.
//  * Retail single player reloads the checkpoint right after that death; Versus has the bit. Our
//    respawn, spectate and downed rules keep the level, and a grab that kills is a real death even
//    with [Downed] on (a lethal hit during pairedAnim is "busy"). Here the condition answers false
//    like in multiplayer: the necro plays its post-grab clip and goes back to its main state.
namespace grapple {
namespace cg = coop_grapple;
constexpr uint32_t kCaseRva = 0xC00C35, kFalseExitRva = 0xC00C8E, kSmVtableRva = 0x1768B70, kLevelManagerRva = 0x1C1C0A4;
constexpr uint32_t kSmOwner = 0x50, kSmTarget = 0x74, kIsDeadSlot = 0x200, kLmFlags = 0x1C;
bool enabled = true, installed = false;
safetyhook::MidHook hook;
volatile LONG checks = 0, released = 0, releasedAlive = 0, original = 0, faults = 0, lines = 0, why[static_cast<unsigned>(cg::Why::Count)]{};

// Released grabs, looked at again a few seconds later from the diagnostics thread.
struct Follow { uint32_t sm, npc, target; DWORD at; };
constexpr unsigned kFollows = 8;
Follow follows[kFollows]{};
SRWLOCK followLock = SRWLOCK_INIT;
volatile LONG followLeft = 0, followStill = 0, followGone = 0;

__declspec(noinline) bool IsDeadSafe(uint32_t entity, bool& dead) {
    __try {
        uint32_t vtable = 0, fn = 0;
        if (!Read(entity, &vtable, 4) || !vtable || !Read(vtable + kIsDeadSlot, &fn, 4) || !fn) return false;
        dead = reinterpret_cast<bool(__thiscall*)(void*)>(fn)(reinterpret_cast<void*>(static_cast<uintptr_t>(entity)));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
const char* TargetKind(uint32_t entity) {
    if (entity && entity == LocalCampaignPlayer()) return "our Isaac";
    if (IsBotEntity(entity)) return "a bot";
    if (IsGhostPlayer(entity)) return "a partner's Isaac";
    return "not a player";
}
void OnPlayerDeadCheck(SafetyHookContext& ctx) {
    InterlockedIncrement(&checks);
    const uint32_t sm = static_cast<uint32_t>(ctx.ecx);
    cg::Situation s;
    s.enabled = enabled;
    uint32_t lm = 0, ref = 0, npc = 0;
    uint8_t flags = 0;
    s.multiplayerBit = Read(base + kLevelManagerRva, &lm, 4) && lm && Read(lm + kLmFlags, &flags, 1) && (flags & 2);
    s.hasTarget = Read(sm + kSmTarget, &ref, 4) && ref >= 0x10010;
    s.network = network;
    s.bots = AnyBot();
    s.respawnMap = respawn::OnRespawnMap();
    s.survival = play::SurvivalMode();
    const uint32_t target = s.hasTarget ? ref - 0x10 : 0;
    // IsDead only when the answer matters; the original asks it again otherwise
    if (s.hasTarget && enabled && !s.multiplayerBit && cg::DeathGoesOn(s) && !IsDeadSafe(target, s.targetDead)) {
        InterlockedIncrement(&faults);
        return;
    }
    const cg::Verdict v = cg::Decide(s);
    InterlockedIncrement(&why[static_cast<unsigned>(v.why)]);
    if (v.action == cg::Action::Original) {
        InterlockedIncrement(&original);
        return;
    }
    ctx.eip = base + kFalseExitRva;   // bl is still 0 from the function's entry: "condition not met"
    if (v.why == cg::Why::TargetAlive) {
        InterlockedIncrement(&releasedAlive);
        return;
    }
    InterlockedIncrement(&released);
    uint32_t npcVtable = 0;
    if (Read(sm + kSmOwner, &npc, 4) && npc) Read(npc, &npcVtable, 4);
    char state[40] = "";
    scenekind::StateName(sm, state, sizeof(state));
    if (InterlockedIncrement(&lines) <= 30)
        gate::Event("grapple: necro %08X (vtable %08X) ends its grab on the dead %08X (%s) in state '%s': postGrapplePlayerDead refused, "
                    "it plays its post-grab clip and leaves (survival %d, respawn map %d, bots %d, network %d)",
                    npc, npcVtable, target, TargetKind(target), state[0] ? state : "?", s.survival ? 1 : 0, s.respawnMap ? 1 : 0,
                    s.bots ? 1 : 0, s.network ? 1 : 0);
    AcquireSRWLockExclusive(&followLock);
    unsigned slot = 0;
    for (unsigned i = 0; i < kFollows; ++i)
        if (!follows[i].sm) { slot = i; break; } else if (follows[i].at < follows[slot].at) slot = i;
    follows[slot] = Follow{sm, npc, target, GetTickCount() | 1};
    ReleaseSRWLockExclusive(&followLock);
}
// Five seconds on: did the grapple machine leave, or does it still sit in one of its states?
void CheckFollows() {
    const DWORD now = GetTickCount();
    AcquireSRWLockExclusive(&followLock);
    for (Follow& f : follows) {
        if (!f.sm || now - f.at < 5000) continue;
        uint32_t vtable = 0, owner = 0;
        char state[40] = "";
        const bool same = Read(f.sm, &vtable, 4) && vtable == base + kSmVtableRva && Read(f.sm + kSmOwner, &owner, 4) && owner == f.npc;
        if (!same) {
            InterlockedIncrement(&followGone);
            gate::Event("grapple: necro %08X 5 s after the release: its grapple machine %08X is gone (left the grab)", f.npc, f.sm);
        } else {
            scenekind::StateName(f.sm, state, sizeof(state));
            const bool stuck = std::strcmp(state, "postGrapplePlayerDead") == 0 || std::strcmp(state, "postGrappleBranch") == 0 ||
                               std::strcmp(state, "postGrappleAnim") == 0;
            InterlockedIncrement(stuck ? &followStill : &followLeft);
            gate::Event("grapple: necro %08X 5 s after the release: grapple machine %08X in '%s'%s", f.npc, f.sm, state[0] ? state : "?",
                        stuck ? " - STILL IN THE GRAB" : " (left the grab)");
        }
        f = Follow{};
    }
    ReleaseSRWLockExclusive(&followLock);
}
void Install(FILE* log, const std::string& ini) {
    enabled = GetPrivateProfileIntA("Coop", "ReleaseGrabsOnDeadVictims", 1, ini.c_str()) != 0;
    if (!enabled) {
        std::fprintf(log, "grapple release_dead_victims=0 (a grab that kills keeps its necro in postGrapplePlayerDead, as in single player)\n");
        return;
    }
    // the exit the hook jumps to: mov al,bl / pop ebx / ret 10h
    static const unsigned char kExit[] = {0x8A, 0xC3, 0x5B, 0xC2, 0x10, 0x00};
    // mov eax,[0201C0A4h] / mov dl,[eax+1Ch] / shr dl,1 / test dl,1 / jne +4Ah / mov eax,[ecx+74h]
    unsigned char site[18] = {0xA1, 0, 0, 0, 0, 0x8A, 0x50, 0x1C, 0xD0, 0xEA, 0xF6, 0xC2, 0x01, 0x75, 0x4A, 0x8B, 0x41, 0x74};
    const uint32_t lm = base + kLevelManagerRva;
    std::memcpy(site + 1, &lm, 4);
    unsigned char exitSeen[sizeof(kExit)]{}, table[4]{};
    // case 5 of the jump table at 0x01000C94 must point at the site
    const uint32_t tableEntry = base + 0xC00C94 + 5 * 4, siteVa = base + kCaseRva;
    const bool exitOk = Read(base + kFalseExitRva, exitSeen, sizeof(exitSeen)) && std::memcmp(exitSeen, kExit, sizeof(kExit)) == 0;
    const bool tableOk = Read(tableEntry, table, 4) && std::memcmp(table, &siteVa, 4) == 0;
    if (!exitOk || !tableOk) {
        std::fprintf(log, "grapple release_dead_victims: false exit %s, jump table %s; not installed\n", exitOk ? "ok" : "MISMATCH",
                     tableOk ? "ok" : "MISMATCH");
        return;
    }
    installed = hook_site::InstallMid(log, "grapple DeadSpaceNPCGrappleSM condition 0x23 (victim dead)", siteVa, site, sizeof(site), OnPlayerDeadCheck, hook);
    std::fprintf(log, "grapple release_dead_victims=%d (a grab that kills plays its post-grab clip and leaves, as in multiplayer, whenever the level "
                      "goes on after the death)\n", installed ? 1 : 0);
}
void WriteDiagnostics(FILE* log) {
    if (!installed) return;
    CheckFollows();
    static LONG last = -1;
    const LONG state = released * 1000 + followStill * 100 + followLeft + followGone + faults + releasedAlive / 50 + original / 50;
    if (state == last) return;
    last = state;
    std::fprintf(log, "grapple checks=%ld released_dead=%ld released_alive=%ld original=%ld faults=%ld | why", checks, released, releasedAlive, original, faults);
    for (unsigned i = 0; i < static_cast<unsigned>(cg::Why::Count); ++i)
        if (why[i]) std::fprintf(log, " [%s]=%ld", cg::WhyName(static_cast<cg::Why>(i)), why[i]);
    std::fprintf(log, " | 5 s later: left=%ld gone=%ld still_in_grab=%ld\n", followLeft, followGone, followStill);
}
}  // namespace grapple
