// Dead Space 2 United by Richard Hafer.
// A Dead Space 1 zone as a loose DS2 stream, for testing the DS1 port ([ZoneTest], off by default).
//
// Built offline (E:\DS1_Work\ds1_to_ds2\streaming\REPORT.md): randomizer\<name>.str and .toc. Once per
// level (AutoLoad=1) or on the first press of Key the plugin asks for Root (the chapter TOC) and Stream from inside the stream manager's
// update, the way every loose stream of the randomizer loads (necro's update hook calls OnStreamUpdate),
// locks them, watches their status, looks for the ZoneRender by its GUID and logs everything. Key again
// (default K) puts the local Isaac on Spot and again back where he stood; positions after the jump show
// whether there is collision under him. At the level's exit the streams are unlocked and unloaded.
namespace zonetest {
bool enabled = false, hooked = false;
char rootName[128] = "", streamName[128] = "";
// Extra: retail streams the zone needs (the enemy characters), separated by ;
constexpr int kExtras = 4;
char extraName[kExtras][160]{};
uint32_t zoneGuid[4]{}, startSet[4]{};
bool haveStartSet = false;
int setKey = 'L';   // stage C: the DS1 stream set that loads the zone's neighbours
bool setKeyWas = false, setActivated = false;
float spot[3]{};
int key = 'K';
DWORD giveUpMs = 20000;
// stream manager side (necro's update hook thread)
volatile LONG wanted = 0, cancel = 0;
uint32_t rootHandle = 0, streamHandle = 0, extraHandle[kExtras]{};
// frame side
bool requestedThisLevel = false, done = false, there = false, keyWas = false, announced = false, autoLoad = false;
DWORD requestedAt = 0, jumpAt = 0;
int rootStatus = -1, streamStatus = -1, extraStatus[kExtras] = {-1, -1, -1, -1}, statusChanges = 0;
uint32_t zoneObject = 0;
float back[16]{}, jumpSpot[3]{};
unsigned samples = 0;
volatile LONG requests = 0, loads = 0, gaveUp = 0, found = 0, jumps = 0, drops = 0, faults = 0;
void Line(const char* format, ...) {
    char text[384];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    gate::Event("zonetest: %s", text);
}
int Filter(unsigned) { InterlockedIncrement(&faults); return EXCEPTION_EXECUTE_HANDLER; }

// From necro::OnLeaperStreamUpdate, with ECX the stream manager.
volatile LONG updateCalls = 0, servedByHook = 0, servedByTick = 0;
void Serve(uint32_t manager);
void OnStreamUpdate(uint32_t manager) {
    if (!enabled) return;
    InterlockedIncrement(&updateCalls);
    if (InterlockedCompareExchange(&wanted, 0, 1) == 1) {
        InterlockedIncrement(&servedByHook);
        Serve(manager);
        return;
    }
    void* const self = reinterpret_cast<void*>(static_cast<uintptr_t>(manager));
    using Load = uint32_t(__thiscall*)(void*, const char*, float, unsigned, const void*, const char*);
    using Lock = bool(__thiscall*)(void*, uint32_t);
    using Unlock = bool(__thiscall*)(void*, uint32_t);
    using Unload = void(__thiscall*)(void*, uint32_t);
    __try {
        if (InterlockedCompareExchange(&cancel, 0, 0)) {
            for (uint32_t* handle : {&extraHandle[0], &extraHandle[1], &extraHandle[2], &extraHandle[3], &streamHandle, &rootHandle}) {
                if (!*handle) continue;
                reinterpret_cast<Unlock>(base + necro::kStreamUnlock)(self, *handle);
                reinterpret_cast<Unload>(base + necro::kStreamUnload)(self, *handle);
                *handle = 0;
            }
            InterlockedExchange(&cancel, 0);
            InterlockedExchange(&wanted, 0);
            return;
        }
    } __except (Filter(GetExceptionCode())) {
    }
}
// The loads themselves, from the stream manager update or, when that does not run (it only ticks
// while the loader has work), from the frame tick the way the randomizer pool loads mid-game.
void Serve(uint32_t manager) {
    void* const self = reinterpret_cast<void*>(static_cast<uintptr_t>(manager));
    using Load = uint32_t(__thiscall*)(void*, const char*, float, unsigned, const void*, const char*);
    using Lock = bool(__thiscall*)(void*, uint32_t);
    __try {
        uint32_t tocs = 0;
        Read(manager + 0x130, &tocs, 4);
        if (tocs >= 31) return;   // 32 TOC slots at most
        if (rootName[0] && !rootHandle) {
            rootHandle = reinterpret_cast<Load>(base + necro::kStreamLoad)(self, rootName, 0.0f, 2, nullptr, nullptr);
            if (rootHandle) reinterpret_cast<Lock>(base + necro::kStreamLock)(self, rootHandle);
        }
        for (int i = 0; i < kExtras; ++i) {
            if (!extraName[i][0] || extraHandle[i]) continue;
            extraHandle[i] = reinterpret_cast<Load>(base + necro::kStreamLoad)(self, extraName[i], 0.0f, 2, nullptr, nullptr);
            if (extraHandle[i]) reinterpret_cast<Lock>(base + necro::kStreamLock)(self, extraHandle[i]);
        }
        if (streamName[0] && !streamHandle) {
            streamHandle = reinterpret_cast<Load>(base + necro::kStreamLoad)(self, streamName, 0.0f, 2, nullptr, nullptr);
            if (streamHandle) reinterpret_cast<Lock>(base + necro::kStreamLock)(self, streamHandle);
        }
        InterlockedIncrement(&loads);
    } __except (Filter(GetExceptionCode())) {
    }
}
// necro::DropOurStreams at the level's exit and the world's close (same thread rules as its own streams).
void Drop(uint32_t manager, uint32_t sim) {
    if (!enabled) return;
    unsigned n = 0;
    for (uint32_t* handle : {&extraHandle[0], &extraHandle[1], &extraHandle[2], &extraHandle[3], &streamHandle, &rootHandle}) {
        if (*handle && manager && necro::DropStream(manager, sim, *handle)) ++n;
        *handle = 0;
    }
    if (requestedThisLevel) Line("level exit: %u stream(s) unlocked and unloaded; summary root=%d stream=%d zone=%08X jumps=%ld", n, rootStatus, streamStatus,
                                 zoneObject, jumps);
    InterlockedExchangeAdd(&drops, static_cast<LONG>(n));
    requestedThisLevel = done = there = announced = setActivated = false;
    rootStatus = streamStatus = -1;
    for (int& e : extraStatus) e = -1;
    statusChanges = 0;
    zoneObject = 0;
    requestedAt = 0;
}
int StatusOf(uint32_t manager, uint32_t handle) {
    __try {
        return reinterpret_cast<int(__thiscall*)(void*, uint32_t)>(base + necro::kStreamStatus)(reinterpret_cast<void*>(static_cast<uintptr_t>(manager)), handle);
    } __except (Filter(GetExceptionCode())) {
        return -9;
    }
}
void SampleFall(DWORD now) {
    static const DWORD kAt[4] = {500, 1000, 2000, 5000};
    if (!there || samples >= 4 || now - jumpAt < kAt[samples]) return;
    float p[3]{};
    const uint32_t local = LocalSlotZeroEntity();
    if (!local || !Read(local + mpmap::kPlayerPos, p, sizeof(p))) return;
    const float drop = jumpSpot[1] - p[1];
    Line("after the jump %lu ms: Isaac at (%.2f %.2f %.2f), %.2f m below the spot%s", static_cast<unsigned long>(kAt[samples]), p[0], p[1], p[2], drop,
         samples == 3 ? (drop > 3.0f ? " -> NO collision under him" : " -> he stands: collision works") : "");
    ++samples;
}
void Jump(DWORD now) {
    const uint32_t local = LocalSlotZeroEntity();
    if (!local) return;
    alignas(16) float matrix[16]{};
    if (!there) {
        if (!Read(local + mpmap::kPlayerPos - 0x30, matrix, 64)) return;
        std::memcpy(back, matrix, sizeof(back));
        matrix[12] = spot[0];
        matrix[13] = spot[1];
        matrix[14] = spot[2];
        matrix[15] = 1.0f;
        std::memcpy(jumpSpot, spot, sizeof(jumpSpot));
    } else {
        std::memcpy(matrix, back, sizeof(matrix));
    }
    const int placed = mpmap::PlaceRaw(local, matrix);
    mpmap::AimFromBody(local, "zone test");
    there = !there;
    jumpAt = now;
    samples = 0;
    InterlockedIncrement(&jumps);
    Line("%s: placed=%d (2 body and movement, 1 body only, 0/-1 failed) at (%.2f %.2f %.2f); zone stream status %d, ZoneRender %08X",
         there ? "to the DS1 zone" : "back", placed, matrix[12], matrix[13], matrix[14], streamStatus, zoneObject);
}
// Every frame on the game thread.
void Tick(DWORD now) {
    if (!enabled || !hooked) return;
    if (!inLevel) return;
    uint32_t manager = 0;
    if (!Read(base + necro::kStreamManager, &manager, 4) || !manager) return;
    const bool down = key > 0 && key < 256 && necro::GameWindowFocused() && (GetAsyncKeyState(key) & 0x8000) != 0;
    const bool pressed = down && !keyWas;
    keyWas = down;
    // AutoLoad=0: nothing loads until the key is pressed once in this level
    if (!requestedThisLevel && (autoLoad || pressed)) {
        requestedThisLevel = true;
        requestedAt = now ? now : 1;
        InterlockedIncrement(&requests);
        uint32_t tocs = 0;
        Read(manager + 0x130, &tocs, 4);
        Line("asking for root '%s' and stream '%s' (TOCs registered now %u of 32)", rootName, streamName, tocs);
        InterlockedExchange(&wanted, 1);
    }
    // the stream manager update did not take the request within half a second: ask from here
    if (requestedThisLevel && now - requestedAt > 500 && InterlockedCompareExchange(&wanted, 0, 1) == 1) {
        InterlockedIncrement(&servedByTick);
        Line("the stream manager update did not run (%ld calls so far): requests made from the frame tick", updateCalls);
        Serve(manager);
    }
    if (!done) {
        auto watch = [&](uint32_t handle, int& last, const char* what) {
            if (!handle) return;
            const int s = StatusOf(manager, handle);
            if (s != last && statusChanges < 16) {
                ++statusChanges;
                Line("%s handle %08X status %d -> %d after %lu ms", what, handle, last, s, static_cast<unsigned long>(now - requestedAt));
            }
            last = s;
        };
        watch(rootHandle, rootStatus, "root");
        for (int i = 0; i < kExtras; ++i) watch(extraHandle[i], extraStatus[i], "extra");
        watch(streamHandle, streamStatus, "stream");
        if (streamStatus == 3 && !zoneObject) {
            zoneObject = mirror::ObjectByGuid(zoneGuid);
            if (zoneObject) {
                uint32_t vtable = 0;
                float pos[3]{};
                Read(zoneObject, &vtable, 4);
                Read(zoneObject + 0xC0, pos, sizeof(pos));
                InterlockedIncrement(&found);
                Line("ZoneRender %08X-%08X found: object %08X vtable %08X at (%.2f %.2f %.2f)", zoneGuid[0], zoneGuid[1], zoneObject, vtable, pos[0], pos[1], pos[2]);
                done = true;
            }
        }
        if (!done && requestedThisLevel && now - requestedAt > giveUpMs) {
            done = true;
            InterlockedIncrement(&gaveUp);
            uint32_t tocs = 0;
            Read(manager + 0x130, &tocs, 4);
            Line("gave up after %lu ms: root status %d, stream status %d, handles %08X/%08X, TOCs %u, ZoneRender %s; streams released", static_cast<unsigned long>(giveUpMs),
                 rootStatus, streamStatus, rootHandle, streamHandle, tocs, zoneObject ? "found" : "NOT found");
            InterlockedExchange(&wanted, 0);
            uint32_t sim = 0;
            Read(base + necro::kSimManager, &sim, 4);
            for (uint32_t* handle : {&extraHandle[0], &extraHandle[1], &extraHandle[2], &extraHandle[3], &streamHandle, &rootHandle}) {
                if (*handle) necro::DropStream(manager, sim, *handle);
                *handle = 0;
            }
        }
    }
    if (pressed && requestedThisLevel && now - requestedAt > 300) {
        if (there || streamStatus == 3) Jump(now);
        else {
            notice::Show(done ? "DS1 ZONE DID NOT LOAD (SEE LOG)" : "DS1 ZONE STILL LOADING");
            Line("key pressed while the zone is not ready: stream status %d%s", streamStatus, done ? ", given up" : "");
        }
    } else if (pressed) {
        notice::Show("DS1 ZONE LOADING - PRESS AGAIN TO GO THERE");
    }
    if (!there && streamStatus == 3 && zoneObject && !announced) {
        announced = true;
        notice::Show("DS1 ZONE READY - PRESS THE KEY TO GO THERE");
    }
    // Stage C: inside the zone, SetKey activates the DS1 checkpoint stream set, so the game's own streaming
    // loads the neighbouring zones (the host level's rooms unload; going back afterwards finds them gone).
    const bool setDown = setKey > 0 && setKey < 256 && necro::GameWindowFocused() && (GetAsyncKeyState(setKey) & 0x8000) != 0;
    if (setDown && !setKeyWas && haveStartSet) {
        if (!there || !zoneObject) {
            notice::Show("GO INTO THE DS1 ZONE FIRST");
        } else if (!setActivated) {
            const uint32_t node = mirror::ObjectByGuid(startSet);
            if (node) {
                streams::ActivateLeave(node, 0);
                setActivated = true;
                notice::Show("DS1 NEIGHBOUR ZONES LOADING");
            }
            Line("stage C: stream set %08X-%08X-%08X-%08X %s", startSet[0], startSet[1], startSet[2], startSet[3],
                 node ? "activated (watch the SetDesired lines: DS1 members must show as known)" : "NOT found (is the chapter root loaded?)");
        }
    }
    setKeyWas = setDown;
    SampleFall(now);
}
bool ParseGuid(const char* text, uint32_t* out) {
    unsigned g[4]{};
    if (sscanf_s(text, "%8x-%8x-%8x-%8x", &g[0], &g[1], &g[2], &g[3]) != 4) return false;
    for (int i = 0; i < 4; ++i) out[i] = g[i];
    return true;
}
void Install(FILE* log, const std::string& ini) {
    const char* f = ini.c_str();
    enabled = GetPrivateProfileIntA("ZoneTest", "Enabled", 0, f) != 0;
    if (!enabled) { std::fprintf(log, "zone test off ([ZoneTest] Enabled=0)\n"); return; }
    char text[160]{};
    GetPrivateProfileStringA("ZoneTest", "Root", "", rootName, sizeof(rootName), f);
    GetPrivateProfileStringA("ZoneTest", "Stream", "", streamName, sizeof(streamName), f);
    {
        char list[kExtras * 160]{};
        GetPrivateProfileStringA("ZoneTest", "Extra", "", list, sizeof(list), f);
        int n = 0;
        for (char* part = list; part && *part && n < kExtras;) {
            char* end = std::strchr(part, ';');
            if (end) *end = 0;
            while (*part == ' ') ++part;
            if (*part) std::snprintf(extraName[n++], sizeof(extraName[0]), "%s", part);
            part = end ? end + 1 : nullptr;
        }
    }
    GetPrivateProfileStringA("ZoneTest", "Guid", "", text, sizeof(text), f);
    const bool guidOk = ParseGuid(text, zoneGuid);
    GetPrivateProfileStringA("ZoneTest", "Spot", "", text, sizeof(text), f);
    const bool spotOk = sscanf_s(text, "%f,%f,%f", &spot[0], &spot[1], &spot[2]) == 3;
    key = GetPrivateProfileIntA("ZoneTest", "Key", 'K', f);
    autoLoad = GetPrivateProfileIntA("ZoneTest", "AutoLoad", 0, f) != 0;
    GetPrivateProfileStringA("ZoneTest", "StartSet", "", text, sizeof(text), f);
    haveStartSet = text[0] && ParseGuid(text, startSet);
    setKey = GetPrivateProfileIntA("ZoneTest", "SetKey", 'L', f);
    const int ms = GetPrivateProfileIntA("ZoneTest", "GiveUpMs", 20000, f);
    giveUpMs = static_cast<DWORD>(ms < 3000 ? 3000 : ms > 120000 ? 120000 : ms);
    if (!necro::leaperUpdateHook) necro::InstallLeaperStreamUpdate(log);   // off with the necro sixth type: ours then
    hooked = static_cast<bool>(necro::leaperUpdateHook);
    if (!streamName[0] || !guidOk || !spotOk || !hooked) enabled = hooked && streamName[0] && guidOk && spotOk;
    std::fprintf(log, "zone test %s: root '%s' stream '%s' guid %s spot %s key %d give up %lu ms, stream update hook %s\n", enabled ? "ON" : "OFF (incomplete)", rootName,
                 streamName, guidOk ? "ok" : "MISSING", spotOk ? "ok" : "MISSING", key, static_cast<unsigned long>(giveUpMs), hooked ? "shared with necro" : "MISSING");
}
void WriteDiagnostics(FILE* log) {
    static LONG last = -1;
    const LONG now = requests + loads * 3 + gaveUp * 7 + found * 11 + jumps * 13 + drops * 17 + faults * 19;
    if (!enabled || now == last) return;
    last = now;
    std::fprintf(log, "zonetest requests=%ld loads=%ld (hook %ld, frame %ld, update calls %ld) gave_up=%ld zone_found=%ld jumps=%ld dropped=%ld faults=%ld root=%d stream=%d\n",
                 requests, loads, servedByHook, servedByTick, updateCalls, gaveUp, found, jumps, drops, faults, rootStatus, streamStatus);
}
}  // namespace zonetest
