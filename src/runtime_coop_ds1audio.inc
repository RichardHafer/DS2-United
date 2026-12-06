// Dead Space 2 United by Richard Hafer.
// The DS1 level's mix ([DS1Level] MainMix, part of the DS1 level, off with it).
//
// Every level starts on the LoadScreen submix states (LoadMixPatch in global_assets). Retail
// chapters leave them from Lua (MainCheckpoint, then SetMainMix: dsp/group/channel_state Main);
// the DS1 root carries SetAudioMix records that do the same. The first test of the level was
// silent, so this module logs every snapshot the engine applies and, when no Main or
// MainCheckpoint reached channel_state by 4 s after RUNNING, applies the Main states itself.
//
// MixerManager::ApplySnapshot (0x0072AE00, cdecl(interface, state), plain ret) forwards to the
// provider at [0x020467E8] (0x00733E60, thiscall, ret 8). The provider drops the call unless its
// flags +0x9E0, +0x9E1, +0x9E2 and +0x9E4 (submix patch active) are all set, then writes the state
// hash into the patch parameter named by the interface (0x007332B0, thiscall, ret 8, al = found).
namespace ds1audio {
constexpr uint32_t kMixerApplyRva = 0x32AE00, kProviderApplyRva = 0x333E60, kParamWriteRva = 0x3332B0;
constexpr uint32_t kParamWriteRet = 0x333EE2;   // return address inside the provider's ApplySnapshot
constexpr uint32_t kProviderPtrRva = 0x1C467E8;
const unsigned char kMixerApplyBytes[] = {0x8B, 0x44, 0x24, 0x08, 0x8B, 0x54, 0x24, 0x04, 0x8B, 0x0D};
const unsigned char kProviderApplyBytes[] = {0x83, 0xEC, 0x28, 0x57, 0x8B, 0xF9, 0x32, 0xC0, 0x38, 0x87, 0xE0, 0x09, 0x00, 0x00};
const unsigned char kParamWriteBytes[] = {0x53, 0x56, 0x8B, 0xF1, 0x32, 0xDB, 0x83, 0x7E, 0x10, 0x00};
constexpr DWORD kFallbackAfterMs = 4000, kRetryMs = 2000;
constexpr unsigned kMaxRetries = 10, kMaxReapplies = 3, kLinesPerLoad = 64;

bool enabled = false, installed = false;
safetyhook::InlineHook applyHook, writeHook;
thread_local int writeResult = 0;   // 0 no write, 1 parameter found, 2 parameter missing
volatile LONG applies = 0, dropped = 0, written = 0, missing = 0, ownApplies = 0, faults = 0, linesLost = 0;

// per load, written by the hook (any thread) and read by Tick (game thread)
SRWLOCK lock = SRWLOCK_INIT;
struct State {
    bool mainSeen = false;      // channel_state got Main or MainCheckpoint and the parameter was found
    char channel[32] = "";      // last channel_state written
    DWORD channelAt = 0;
    unsigned lines = 0;
};
State st;
bool own = false;   // our own calls, game thread only
DWORD loadRequest = 0, fallbackAt = 0, lastTry = 0;
unsigned tries = 0, reapplies = 0;
bool fallbackDone = false, fallbackOk = false;

void CopyText(char* out, size_t size, const char* text) {
    out[0] = 0;
    __try {
        size_t i = 0;
        for (; text && i + 1 < size && text[i]; ++i) out[i] = text[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::snprintf(out, size, "<bad %08X>", static_cast<unsigned>(reinterpret_cast<uintptr_t>(text)));
    }
}
bool SameNoCase(const char* a, const char* b) { return _stricmp(a, b) == 0; }
void Flags(uint32_t provider, uint8_t* f) {
    std::memset(f, 0, 5);
    if (provider) Read(provider + 0x9E0, f, 5);
}

void __fastcall OnApply(void* provider, void*, const char* iface, const char* state) {
    InterlockedIncrement(&applies);
    char i[32], s[32];
    CopyText(i, sizeof(i), iface);
    CopyText(s, sizeof(s), state);
    uint8_t f[5];
    const uint32_t p = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(provider));
    Flags(p, f);
    const uint32_t caller = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(_ReturnAddress()));
    writeResult = 0;
    applyHook.thiscall<void>(provider, iface, state);
    const int result = writeResult;
    InterlockedIncrement(result == 1 ? &written : result == 2 ? &missing : &dropped);
    bool log = false;
    AcquireSRWLockExclusive(&lock);
    if (result == 1 && SameNoCase(i, "channel_state")) {
        std::snprintf(st.channel, sizeof(st.channel), "%s", s);
        st.channelAt = GetTickCount();
        if (SameNoCase(s, "Main") || SameNoCase(s, "MainCheckpoint")) st.mainSeen = true;
    }
    const bool ours = ds1level::inOurLevel;
    if (ours && st.lines < kLinesPerLoad) { ++st.lines; log = true; }
    ReleaseSRWLockExclusive(&lock);
    if (!log) { if (ours) InterlockedIncrement(&linesLost); return; }
    ds1level::Line("mix %s %s = %s: %s (flags %u%u%u%u%u, caller %08X%s)", own ? "OWN" : "snapshot", i, s,
                   result == 1 ? "written" : result == 2 ? "NO such parameter in the patch" : "DROPPED (provider not ready)", f[0], f[1], f[2], f[3], f[4],
                   caller, caller == static_cast<uint32_t>(base + kMixerApplyRva + 0x15) ? " MixerManager" : "");
}

bool __fastcall OnParamWrite(void* table, void*, void* key, void* value) {
    const bool found = writeHook.thiscall<bool>(table, key, value);
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == base + kParamWriteRet) writeResult = found ? 1 : 2;
    return found;
}

__declspec(noinline) void Apply(const char* iface, const char* state) {
    __try {
        reinterpret_cast<void(__cdecl*)(const char*, const char*)>(base + kMixerApplyRva)(iface, state);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedIncrement(&faults);
    }
}
// SetMainMix of aud_global_logic.lua
bool ApplyMain(const char* why) {
    InterlockedIncrement(&ownApplies);
    own = true;
    const LONG before = InterlockedCompareExchange(&written, 0, 0);
    Apply("dsp_state", "Main");
    Apply("group_state", "Main");
    Apply("channel_state", "Main");
    own = false;
    const LONG count = InterlockedCompareExchange(&written, 0, 0) - before;
    ds1level::Line("mix: applied the Main states (%s): %ld of 3 written", why, count);
    return count == 3;
}

void ResetLoad(DWORD request) {
    loadRequest = request;
    fallbackAt = lastTry = 0;
    tries = reapplies = 0;
    fallbackDone = fallbackOk = false;
    AcquireSRWLockExclusive(&lock);
    st = State{};
    ReleaseSRWLockExclusive(&lock);
}

// game thread, after ds1level::Tick
void Tick(DWORD now) {
    if (!installed) return;
    if (!ds1level::inOurLevel || !ds1level::load.active) {
        if (loadRequest) ResetLoad(0);
        return;
    }
    if (ds1level::load.requestAt != loadRequest) ResetLoad(ds1level::load.requestAt);
    if (!ds1level::load.arrived) return;
    AcquireSRWLockShared(&lock);
    const bool mainSeen = st.mainSeen;
    char channel[32];
    std::snprintf(channel, sizeof(channel), "%s", st.channel);
    ReleaseSRWLockShared(&lock);
    const DWORD running = now - ds1level::load.runningAt;
    if (!fallbackDone) {
        if (running < kFallbackAfterMs) return;
        if (mainSeen) {
            fallbackDone = fallbackOk = true;
            ds1level::Line("mix: channel_state is '%s' %lu ms after RUNNING, the level's own mix records worked", channel, static_cast<unsigned long>(running));
            return;
        }
        if (lastTry && now - lastTry < kRetryMs) return;
        lastTry = now;
        uint8_t f[5];
        uint32_t provider = 0;
        Read(base + kProviderPtrRva, &provider, 4);
        Flags(provider, f);
        ds1level::Line("mix: no Main or MainCheckpoint on channel_state %lu ms after RUNNING (last '%s'), provider %08X flags %u%u%u%u%u", static_cast<unsigned long>(running),
                       channel[0] ? channel : "none since the load", provider, f[0], f[1], f[2], f[3], f[4]);
        fallbackOk = ApplyMain("fallback");
        if (fallbackOk || ++tries >= kMaxRetries) {
            fallbackDone = true;
            if (!fallbackOk) ds1level::Line("mix: gave up after %u tries; the level stays on '%s'", tries, channel[0] ? channel : "its load state");
        }
        return;
    }
    // something put the load screen states back while the level runs
    if (reapplies < kMaxReapplies && SameNoCase(channel, "LoadScreen") && now - lastTry >= kRetryMs) {
        lastTry = now;
        ++reapplies;
        ApplyMain("channel_state went back to LoadScreen while RUNNING");
    }
}

void Install(FILE* log, const std::string& ini) {
    const char* f = ini.c_str();
    enabled = ds1level::enabled && GetPrivateProfileIntA("DS1Level", "MainMix", 1, f) != 0;
    if (!enabled) {
        std::fprintf(log, "ds1audio off (%s)\n", ds1level::enabled ? "[DS1Level] MainMix=0" : "[DS1Level] Enabled=0");
        return;
    }
    unsigned char a[sizeof(kMixerApplyBytes)]{}, b[sizeof(kProviderApplyBytes)]{}, c[sizeof(kParamWriteBytes)]{};
    const bool aOk = Read(base + kMixerApplyRva, a, sizeof(a)) && std::memcmp(a, kMixerApplyBytes, sizeof(a)) == 0;
    const bool bOk = Read(base + kProviderApplyRva, b, sizeof(b)) && std::memcmp(b, kProviderApplyBytes, sizeof(b)) == 0;
    const bool cOk = Read(base + kParamWriteRva, c, sizeof(c)) && std::memcmp(c, kParamWriteBytes, sizeof(c)) == 0;
    std::fprintf(log, "ds1audio sig MixerManager::ApplySnapshot %08X %s, provider ApplySnapshot %08X %s, parameter write %08X %s\n",
                 static_cast<unsigned>(base + kMixerApplyRva), aOk ? "ok" : "MISMATCH", static_cast<unsigned>(base + kProviderApplyRva), bOk ? "ok" : "MISMATCH",
                 static_cast<unsigned>(base + kParamWriteRva), cOk ? "ok" : "MISMATCH");
    if (!aOk || !bOk || !cOk) {
        std::fprintf(log, "ds1audio NOT installed: no mix log and no Main fallback in the DS1 level\n");
        return;
    }
    writeHook = safetyhook::create_inline(reinterpret_cast<void*>(base + kParamWriteRva), reinterpret_cast<void*>(OnParamWrite));
    applyHook = safetyhook::create_inline(reinterpret_cast<void*>(base + kProviderApplyRva), reinterpret_cast<void*>(OnApply));
    installed = static_cast<bool>(writeHook) && static_cast<bool>(applyHook);
    std::fprintf(log, "ds1audio %s: snapshots logged in the DS1 level (%u lines per load), Main applied %lu ms after RUNNING when the level did not\n",
                 installed ? "installed" : "hook FAILED", kLinesPerLoad, static_cast<unsigned long>(kFallbackAfterMs));
}

void WriteDiagnostics(FILE* log) {
    if (!enabled) return;
    std::fprintf(log, "ds1audio installed=%d applies=%ld written=%ld missing=%ld dropped=%ld own=%ld faults=%ld lines_lost=%ld fallback_done=%d ok=%d tries=%u reapplies=%u\n",
                 installed ? 1 : 0, applies, written, missing, dropped, ownApplies, faults, linesLost, fallbackDone ? 1 : 0, fallbackOk ? 1 : 0, tries, reapplies);
}
}   // namespace ds1audio
