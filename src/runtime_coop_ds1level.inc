// Dead Space 2 United by Richard Hafer.
// Dead Space 1 chapter 1 as an own level ([DS1Level], off by default).
//
// The level is map "ds1_ch01" with the stream list "ds1_ch01.str", loaded by the game's own level
// change like the MP maps: GameMainLoop::RequestLevelChange (0x0040F870) stores both names, the
// LevelManager runs its states and LoadShared (0x0042C600) requests "<map>\<stream>", which loads
// the level TOC ds1_ch01\ds1_ch01.toc from the game folder. That TOC (built offline by
// E:\DS1_Work\ds1_to_ds2\level\make_ds1_level.py) holds the level root (DS1 StreamSets and DS1
// checkpoints as DS2 Checkpoints), the 27 zones and ds_2\ds_2_global as the root's parent, which
// brings the campaign Player, ZoneWorld and EquipCommands. LoadFromCheckpoint (0x0042DA00) then
// finds the checkpoint through the override this module sets and activates its StreamSet;
// Player::Init puts Isaac on the checkpoint's matrix.
//
// The module only starts the load (Key twice, in a level or in the main menu) and watches it:
// every LevelManager state, the files the loader opens, the TOC registration, the checkpoint the
// engine picks, its StreamSet members, Isaac's placement and whether he stands.
namespace ds1level {
bool enabled = false, holdSaves = true, giveKit = true, preflightOk = false, sigsOk = false;
char mapName[64] = "ds1_ch01", streamList[64] = "ds1_ch01.str";
uint32_t startCheckpoint[4] = {0x4453314Cu, 0x00030015u, 0x4C315344u, 0x52504843u};   // mm_g_checkpoint_workshop
// DS1's own start ("Kellion arriving", mm_checkpoint_initial) inside the se_1_1 scene zone; Start=kellion_arriving
const uint32_t kArrivingCheckpoint[4] = {0x4453314Cu, 0x00030014u, 0x4C315344u, 0x52504843u};
bool startArriving = false;
int key = 'K';   // K twice; F8 is the catch-up key
DWORD watchdogMs = 60000;

// engine anchors (RVAs, image base 0x400000)
constexpr uint32_t kLevelManager = 0x1C1C0A4, kLmState = 0x18, kLmFlags = 0x1C, kLmMap = 0x28, kLmStreams = 0x58;
constexpr uint32_t kStreamManager = 0x1C1C098, kTocCount = 0x130;
constexpr uint32_t kOverrideGuid = 0x1C91820, kDeathGuid = 0x1C8FCC4, kCheckpointArray = 0x1C90B18, kCheckpointCount = 0x1C91318;
constexpr uint32_t kCpGuid = 0x24, kCpPacket = 0x0C, kCpPosition = 0x90, kCpFlags = 0xA0;
constexpr uint32_t kSetMembers = 0x5C, kSetMemberStride = 0x18, kSetMemberCount = 0x4AC;
constexpr uint32_t kRunning = 16, kLoadCheckpoint = 11;
constexpr uint32_t kOurTag = 0x4453314Cu;   // record GUID word 0 of the generated chapter records

// --- log: a ring written from the game thread, the watcher and the file open hook ---
constexpr unsigned kRingLines = 512, kLineSize = 256;
constexpr LONG kLineBudget = 4000;
char ring[kRingLines][kLineSize]{};
unsigned ringHead = 0, ringCount = 0;
SRWLOCK ringLock = SRWLOCK_INIT;
volatile LONG linesWritten = 0, linesLost = 0;
DWORD startTick = 0;
volatile LONG requestTick = 0;
void Line(const char* format, ...) {
    if (InterlockedIncrement(&linesWritten) > kLineBudget) { InterlockedIncrement(&linesLost); return; }
    char text[kLineSize];
    const DWORD now = GetTickCount();
    const LONG at = InterlockedCompareExchange(&requestTick, 0, 0);
    int n = at ? std::snprintf(text, sizeof(text), "ds1level t=%lu.%03lu r=+%lu.%03lu ", (now - startTick) / 1000, (now - startTick) % 1000,
                               (now - static_cast<DWORD>(at)) / 1000, (now - static_cast<DWORD>(at)) % 1000)
               : std::snprintf(text, sizeof(text), "ds1level t=%lu.%03lu ", (now - startTick) / 1000, (now - startTick) % 1000);
    if (n < 0) n = 0;
    va_list args;
    va_start(args, format);
    std::vsnprintf(text + n, sizeof(text) - n, format, args);
    va_end(args);
    AcquireSRWLockExclusive(&ringLock);
    if (ringCount == kRingLines) { ringHead = (ringHead + 1) % kRingLines; --ringCount; InterlockedIncrement(&linesLost); }
    std::memcpy(ring[(ringHead + ringCount) % kRingLines], text, kLineSize);
    ++ringCount;
    ReleaseSRWLockExclusive(&ringLock);
}
int Filter(unsigned) { return EXCEPTION_EXECUTE_HANDLER; }

bool GuidZero(const uint32_t* g) { return !(g[0] | g[1] | g[2] | g[3]); }
// GetDeathCheckpointId's "none" value (LevelManager::GetCheckpoint 0x00429B80)
bool GuidSentinel(const uint32_t* g) { return g[0] == 0xBADBADBAu && g[1] == 0xBEEFBEEFu && g[2] == 0xEAC15A55u && g[3] == 0x91100911u; }
bool OurCheckpointGuid(const uint32_t* g) { return g[0] == kOurTag && (g[1] >> 16) == 3 && g[2] == 0x4C315344u && g[3] == 0x52504843u; }
uint32_t StreamHash(const uint32_t* g) {
    uint32_t h = 0;
    for (int i = 0; i < 4; ++i) h = h * 33u + g[i];
    return h;
}
bool ParseGuid(const char* text, uint32_t* out) {
    unsigned g[4]{};
    if (sscanf_s(text, "%8x-%8x-%8x-%8x", &g[0], &g[1], &g[2], &g[3]) != 4) return false;
    for (int i = 0; i < 4; ++i) out[i] = g[i];
    return true;
}
bool ContainsNoCase(const char* text, const char* needle) {
    const size_t n = std::strlen(needle);
    for (; *text; ++text)
        if (_strnicmp(text, needle, n) == 0) return true;
    return false;
}

// --- the level files, checked at start ---
struct Entry { uint32_t identity; uint32_t contentSize; char name[96]; bool file; uint32_t fileBytes; };
constexpr unsigned kMaxEntries = 64;
Entry entries[kMaxEntries]{};
unsigned entryCount = 0;
char gameDir[MAX_PATH] = "";
char rootName[96] = "";
uint32_t rootIdentity = 0;
const char* NameOf(uint32_t identity) {
    for (unsigned i = 0; i < entryCount; ++i)
        if (entries[i].identity == identity && identity) {
            const char* last = std::strrchr(entries[i].name, '\\');
            return last ? last + 1 : entries[i].name;
        }
    return "?";
}
bool Preflight(FILE* log) {
    char exe[MAX_PATH]{};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    if (char* slash = std::strrchr(exe, '\\')) *slash = 0;
    std::snprintf(gameDir, sizeof(gameDir), "%s", exe);
    char stem[64]{};
    std::snprintf(stem, sizeof(stem), "%s", streamList);
    if (char* dot = std::strrchr(stem, '.')) *dot = 0;
    std::snprintf(rootName, sizeof(rootName), "%s\\%s", mapName, stem);
    char path[MAX_PATH]{};
    std::snprintf(path, sizeof(path), "%s\\%s.toc", gameDir, rootName);
    std::vector<unsigned char> data;
    if (FILE* f = nullptr; fopen_s(&f, path, "rb") == 0 && f) {
        unsigned char buffer[4096];
        size_t got = 0;
        while ((got = std::fread(buffer, 1, sizeof(buffer), f)) > 0 && data.size() < (1u << 20)) data.insert(data.end(), buffer, buffer + got);
        std::fclose(f);
    } else {
        std::fprintf(log, "ds1level preflight: level TOC %s is MISSING (install ds1_ch01\\ from E:\\DS1_Work\\ds1_to_ds2\\level\\out)\n", path);
        return false;
    }
    auto u32 = [&](size_t at) { uint32_t v = 0; if (at + 4 <= data.size()) std::memcpy(&v, &data[at], 4); return v; };
    auto u16 = [&](size_t at) { uint16_t v = 0; if (at + 2 <= data.size()) std::memcpy(&v, &data[at], 2); return v; };
    if (data.size() < 16 || u32(0) != 0x9CBA7B28u || u32(4) != 10) {
        std::fprintf(log, "ds1level preflight: %s is not a version 10 TOC (%u bytes)\n", path, static_cast<unsigned>(data.size()));
        return false;
    }
    const unsigned n = u16(8);
    bool ok = true, rootSeen = false;
    unsigned present = 0, archive = 0;
    unsigned long long bytes = 0;
    entryCount = 0;
    for (unsigned i = 0; i < n && entryCount < kMaxEntries; ++i) {
        const size_t d = 0x10 + 0x14 * i;
        const uint32_t pair = u32(d), size = u32(d + 4), name = u32(pair + 4);
        Entry& e = entries[entryCount++];
        e = Entry{u32(pair), size, "", false, 0};
        for (size_t k = 0; k + 1 < sizeof(e.name) && name + k < data.size() && data[name + k]; ++k) e.name[k] = static_cast<char>(data[name + k]);
        if (!_stricmp(e.name, rootName)) { rootSeen = true; rootIdentity = e.identity; }
        // streams of the game's own archives (the campaign's ds_2_global) are not loose files
        if (!_strnicmp(e.name, "ds_2\\", 5)) { ++archive; continue; }
        char file[MAX_PATH]{};
        std::snprintf(file, sizeof(file), "%s\\%s.str", gameDir, e.name);
        WIN32_FILE_ATTRIBUTE_DATA attr{};
        if (GetFileAttributesExA(file, GetFileExInfoStandard, &attr) && !(attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            e.file = true;
            e.fileBytes = attr.nFileSizeLow;
            bytes += attr.nFileSizeLow;
            ++present;
            if (attr.nFileSizeHigh || attr.nFileSizeLow % 131072 || attr.nFileSizeLow < e.contentSize) {
                ok = false;
                std::fprintf(log, "ds1level preflight: %s has %lu bytes, content size %lu: not a stream of this TOC\n", file,
                             static_cast<unsigned long>(attr.nFileSizeLow), static_cast<unsigned long>(e.contentSize));
            }
        } else {
            ok = false;
            std::fprintf(log, "ds1level preflight: stream file MISSING: %s (identity %08X)\n", file, e.identity);
        }
    }
    if (!rootSeen) {
        ok = false;
        std::fprintf(log, "ds1level preflight: the engine asks for '%s', but no descriptor of %s has that name\n", rootName, path);
    }
    std::fprintf(log, "ds1level preflight: TOC %s, %u descriptors, root '%s' identity %08X, %u loose stream(s) present (%llu bytes), %u from the game archives: %s\n",
                 path, n, rootName, rootIdentity, present, bytes, archive, ok ? "ok" : "PROBLEMS (the level would not load)");
    // the ZoneTest chapter TOC names the same zone identities; both registered would be ambiguous
    char old[MAX_PATH]{};
    std::snprintf(old, sizeof(old), "%s\\randomizer\\ds1_ch01.toc", gameDir);
    if (GetFileAttributesA(old) != INVALID_FILE_ATTRIBUTES && zonetest::enabled)
        std::fprintf(log, "ds1level preflight: WARNING [ZoneTest] is on and %s exists: its zones share identities with the level; turn ZoneTest off for this test\n", old);
    return ok;
}

// --- signatures: what the module calls or reads ---
struct Site { const char* name; uint32_t rva; unsigned char bytes[17]; unsigned size; bool required; };
const Site kSites[] = {
    {"GameMainLoop::RequestLevelChange", 0xF870, {0x8B, 0x44, 0x24, 0x04, 0x56, 0x57, 0x8B, 0xF9, 0x8D, 0x77, 0x04, 0x85, 0xC0}, 13, true},
    {"Checkpoint::Find", 0x786C30, {0x51, 0x8B, 0x15, 0x20, 0x18, 0x09, 0x02, 0xA1, 0x28, 0x18, 0x09, 0x02}, 12, true},
    {"Checkpoint::Find default scan", 0x786CE0, {0x8B, 0x0C, 0x85, 0x18, 0x0B, 0x09, 0x02, 0xF6, 0x81, 0xA0, 0x00, 0x00, 0x00, 0x01}, 14, true},
    {"Checkpoint::GetStreamSet", 0x775730, {0x8B, 0x41, 0x0C, 0xC3}, 4, true},
    {"Checkpoint::GetMatrix", 0x775740, {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0, 0x8B, 0x45, 0x08, 0x0F, 0x28, 0x41, 0x60}, 13, false},
    {"LevelManager::LoadShared", 0x2C600, {0x81, 0xEC, 0x40, 0x01, 0x00, 0x00, 0x53, 0x55, 0x8B, 0xE9, 0xC7, 0x45, 0x18, 0x07, 0x00, 0x00, 0x00}, 17, false},
    {"LevelManager::LoadSharedTOC", 0x2C4C0, {0x83, 0xEC, 0x14, 0x53, 0x57, 0x8B, 0xF9, 0x8A, 0x5F, 0x1C, 0xC7, 0x47, 0x18, 0x06}, 14, false},
    {"LevelManager::LoadFromCheckpoint", 0x2DA00, {0xA1, 0x9C, 0xC0, 0x01, 0x02, 0x56, 0x8B, 0xF1}, 8, false},
};
bool CheckSites(FILE* log) {
    bool ok = true;
    for (const Site& s : kSites) {
        unsigned char actual[17]{};
        const bool match = Read(base + s.rva, actual, s.size) && std::memcmp(actual, s.bytes, s.size) == 0;
        if (!match && s.required) ok = false;
        std::fprintf(log, "ds1level sig %-36s %08X %s%s\n", s.name, static_cast<unsigned>(base + s.rva), match ? "ok" : "MISMATCH", s.required ? "" : " (read only)");
    }
    return ok;
}

// --- engine state ---
uint32_t LmState(uint32_t* flags = nullptr) {
    uint32_t lm = 0, state = 0xFFFFFFFFu, f = 0;
    if (Read(base + kLevelManager, &lm, 4) && lm) { Read(lm + kLmState, &state, 4); Read(lm + kLmFlags, &f, 2); }
    if (flags) *flags = f & 0xFFFF;
    return state;
}
void LmString(uint32_t offset, char* out, size_t size) {
    uint32_t lm = 0, text = 0;
    out[0] = 0;
    char buffer[96]{};
    if (Read(base + kLevelManager, &lm, 4) && lm && Read(lm + offset, &text, 4) && text && Read(text, buffer, sizeof(buffer) - 1))
        std::snprintf(out, size, "%s", buffer);
}
uint32_t TocCount() {
    uint32_t manager = 0, count = 0;
    return Read(base + kStreamManager, &manager, 4) && manager && Read(manager + kTocCount, &count, 4) ? count : 0;
}
const char* StateName(uint32_t s) {
    static const char* const names[] = {"NO_LEVEL", "LOAD_TEXT_ASSETS", "LOAD_LOADING_SCREEN", "FETCH_MP_TUNING", "SWAP_DISC",
                                        "LOAD_GLOBAL_SHARED", "LOAD_SHARED_TOC", "LOAD_SHARED", "LOAD_PLAYER_ANIMS",
                                        "LOAD_MPWEAPONSTREAMS", "LOAD_MPUNIFORMSTREAMS", "LOAD_CHECKPOINT", "LOADING_COMPLETE",
                                        "WAIT_FOR_REFLECTABLES", "LOAD_MPSKINSTREAMS", "WAIT_FOR_COMMAND", "RUNNING"};
    return s < sizeof(names) / sizeof(names[0]) ? names[s] : "?";
}
int StatusOfIdentity(uint32_t identity, uint32_t* handleOut = nullptr) {
    const uint32_t handle = identity ? mpmap::LookupStream(identity) : 0;
    if (handleOut) *handleOut = handle;
    return handle ? StreamStatus(handle) : -9;
}
bool InMainMenu() {
    char map[64] = "", stream[64] = "";
    return !level::CurrentMap(map, sizeof(map), stream, sizeof(stream)) || _strnicmp(map, "frontend", 8) == 0;
}
bool OurMapCurrent() {
    char map[64] = "", stream[64] = "";
    return level::CurrentMap(map, sizeof(map), stream, sizeof(stream)) && !_stricmp(map, mapName);
}

// --- the watcher: LevelManager states with times, memory reads only ---
volatile LONG armedUntil = 0;   // tick until which the watcher samples fast and the file opens are logged
volatile LONG statesLogged = 0, opensLogged = 0, opensDropped = 0;
volatile LONG stateMirror = -1;
void Arm(DWORD now, DWORD ms) {
    const LONG until = static_cast<LONG>(now + ms);
    const LONG was = InterlockedCompareExchange(&armedUntil, 0, 0);
    if (!was || static_cast<LONG>(until - was) > 0) InterlockedExchange(&armedUntil, until);
}
bool Armed(DWORD now) {
    const LONG until = InterlockedCompareExchange(&armedUntil, 0, 0);
    return until && static_cast<LONG>(static_cast<DWORD>(until) - now) > 0;
}
DWORD WINAPI Watcher(void*) {
    uint32_t last = 0xFFFFFFFEu, lastFlags = 0, lastTocs = 0;
    DWORD since = GetTickCount();
    for (;;) {
        const bool fast = Armed(GetTickCount());
        Sleep(fast ? 20 : 250);
        if (!fast) { last = 0xFFFFFFFEu; continue; }
        const DWORD now = GetTickCount();
        uint32_t flags = 0;
        const uint32_t state = LmState(&flags);
        const uint32_t tocs = TocCount();
        InterlockedExchange(&stateMirror, static_cast<LONG>(state));
        if (state != last || flags != lastFlags) {
            char map[96] = "", streams[96] = "";
            LmString(kLmMap, map, sizeof(map));
            LmString(kLmStreams, streams, sizeof(streams));
            if (InterlockedIncrement(&statesLogged) <= 400)
                Line("loader %s (%d) -> %s (%d) after %lu ms, flags %04X, TOCs %u, level manager map '%s' streams '%s'", last == 0xFFFFFFFEu ? "(first sample)" : StateName(last),
                     static_cast<int>(last), StateName(state), static_cast<int>(state), static_cast<unsigned long>(now - since), flags, tocs, map, streams);
            if (state != last) since = now;
            last = state;
            lastFlags = flags;
            lastTocs = tocs;
        } else if (tocs != lastTocs) {
            if (InterlockedIncrement(&statesLogged) <= 400) Line("TOCs registered %u -> %u in %s", lastTocs, tocs, StateName(state));
            lastTocs = tocs;
        }
    }
}

// --- the file opens of the loader (runtime_coop_gamemode.inc OnOpen calls this) ---
void NoteOpen(const char* path) {
    if (!enabled || !Armed(GetTickCount())) return;
    // engine string: bounded byte copy, no CRT call on foreign memory
    char copy[160]{};
    if (!path) {
        std::snprintf(copy, sizeof(copy), "(null)");
    } else {
        __try {
            for (size_t i = 0; i + 1 < sizeof(copy) && path[i]; ++i) copy[i] = path[i];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            std::snprintf(copy, sizeof(copy), "(unreadable)");
        }
    }
    if (InterlockedIncrement(&opensLogged) > 300) { InterlockedIncrement(&opensDropped); return; }
    const bool ours = ContainsNoCase(copy, mapName) || ContainsNoCase(copy, "ds_2_global");
    Line("open '%s' thread %lu%s", copy, GetCurrentThreadId(), ours ? "  <- level" : "");
}

// --- per load, game thread ---
struct Load {
    bool active = false, sawLoading = false, rootChecked = false, checkpointReported = false, arrived = false, kitDone = false, watchdogSaid = false;
    DWORD requestAt = 0, runningAt = 0, lastMemberReport = 0, lastStatus = 0;
    unsigned memberReports = 0, statusLines = 0, samples = 0, placements = 0;
    DWORD lastPlace = 0, steadySince = 0;
    bool holdDone = false, suitsDone = false;
    uint32_t lastState = 0xFFFFFFFEu, player = 0, chosen = 0;
    float startPos[3]{}, checkpointPos[3]{};
    DWORD helmetOpenUntil = 0;   // the opening keeps the helmet off while the new RIG comes on
    unsigned helmetReopened = 0;
};
Load load;
bool inOurLevel = false, ourHold = false, ranOurLevel = false;
unsigned loadsSeen = 0;
volatile LONG starts = 0, refusals = 0, arrivals = 0, kits = 0, placedOk = 0, placedFar = 0, standing = 0, falling = 0, watchdogs = 0;
volatile LONG rootRegistered = 0, rootMissing = 0, overridesCleared = 0;

uint32_t ChosenCheckpoint(bool* byDeath) {
    uint32_t death[4]{};
    Read(base + kDeathGuid, death, 16);
    const bool none = GuidZero(death) || GuidSentinel(death);
    if (byDeath) *byDeath = !none;
    return checkpoint::FindCheckpoint(none ? nullptr : death);
}
void ReportMembers(uint32_t setNode, const char* why, bool everyMember) {
    uint32_t count = 0;
    if (!setNode || !Read(setNode + kSetMemberCount, &count, 4)) { Line("%s: stream set node %08X unreadable", why, setNode); return; }
    if (count > 46) count = 46;
    char compact[200] = "";
    size_t used = 0;
    unsigned loaded = 0, known = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t g[4]{};
        unsigned char hidden = 0;
        Read(setNode + kSetMembers + kSetMemberStride * i, g, 16);
        Read(setNode + kSetMembers + kSetMemberStride * i + 0x10, &hidden, 1);
        const uint32_t identity = StreamHash(g);
        uint32_t handle = 0;
        const int status = StatusOfIdentity(identity, &handle);
        if (handle) ++known;
        if (status == 3) ++loaded;
        if (everyMember)
            Line("  member %u %08X-%08X-%08X-%08X identity %08X %s: %s, status %d%s", i, g[0], g[1], g[2], g[3], identity, NameOf(identity),
                 handle ? "registered" : "NO TOC KNOWS IT (the zone set skips it)", status, hidden ? ", spawn hidden" : "");
        else if (used + 24 < sizeof(compact)) {
            const int w = std::snprintf(compact + used, sizeof(compact) - used, " %.12s=%d", NameOf(identity), status);
            if (w > 0) used += static_cast<size_t>(w);
        }
    }
    Line("%s: %u member(s), %u registered, %u loaded (status 3)%s%s", why, count, known, loaded, everyMember ? "" : ":", compact);
}
void ReportCheckpoint(const char* why) {
    uint32_t over[4]{}, death[4]{}, count = 0;
    Read(base + kOverrideGuid, over, 16);
    Read(base + kDeathGuid, death, 16);
    Read(base + kCheckpointCount, &count, 4);
    unsigned ours = 0, defaults = 0;
    int overrideAt = -1;
    char defaultList[160] = "";
    size_t used = 0;
    for (uint32_t i = 0; i < count && i < 512; ++i) {
        uint32_t cp = 0, g[4]{}, flags = 0;
        if (!Read(base + kCheckpointArray + 4 * i, &cp, 4) || !cp || !Read(cp + kCpGuid, g, 16)) continue;
        Read(cp + kCpFlags, &flags, 4);
        if (OurCheckpointGuid(g)) ++ours;
        if (!GuidZero(over) && std::memcmp(g, over, 16) == 0) overrideAt = static_cast<int>(i);
        if (flags & 1) {
            ++defaults;
            if (used + 22 < sizeof(defaultList)) {
                const int w = std::snprintf(defaultList + used, sizeof(defaultList) - used, " %08X-%08X", g[0], g[1]);
                if (w > 0) used += static_cast<size_t>(w);
            }
        }
    }
    Line("%s: override %08X-%08X-%08X-%08X (%s), death %08X-%08X-%08X-%08X%s; static checkpoints %u, ours %u, defaults %u:%s", why, over[0], over[1], over[2], over[3],
         GuidZero(over) ? "none" : overrideAt >= 0 ? "registered" : "NOT REGISTERED: Find falls back to the last default", death[0], death[1], death[2], death[3],
         GuidZero(death) || GuidSentinel(death) ? " (none)" : "", count, ours, defaults, defaultList);
    bool byDeath = false;
    const uint32_t chosen = ChosenCheckpoint(&byDeath);
    load.chosen = chosen;
    if (!chosen) {
        Line("%s: Checkpoint::Find gives NO checkpoint: LoadFromCheckpoint skips the stream set, no zone loads and Isaac has no floor", why);
        return;
    }
    uint32_t g[4]{}, packet = 0, setGuid[4]{}, flags = 0;
    float pos[3]{};
    Read(chosen + kCpGuid, g, 16);
    Read(chosen + kCpFlags, &flags, 4);
    Read(chosen + kCpPosition, pos, sizeof(pos));
    std::memcpy(load.checkpointPos, pos, sizeof(pos));
    const bool packetOk = Read(chosen + kCpPacket, &packet, 4) && packet && Read(packet, setGuid, 16);
    const uint32_t node = packetOk ? mirror::ObjectByGuid(setGuid) : 0;
    const bool wanted = std::memcmp(g, startCheckpoint, 16) == 0;
    Line("%s: the engine picks checkpoint %08X-%08X-%08X-%08X (%s%s, %s%s) at (%.2f %.2f %.2f), stream set %08X-%08X-%08X-%08X -> node %08X", why, g[0], g[1], g[2], g[3],
         byDeath ? "by the death checkpoint" : "by the override or default", flags & 1 ? ", default" : "", OurCheckpointGuid(g) ? "a DS1 checkpoint" : "NOT a DS1 checkpoint",
         wanted ? ", the configured start" : (OurCheckpointGuid(g) ? ", not the configured start" : ""), pos[0], pos[1], pos[2], setGuid[0], setGuid[1], setGuid[2], setGuid[3], node);
    if (!node) Line("%s: the checkpoint's stream set has no object: LoadFromCheckpoint would call StreamSet::Activate on nothing", why);
    else ReportMembers(node, "checkpoint stream set", true);
}
void ReportZones(const char* why) {
    char compact[220] = "";
    size_t used = 0;
    unsigned registered = 0, loaded = 0, zones = 0;
    for (unsigned i = 0; i < entryCount; ++i) {
        if (!entries[i].identity || entries[i].identity == rootIdentity) continue;
        ++zones;
        uint32_t handle = 0;
        const int status = StatusOfIdentity(entries[i].identity, &handle);
        if (handle) ++registered;
        if (status == 3) {
            ++loaded;
            if (used + 20 < sizeof(compact)) {
                const int w = std::snprintf(compact + used, sizeof(compact) - used, " %.14s", NameOf(entries[i].identity));
                if (w > 0) used += static_cast<size_t>(w);
            }
        }
    }
    uint32_t rootHandle = 0;
    const int rootStatus = StatusOfIdentity(rootIdentity, &rootHandle);
    Line("%s: root %s %s (status %d), zones %u, registered %u, loaded %u:%s", why, rootName, rootHandle ? "registered" : "NOT registered", rootStatus, zones, registered, loaded,
         compact);
}

void BeginLoad(DWORD now, const char* why) {
    load = Load{};
    load.active = true;
    load.requestAt = now;
    ++loadsSeen;
    InterlockedExchange(&linesWritten, 0);   // the line budget is per load
    InterlockedExchange(&statesLogged, 0);
    InterlockedExchange(&opensLogged, 0);
    InterlockedExchange(&requestTick, static_cast<LONG>(now ? now : 1));
    Arm(now, watchdogMs + 30000);
    Line("=== load %u of %s (%s): TOCs %u, state %s ===", loadsSeen, mapName, why, TocCount(), StateName(LmState()));
}
// The DS1 suits ([DS1Level] Ds1Suits): their Uniform records come with the level root, so they are
// registered after every load of the level (the uniform manager is rebuilt with each level), the way
// mpsuit::Register adds the MP suit: the record must be there, RegisterUniform, then FindUniform.
constexpr uint32_t kUniformManagerRva = 0x1C1C0DC, kSimManagerRva = 0x1C1C0A0, kRegisterUniformRva = 0xAD5DD0;
const unsigned char kRegisterUniformBytes[] = {0x83, 0xEC, 0x24, 0x53, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x34, 0x57, 0x8B, 0xF1, 0xB3, 0x01, 0xE8};
bool ds1Suits = true, level1Usable = false;
volatile LONG suitsRegistered = 0, suitsAlready = 0, suitsFailed = 0;
__declspec(noinline) bool SpawnInfoOf(uint32_t sim, const uint32_t* guid) {
    necro::SpawnInfo info{};
    __try {
        return necro::GetSpawnInfo(sim, info, guid);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
__declspec(noinline) bool CallRegisterUniform(uint32_t mgr, const uint32_t* guid, int& result) {
    __try {
        result = reinterpret_cast<int(__thiscall*)(void*, const uint32_t*)>(base + kRegisterUniformRva)(reinterpret_cast<void*>(static_cast<uintptr_t>(mgr)), guid) & 0xFF;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void RegisterDs1Suits() {
    level1Usable = false;
    uint32_t mgr = 0, sim = 0;
    unsigned char site[sizeof(kRegisterUniformBytes)]{};
    const bool siteOk = Read(base + kRegisterUniformRva, site, sizeof(site)) && std::memcmp(site, kRegisterUniformBytes, sizeof(site)) == 0;
    if (!siteOk || !Read(base + kUniformManagerRva, &mgr, 4) || !mgr || !Read(base + kSimManagerRva, &sim, 4) || !sim) {
        InterlockedAdd(&suitsFailed, coop_ds1suits::kCount);
        Line("DS1 suits: not registered (%s)", !siteOk ? "RegisterUniform bytes differ" : "no uniform or sim manager");
        return;
    }
    for (int i = 0; i < coop_ds1suits::kCount; ++i) {
        const uint32_t* guid = coop_ds1suits::kSuits[i].guid;
        const int before = coop_uniform::SuitIndex(guid);
        const bool record = before >= 0 || SpawnInfoOf(sim, guid);
        int result = -1;
        const bool callFaulted = before < 0 && record && !CallRegisterUniform(mgr, guid, result);
        const int after = coop_uniform::SuitIndex(guid);
        const coop_ds1suits::Reg r = coop_ds1suits::Classify(before, record, callFaulted, after);
        InterlockedIncrement(r == coop_ds1suits::Reg::Already ? &suitsAlready : coop_ds1suits::Usable(r) ? &suitsRegistered : &suitsFailed);
        if (i == coop_ds1suits::kLevel1) level1Usable = coop_ds1suits::Usable(r);
        Line("DS1 suit %s %08X-%08X-%08X-%08X: %s (index %d -> %d, RegisterUniform %d)", coop_ds1suits::kSuits[i].name, guid[0], guid[1], guid[2], guid[3],
             coop_ds1suits::RegName(r), before, after, result);
    }
}
// The DS1 level 1 RIG when it is registered here, else DS2's Engineering Suit; only over the patient suit.
const char* DressRig(uint32_t player, int& worn) {
    worn = bot::WornSuitIndex(player);
    const bool bare = worn < 0 || worn == bot::PatientSuit();
    if (!bare) return "kept";
    bool ds1Suit = coop_ds1suits::KitWearsDs1(ds1Suits, level1Usable);
    bool dressed = coop_uniform::BotDress(player, ds1Suit ? coop_ds1suits::kSuits[coop_ds1suits::kLevel1].guid : mpmap::kEngineeringSuit);
    if (ds1Suit && !dressed) {
        ds1Suit = false;
        dressed = coop_uniform::BotDress(player, mpmap::kEngineeringSuit);
    }
    return !dressed ? "suit change FAILED" : ds1Suit ? "DS1 Engineering RIG Level 1 requested" : "Engineering Suit requested";
}
void Kit(uint32_t player) {
    int worn = -1;
    const char* suit = DressRig(player, worn);
    uint32_t gunAt[bot::kGunKinds]{};
    int proxies = 0;
    const uint32_t guns = bot::CarriedGuns(player, gunAt, &proxies);
    if (!guns && !proxies) mpmap::GiveLoadout(player, true);
    mpmap::EnableModules(player);
    InterlockedIncrement(&kits);
    Line("kit for Isaac %08X: suit %s (%s), guns %X placeholders %d (%s), stasis and kinesis switched on", player, worn >= 0 ? bot::SuitName(worn) : "(none registered)",
         suit, guns, proxies, guns || proxies ? "kept" : "plasma cutter and ammo given");
}
// ds_2_global spawns Isaac during LOAD_SHARED, before our root registers its checkpoints, so
// Player::Init puts him on the last DS2 default checkpoint. After RUNNING he is moved onto ours and
// kept there until he has stood still on loaded floor for 2 s (zones stream in after RUNNING).
// The opening scene moves Isaac itself (pull-to-position, seat animation), but only after Nicole's video
// log and a 60 s timer; until a scripted sequence has him he stands on the arriving checkpoint, which has
// no floor under it (29.11.: he fell, the level restarted every 9 s and the scene never began). There the
// hold puts him back whenever he sinks, and lets go once a script takes him or after kArrivingHoldMs.
constexpr DWORD kArrivingHoldMs = 150000;
volatile LONG arrivingCatches = 0;
bool ChosenIsArriving() {
    uint32_t g[4]{};
    return load.chosen && Read(load.chosen + kCpGuid, g, 16) && std::memcmp(g, kArrivingCheckpoint, 16) == 0;
}
void HoldOnCheckpoint(DWORD now) {
    if (!load.player || load.player != LocalCampaignPlayer() || !load.chosen) { load.holdDone = true; return; }
    const bool scene = ChosenIsArriving();
    if (scene && load.placements && scenekind::localScripted) {
        load.holdDone = true;
        Line("checkpoint hold: the opening scene took Isaac after %lu ms (%u placement(s), %ld catch(es))", static_cast<unsigned long>(now - load.runningAt),
             load.placements, arrivingCatches);
        return;
    }
    if (now - load.runningAt > (scene ? kArrivingHoldMs : 30000)) {
        load.holdDone = true;
        Line("checkpoint hold ended after %lu s, %u placement(s)%s", static_cast<unsigned long>((now - load.runningAt) / 1000), load.placements,
             scene ? " (no script took Isaac on the arriving checkpoint)" : "");
        ReportZones("checkpoint hold end");
        return;
    }
    if (now - load.lastPlace < (scene && load.placements ? 30u : 250u)) return;
    float pos[3]{};
    if (!Read(load.player + mpmap::kPlayerPos, pos, sizeof(pos))) return;
    const float dx = pos[0] - load.checkpointPos[0], dy = pos[1] - load.checkpointPos[1], dz = pos[2] - load.checkpointPos[2];
    bool off = dx * dx + dz * dz > 4.0f || dy < -1.0f || dy > 3.0f;
    if (scene && load.placements) {
        // the scene may move him sideways (pull-to-position); only sinking is caught
        if (dy > -0.15f) return;
        InterlockedIncrement(&arrivingCatches);
        off = true;
    } else if (!off && scene) {
        off = true;   // placed once even when he spawned close by, so the catch has its reference
    }
    if (!off) {
        if (!load.steadySince) load.steadySince = now;
        if (now - load.steadySince >= 2000) {
            load.holdDone = true;
            Line("checkpoint hold done: Isaac stands at (%.2f %.2f %.2f) after %u placement(s)", pos[0], pos[1], pos[2], load.placements);
        }
        return;
    }
    load.steadySince = 0;
    alignas(16) float matrix[16]{};
    if (!Read(load.chosen + 0x60, matrix, sizeof(matrix)) || !std::isfinite(matrix[12]) || std::fabs(matrix[12] - load.checkpointPos[0]) > 1.0f ||
        std::fabs(matrix[14] - load.checkpointPos[2]) > 1.0f) {
        std::memset(matrix, 0, sizeof(matrix));
        matrix[0] = matrix[5] = matrix[10] = 1.0f;
        matrix[12] = load.checkpointPos[0]; matrix[13] = load.checkpointPos[1]; matrix[14] = load.checkpointPos[2];
    }
    matrix[3] = matrix[7] = matrix[11] = 0.0f;
    matrix[15] = 1.0f;
    matrix[13] += scene ? 0.05f : 0.3f;   // small on the arriving checkpoint: he is caught again and again
    const int placed = mpmap::PlaceRaw(load.player, matrix);
    load.lastPlace = now;
    ++load.placements;
    if (load.placements <= 3 || load.placements % 20 == 0)
        Line("checkpoint hold: Isaac at (%.2f %.2f %.2f) moved onto the checkpoint (%.2f %.2f %.2f): %s, placement %u", pos[0], pos[1], pos[2], matrix[12], matrix[13],
             matrix[14], placed == 2 ? "entity+cmc" : placed == 1 ? "entity only" : "FAULT", load.placements);
    if (scene && placed > 0 && load.placements == 1)
        Line("checkpoint hold: Kellion arriving start, Isaac is kept on the checkpoint until the opening scene takes him");
}

void Observe(DWORD now) {
    uint32_t flags = 0;
    const uint32_t state = LmState(&flags);
    if (state != load.lastState) {
        // a checkpoint restart in our level: a new load
        if (load.arrived && state != kRunning) BeginLoad(now, "restart inside the level");
        load.lastState = state;
    }
    // Right after the request the old level still runs: nothing of ours counts before the loader moves.
    if (!load.sawLoading) {
        if (state == kRunning || state == 0xFFFFFFFFu) {
            if (now - load.requestAt > 10000 && !load.watchdogSaid) {
                load.watchdogSaid = true;
                Line("the loader did not leave %s within 10 s of the request: the level change did not start", StateName(state));
            }
            return;
        }
        load.sawLoading = true;
    }
    if (!load.arrived) Arm(now, 5000);
    if (!load.rootChecked && state >= 7 && state != 0xFFFFFFFFu) {
        load.rootChecked = true;
        uint32_t handle = 0;
        const int status = StatusOfIdentity(rootIdentity, &handle);
        InterlockedIncrement(handle ? &rootRegistered : &rootMissing);
        Line("after LoadShared (%s): root %s identity %08X %s, status %d, TOCs %u", StateName(state), rootName, rootIdentity,
             handle ? "registered" : "NOT REGISTERED (TOC missing, unreadable, name mismatch or 32 TOCs)", status, TocCount());
    }
    if (state == kLoadCheckpoint && !load.checkpointReported) {
        load.checkpointReported = true;
        load.lastMemberReport = now;
        ReportCheckpoint("LOAD_CHECKPOINT");
    }
    if (state == kLoadCheckpoint && load.chosen && now - load.lastMemberReport >= 3000 && load.memberReports < 12) {
        load.lastMemberReport = now;
        ++load.memberReports;
        uint32_t packet = 0, setGuid[4]{};
        if (Read(load.chosen + kCpPacket, &packet, 4) && packet && Read(packet, setGuid, 16))
            ReportMembers(mirror::ObjectByGuid(setGuid), "still in LOAD_CHECKPOINT, members", false);
    }
    if (state == kRunning && !load.arrived) {
        load.arrived = true;
        load.runningAt = now;
        ranOurLevel = true;
        InterlockedIncrement(&arrivals);
        Arm(now, 20000);
        if (!load.checkpointReported) ReportCheckpoint("RUNNING (LOAD_CHECKPOINT was not seen)");
        ReportZones("RUNNING");
        load.player = LocalCampaignPlayer();
        float pos[3]{};
        if (load.player && Read(load.player + mpmap::kPlayerPos, pos, sizeof(pos))) {
            std::memcpy(load.startPos, pos, sizeof(pos));
            const float dx = pos[0] - load.checkpointPos[0], dy = pos[1] - load.checkpointPos[1], dz = pos[2] - load.checkpointPos[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            InterlockedIncrement(dist < 3.0f ? &placedOk : &placedFar);
            Line("RUNNING after %lu ms: Isaac %08X at (%.2f %.2f %.2f), %.2f m from the checkpoint%s", static_cast<unsigned long>(now - load.requestAt), load.player, pos[0], pos[1],
                 pos[2], dist, dist < 3.0f ? " (placed by Player::Init)" : " (NOT on the checkpoint)");
        } else {
            Line("RUNNING after %lu ms: NO local Isaac in PlayerManager slot 0 (ds_2_global's Player did not spawn?)", static_cast<unsigned long>(now - load.requestAt));
        }
    }
    if (load.arrived && load.player && load.samples < 4) {
        static const DWORD kAt[4] = {500, 1000, 2000, 5000};
        if (now - load.runningAt >= kAt[load.samples]) {
            float pos[3]{};
            if (load.player == LocalCampaignPlayer() && Read(load.player + mpmap::kPlayerPos, pos, sizeof(pos))) {
                const float drop = load.startPos[1] - pos[1];
                const bool last = load.samples == 3;
                if (last) InterlockedIncrement(drop > 3.0f ? &falling : &standing);
                Line("+%lu ms: Isaac at (%.2f %.2f %.2f), %.2f m below the arrival%s", static_cast<unsigned long>(kAt[load.samples]), pos[0], pos[1], pos[2], drop,
                     !last ? "" : drop > 3.0f ? " -> NO floor under him (collision or zone missing)" : " -> he stands: floor and collision work");
            }
            ++load.samples;
        }
    }
    if (load.arrived && !load.holdDone) HoldOnCheckpoint(now);
    if (ds1Suits && load.arrived && !load.suitsDone && now - load.runningAt >= 1000) {
        load.suitsDone = true;
        RegisterDs1Suits();
    }
    if (load.helmetOpenUntil && static_cast<LONG>(load.helmetOpenUntil - now) > 0) {
        bool open = true;
        const uint32_t player = LocalCampaignPlayer();
        if (player && helmet::ReadBit(player, open) && !open) {
            helmet::SetOpen(player, true);
            if (++load.helmetReopened <= 3) Line("kit: the new RIG closed the helmet; opened again for the opening");
        }
    } else if (load.helmetOpenUntil) {
        load.helmetOpenUntil = 0;
    }
    if (giveKit && load.arrived && !load.kitDone && now - load.runningAt >= 1500) {
        load.kitDone = true;
        // DS1 Isaac arrives unarmed; the kit comes with the load after the opening's level change
        // DS1 Isaac arrives in his RIG without a helmet and unarmed: the suit only (01.12.: he sat in
        // the opening in DS2's patient suit)
        if (ChosenIsArriving()) {
            int worn = -1;
            const uint32_t player = LocalCampaignPlayer();
            bool open = false;
            const bool known = player && helmet::ReadBit(player, open);
            const char* suit = player ? DressRig(player, worn) : "no local Isaac";
            if (known && open) load.helmetOpenUntil = now + 10000;
            Line("kit at the Kellion arriving start: suit only, %s (was %s), no guns; helmet %s", suit, worn >= 0 ? bot::SuitName(worn) : "(none registered)",
                 !known ? "unknown" : open ? "open, kept open for 10 s" : "closed");
        } else if (const uint32_t player = LocalCampaignPlayer()) Kit(player);
        else Line("kit: no local Isaac");
    }
    // a load that does not finish: one dump, then a short line every 15 s
    if (!load.arrived && now - load.requestAt >= watchdogMs && !load.watchdogSaid) {
        load.watchdogSaid = true;
        InterlockedIncrement(&watchdogs);
        char map[96] = "", streams[96] = "";
        LmString(kLmMap, map, sizeof(map));
        LmString(kLmStreams, streams, sizeof(streams));
        Line("WATCHDOG: %lu ms without RUNNING; state %s flags %04X, level manager map '%s' streams '%s', TOCs %u, change pending %d",
             static_cast<unsigned long>(now - load.requestAt), StateName(state), flags, map, streams, TocCount(), LevelChangePending() ? 1 : 0);
        ReportZones("WATCHDOG");
        if (state >= kLoadCheckpoint && state != 0xFFFFFFFFu) ReportCheckpoint("WATCHDOG");
        notice::Show("DS1 LEVEL LOAD STUCK - SEE THE LOG");
    }
    if (!load.arrived && load.watchdogSaid && now - load.lastStatus >= 15000 && load.statusLines < 8) {
        load.lastStatus = now;
        ++load.statusLines;
        Line("still loading: state %s, TOCs %u", StateName(state), TocCount());
    }
}

// --- start and leave ---
coop_shop::Edge keyEdge;
DWORD firstPressAt = 0;
char keyName[16] = "F8";
void NameKey() {
    if (key >= VK_F1 && key <= VK_F24) std::snprintf(keyName, sizeof(keyName), "F%d", key - VK_F1 + 1);
    else std::snprintf(keyName, sizeof(keyName), "KEY %d", key);
}
void Refuse(const char* why) {
    InterlockedIncrement(&refusals);
    Line("start REFUSED: %s", why);
    char text[96];
    std::snprintf(text, sizeof(text), "DS1 LEVEL: %s", why);
    for (char* c = text; *c; ++c) *c = static_cast<char>(std::toupper(static_cast<unsigned char>(*c)));
    notice::Show(text);
}
void Start(DWORD now) {
    const bool menu = InMainMenu();
    const uint32_t loop = level::GameMainLoop();
    const char* refusal = !preflightOk ? "level files missing (see the preflight lines)"
                        : !sigsOk ? "a game function differs from retail (see the sig lines)"
                        : !loop ? "no GameMainLoop"
                        : LevelChangePending() ? "a level change is already pending"
                        : mpmap::InVisit() ? "on an MP map visit, go back first"
                        : arena::state != arena::State::Off ? "an arena runs"
                        : NetRole() == 2 && peerTable.Count() ? "a connected client: the host starts levels"
                        : nullptr;
    if (refusal) { Refuse(refusal); return; }
    if (holdSaves && !mpmap::InstallHooks()) { Refuse("saves cannot be held ([MpMap] Enabled=0 or a save function differs)"); return; }
    char map[64] = "", stream[64] = "";
    level::CurrentMap(map, sizeof(map), stream, sizeof(stream));
    uint32_t overBefore[4]{}, death[4]{};
    Read(base + kOverrideGuid, overBefore, 16);
    Read(base + kDeathGuid, death, 16);
    const uint32_t tocs = TocCount();
    BeginLoad(now, menu ? "from the main menu" : "from a running level");
    bool ok = false;
    int step = 0;
    if (menu) {
        if (!mpmap::CheckLaunchSites()) { Line("main menu launch functions differ (see the mpmap launch sig lines)"); load.active = false; Refuse("main menu launch functions differ"); return; }
        ok = mpmap::LaunchCampaignRaw(loop, mapName, streamList, startCheckpoint, step);
    } else {
        level::Packet p{};
        std::snprintf(p.map, sizeof(p.map), "%s", mapName);
        std::snprintf(p.stream, sizeof(p.stream), "%s", streamList);
        std::memcpy(p.checkpoint, startCheckpoint, 16);
        ok = level::RequestChange(p);
    }
    uint32_t overAfter[4]{};
    Read(base + kOverrideGuid, overAfter, 16);
    if (ok && holdSaves) { mpmap::debugHold = true; ourHold = true; }
    InterlockedIncrement(ok ? &starts : &refusals);
    Line("request %s: map %s streams %s checkpoint %08X-%08X-%08X-%08X from '%s' (%s), %s%s; override %08X-%08X -> %08X-%08X, death %08X-%08X, TOCs %u, saves %s",
         ok ? "ACCEPTED" : "REFUSED by the game", mapName, streamList, startCheckpoint[0], startCheckpoint[1], startCheckpoint[2], startCheckpoint[3], map, stream,
         menu ? "main menu, new game recipe" : "level, the script's chapter change", menu ? (step == 8 ? ", all launch steps" : ", launch stopped early") : "",
         overBefore[0], overBefore[1], overAfter[0], overAfter[1], death[0], death[1], tocs, ok && holdSaves ? "held until the main menu" : "not held");
    if (menu) Line("main menu launch step %d of 8", step);
    if (ok) notice::Show("LOADING DEAD SPACE 1 - CHAPTER 1");
    else { load.active = false; notice::Show("DS1 LEVEL: THE GAME REFUSED THE LEVEL CHANGE"); }
}
void Leave(DWORD now) {
    if (LevelChangePending()) { Refuse("a level change is already pending"); return; }
    Line("leaving %s for the main menu on the key", mapName);
    const bool ok = mpmap::LaunchFrontendRaw();
    Line("main menu requested: %s", ok ? "ok" : "FAILED");
    (void)now;
}
void ClearOurOverride(const char* why) {
    uint32_t over[4]{};
    if (!Read(base + kOverrideGuid, over, 16) || !OurCheckpointGuid(over)) return;
    if (mpmap::ClearOverride(why)) { InterlockedIncrement(&overridesCleared); Line("checkpoint override %08X-%08X cleared (%s)", over[0], over[1], why); }
}

void Tick(DWORD now) {
    if (!enabled) return;
    // the key: twice within 3 s
    const bool down = key > 0 && key < 256 && necro::GameWindowFocused() && (GetAsyncKeyState(key) & 0x8000) != 0;
    if (keyEdge.Pressed(down)) {
        const bool here = OurMapCurrent() && inOurLevel;
        if (firstPressAt && now - firstPressAt <= 3000) {
            firstPressAt = 0;
            if (here) Leave(now);
            else Start(now);
        } else {
            firstPressAt = now ? now : 1;
            char text[96];
            std::snprintf(text, sizeof(text), here ? "PRESS %s AGAIN TO LEAVE DS1 CHAPTER 1" : "PRESS %s AGAIN TO LOAD DS1 CHAPTER 1 (SAVES OFF)", keyName);
            notice::Show(text);
            Line("key %s: first press (%s)", keyName, here ? "in the DS1 level" : InMainMenu() ? "main menu" : "another level");
        }
    } else if (firstPressAt && now - firstPressAt > 3000) {
        firstPressAt = 0;
        Line("key %s: no second press within 3 s", keyName);
    }
    const bool ours = OurMapCurrent();
    if (ours && !inOurLevel) {
        inOurLevel = true;
        if (!load.active) BeginLoad(now, "the level was requested elsewhere (level follow, checkpoint load or command line)");
        Line("map %s is the current level now", mapName);
    } else if (!ours && inOurLevel) {
        inOurLevel = false;
        Line("left %s: %u load(s), arrivals %ld, kits %ld, placed on the checkpoint %ld, far %ld, standing %ld, falling %ld, watchdogs %ld", mapName, loadsSeen, arrivals, kits,
             placedOk, placedFar, standing, falling, watchdogs);
        load = Load{};
        InterlockedExchange(&requestTick, 0);
        // the opening ends in a LevelChange to ds1_ch01 itself: its checkpoint override must survive
        if (LevelChangePending()) Line("map changes while a level change is pending: checkpoint override kept");
        else ClearOurOverride("left the DS1 level");
    }
    if (ours && load.active) Observe(now);
    if (ourHold && ranOurLevel && !ours && InMainMenu()) {
        ourHold = false;
        ranOurLevel = false;
        mpmap::debugHold = false;
        Line("back in the main menu: saves released");
        ClearOurOverride("back in the main menu");
    }
}

// Checkpoint::Checkpoint (0x00B949E0) registers into a static array of 512 and silently drops the
// rest. Single player loads every DS2 chapter's _streamsets before our root, which fills the array,
// so most DS1 checkpoints (the start one included) never got in. While our level loads, a full
// array gives up its oldest non DS1 entry; Checkpoint's destructor unregisters by search and
// ignores entries that are gone.
constexpr uint32_t kCpRegisterSite = 0x794A05;   // RVA of 0x00B94A05: mov eax,[count]; cmp eax,200h; jae skip
constexpr unsigned char kCpRegisterBytes[] = {0xA1, 0x18, 0x13, 0x09, 0x02, 0x3D, 0x00, 0x02, 0x00, 0x00, 0x73, 0x0D};
SafetyHookMid cpRegisterHook;
volatile LONG cpEvicted = 0, cpFullNotOurs = 0;
void OnCheckpointRegister(SafetyHookContext&) {
    if (!inOurLevel) return;
    __try {
        auto* count = reinterpret_cast<volatile uint32_t*>(base + kCheckpointCount);
        auto* list = reinterpret_cast<uint32_t*>(base + kCheckpointArray);
        if (*count < 512) return;
        for (uint32_t i = 0; i < 512; ++i) {
            const uint32_t cp = list[i];
            if (cp && OurCheckpointGuid(reinterpret_cast<const uint32_t*>(cp + kCpGuid))) continue;
            std::memmove(&list[i], &list[i + 1], (511 - i) * 4);
            *count = 511;
            const LONG n = InterlockedIncrement(&cpEvicted);
            if (n <= 3 || n % 64 == 0) Line("checkpoint array full: dropped DS2 entry %u (%08X) to make room, %ld so far", i, cp, n);
            return;
        }
        InterlockedIncrement(&cpFullNotOurs);
    } __except (Filter(GetExceptionCode())) {
    }
}

// NavPower obstacle cutting walks the edges around a vertex (e = e->next->twin) until it is back at
// the start edge (0x005A7BE3). A non manifold vertex in a converted navmesh never closes that ring
// and the game hangs in the loading screen. In our level the walk is capped: after kRingCap steps
// ecx gets a fake edge pair whose next->twin is the start edge, so the loop ends normally.
constexpr uint32_t kRingSite = 0x1A7BE6;   // RVA of 0x005A7BE6: mov ecx,[ecx+0Ch]; mov ecx,[ecx+14h]; cmp ecx,esi; jne
constexpr unsigned char kRingBytes[] = {0x8B, 0x49, 0x0C, 0x8B, 0x49, 0x14, 0x3B, 0xCE, 0x75, 0xF3};
constexpr unsigned kRingCap = 4096;
SafetyHookMid ringHook;
uint32_t ringFakeA[8]{}, ringFakeB[8]{};
uint32_t ringStart = 0, ringIndex = 0, ringSteps = 0;
volatile LONG ringBroken = 0;
void OnRingStep(SafetyHookContext& ctx) {
    if (!inOurLevel) return;
    if (ctx.esi != ringStart || ctx.ebx != ringIndex) { ringStart = ctx.esi; ringIndex = ctx.ebx; ringSteps = 0; }
    if (++ringSteps < kRingCap) return;
    ringFakeA[3] = reinterpret_cast<uint32_t>(ringFakeB);   // +0x0C next
    ringFakeB[5] = ctx.esi;                                 // +0x14 twin
    ctx.ecx = reinterpret_cast<uint32_t>(ringFakeA);
    ringSteps = 0;
    const LONG n = InterlockedIncrement(&ringBroken);
    if (n <= 5 || n % 100 == 0) Line("navmesh vertex ring did not close after %u steps (start edge %08X, island %08X): walk stopped, %ld so far", kRingCap, ctx.esi, ctx.ebp, n);
}

// The ring cap alone is not enough: the next pass over the same broken island loops too. Until the
// converter writes manifold navmeshes, obstacles are not cut into navmeshes in our level.
// 0x0059BDF0 (thiscall, ret 8) tries each of the 32 nav layers and returns 0 when none takes the
// obstacle, the normal result for obstacles on layers without a navmesh.
constexpr uint32_t kCutObstacleRva = 0x19BDF0;
constexpr unsigned char kCutObstacleBytes[] = {0x51, 0x53, 0x8A, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57};
SafetyHookInline cutObstacleHook;
bool skipObstacles = true;
volatile LONG obstaclesSkipped = 0;
uint32_t __fastcall OnCutObstacle(void* self, void*, uint32_t obstacle, uint32_t flag) {
    if (inOurLevel && skipObstacles) {
        InterlockedIncrement(&obstaclesSkipped);
        return 0;
    }
    return cutObstacleHook.thiscall<uint32_t>(self, obstacle, flag);
}

// Adding the pre-manifold NavGraphs looped forever too (0x005818A0 under AddResource). With Navmesh=0
// NavPower's AddResource (0x005BB980, thiscall, ret 0Ch) refuses every resource in our level
// through its own abort result 0, so the level loads without navigation. With Navmesh=1 the same hook
// only counts and logs what NavPower takes in our level.
constexpr uint32_t kNavAddResourceRva = 0x1BB980;
constexpr unsigned char kNavAddResourceBytes[] = {0x83, 0xEC, 0x38, 0x53, 0x8B, 0x5C, 0x24, 0x44, 0xF6, 0xC3, 0x03};
SafetyHookInline navAddHook;
bool navmesh = false;
volatile LONG navRefused = 0, navAdded = 0, navAddFailed = 0;
uint32_t __fastcall OnNavAddResource(void* self, void*, uint32_t a, uint32_t b, uint32_t c) {
    if (inOurLevel && !navmesh) {
        if (InterlockedIncrement(&navRefused) <= 3) Line("navmesh off: NavPower resource %08X not added (Navmesh=0)", b);
        return 0;
    }
    if (!inOurLevel) return navAddHook.thiscall<uint32_t>(self, a, b, c);
    const DWORD t0 = GetTickCount();
    const uint32_t result = navAddHook.thiscall<uint32_t>(self, a, b, c);
    const LONG n = InterlockedIncrement(result ? &navAdded : &navAddFailed);
    if (n <= 40) Line("navmesh on: NavPower resource %08X %s in %lu ms", b, result ? "added" : "REFUSED by NavPower", GetTickCount() - t0);
    return result;
}

// Portal bridges are stitched by walking the areas around a vertex (0x005818A0: cursor = sibling,
// edge + 1, until the cursor is back in the start area or hits an open edge). Two edges between the
// same pair of areas make that walk endless. In our level it is capped and leaves through the
// function's own "back home" exit (0x005818FF), which stitches nothing.
constexpr uint32_t kPortalWalkRva = 0x1818C0;   // loop head: lea eax,[esp+10h]; push eax; lea ecx,[esp+0Ch]; call GetSibling
constexpr unsigned char kPortalWalkBytes[] = {0x8D, 0x44, 0x24, 0x10, 0x50, 0x8D, 0x4C, 0x24, 0x0C, 0xE8};
constexpr uint32_t kPortalWalkHomeRva = 0x1818FF;
SafetyHookMid portalWalkHook;
uint32_t portalWalkSteps = 0;
volatile LONG portalWalksCut = 0;
void OnPortalWalkStep(SafetyHookContext& ctx) {
    if (!inOurLevel) return;
    // On entry eax still holds the cursor argument [ebp+0Ch]; inside the loop it is an area.
    if (ctx.eax == *reinterpret_cast<const uint32_t*>(ctx.ebp + 0x0C)) portalWalkSteps = 0;
    if (++portalWalkSteps < kRingCap) return;
    portalWalkSteps = 0;
    ctx.eip = base + kPortalWalkHomeRva;
    const LONG n = InterlockedIncrement(&portalWalksCut);
    if (n <= 5 || n % 100 == 0) Line("navmesh portal stitch walk did not end after %u steps (start area %08X): walk stopped, %ld so far", kRingCap, ctx.esi, n);
}

void Install(FILE* log, const std::string& ini) {
    const char* f = ini.c_str();
    startTick = GetTickCount();
    enabled = GetPrivateProfileIntA("DS1Level", "Enabled", 0, f) != 0;
    if (!enabled) { std::fprintf(log, "ds1level off ([DS1Level] Enabled=0)\n"); return; }
    GetPrivateProfileStringA("DS1Level", "Map", "ds1_ch01", mapName, sizeof(mapName), f);
    GetPrivateProfileStringA("DS1Level", "Stream", "ds1_ch01.str", streamList, sizeof(streamList), f);
    char text[96]{};
    GetPrivateProfileStringA("DS1Level", "Start", "workshop", text, sizeof(text), f);
    startArriving = !_stricmp(text, "kellion_arriving");
    if (startArriving) std::memcpy(startCheckpoint, kArrivingCheckpoint, 16);
    else if (_stricmp(text, "workshop")) std::fprintf(log, "ds1level Start '%s' is neither workshop nor kellion_arriving; the workshop start is used\n", text);
    GetPrivateProfileStringA("DS1Level", "Checkpoint", "", text, sizeof(text), f);
    if (text[0] && !ParseGuid(text, startCheckpoint)) std::fprintf(log, "ds1level Checkpoint '%s' is not a GUID; the workshop checkpoint is used\n", text);
    key = GetPrivateProfileIntA("DS1Level", "Key", 'K', f);
    if (key < 0 || key > 255) key = 0;
    NameKey();
    holdSaves = GetPrivateProfileIntA("DS1Level", "HoldSaves", 1, f) != 0;
    giveKit = GetPrivateProfileIntA("DS1Level", "GiveKit", 1, f) != 0;
    ds1Suits = GetPrivateProfileIntA("DS1Level", "Ds1Suits", 1, f) != 0;
    std::fprintf(log, "ds1level DS1 suits (Ds1Suits=%d): %s\n", ds1Suits ? 1 : 0,
                 ds1Suits ? "registered after each load of the level, the kit wears the level 1 RIG" : "off, the kit wears the Engineering Suit");
    const int ms = GetPrivateProfileIntA("DS1Level", "WatchdogMs", 60000, f);
    watchdogMs = static_cast<DWORD>(ms < 10000 ? 10000 : ms > 300000 ? 300000 : ms);
    std::fprintf(log, "ds1level config map=%s streams=%s start=%s checkpoint=%08X-%08X-%08X-%08X key=%d (%s twice) hold_saves=%d give_kit=%d watchdog_ms=%lu\n", mapName,
                 streamList, startArriving ? "kellion_arriving" : "workshop", startCheckpoint[0], startCheckpoint[1], startCheckpoint[2], startCheckpoint[3], key, keyName, holdSaves ? 1 : 0, giveKit ? 1 : 0,
                 static_cast<unsigned long>(watchdogMs));
    sigsOk = CheckSites(log);
    preflightOk = Preflight(log);
    unsigned char site[sizeof(kCpRegisterBytes)]{};
    if (Read(base + kCpRegisterSite, site, sizeof(site)) && std::memcmp(site, kCpRegisterBytes, sizeof(site)) == 0)
        cpRegisterHook = safetyhook::create_mid(reinterpret_cast<void*>(base + kCpRegisterSite), OnCheckpointRegister);
    std::fprintf(log, "ds1level checkpoint array room hook at %08X: %s\n", static_cast<unsigned>(base + kCpRegisterSite),
                 cpRegisterHook ? "installed" : "NOT installed (bytes differ or hook failed), DS1 checkpoints may not register");
    unsigned char ringSite[sizeof(kRingBytes)]{};
    if (Read(base + kRingSite, ringSite, sizeof(ringSite)) && std::memcmp(ringSite, kRingBytes, sizeof(ringSite)) == 0)
        ringHook = safetyhook::create_mid(reinterpret_cast<void*>(base + kRingSite), OnRingStep);
    std::fprintf(log, "ds1level navmesh ring cap hook at %08X: %s\n", static_cast<unsigned>(base + kRingSite),
                 ringHook ? "installed" : "NOT installed (bytes differ or hook failed), a broken navmesh can hang the load");
    unsigned char walkSite[sizeof(kPortalWalkBytes)]{};
    if (Read(base + kPortalWalkRva, walkSite, sizeof(walkSite)) && std::memcmp(walkSite, kPortalWalkBytes, sizeof(walkSite)) == 0)
        portalWalkHook = safetyhook::create_mid(reinterpret_cast<void*>(base + kPortalWalkRva), OnPortalWalkStep);
    std::fprintf(log, "ds1level navmesh portal stitch cap hook at %08X: %s\n", static_cast<unsigned>(base + kPortalWalkRva),
                 portalWalkHook ? "installed" : "NOT installed (bytes differ or hook failed), a broken navmesh seam can hang the load");
    navmesh = GetPrivateProfileIntA("DS1Level", "Navmesh", 0, f) != 0;
    unsigned char navSite[sizeof(kNavAddResourceBytes)]{};
    if (Read(base + kNavAddResourceRva, navSite, sizeof(navSite)) && std::memcmp(navSite, kNavAddResourceBytes, sizeof(navSite)) == 0)
        navAddHook = safetyhook::create_inline(reinterpret_cast<void*>(base + kNavAddResourceRva), reinterpret_cast<void*>(OnNavAddResource));
    std::fprintf(log, "ds1level navmesh (Navmesh=%d) at %08X: %s\n", navmesh ? 1 : 0, static_cast<unsigned>(base + kNavAddResourceRva),
                 navmesh ? (navAddHook ? "on, converted NavGraphs are loaded and logged" : "on, converted NavGraphs are loaded (no add log, hook NOT installed)")
                         : navAddHook ? "off, refusal hook installed" : "off requested but the hook is NOT installed");
    skipObstacles = GetPrivateProfileIntA("DS1Level", "SkipNavObstacles", 1, f) != 0;
    unsigned char cutSite[sizeof(kCutObstacleBytes)]{};
    if (skipObstacles && Read(base + kCutObstacleRva, cutSite, sizeof(cutSite)) && std::memcmp(cutSite, kCutObstacleBytes, sizeof(cutSite)) == 0)
        cutObstacleHook = safetyhook::create_inline(reinterpret_cast<void*>(base + kCutObstacleRva), reinterpret_cast<void*>(OnCutObstacle));
    std::fprintf(log, "ds1level nav obstacle skip (SkipNavObstacles=%d) at %08X: %s\n", skipObstacles ? 1 : 0, static_cast<unsigned>(base + kCutObstacleRva),
                 !skipObstacles ? "off" : cutObstacleHook ? "installed" : "NOT installed (bytes differ or hook failed)");
    if (holdSaves && !mpmap::enabled) std::fprintf(log, "ds1level WARNING [MpMap] Enabled=0: the save hold lives there, starts will be refused while HoldSaves=1\n");
    if (HANDLE thread = CreateThread(nullptr, 0, Watcher, nullptr, 0, nullptr)) CloseHandle(thread);
    std::fprintf(log, "ds1level ready: sigs %s, files %s; press %s twice in a level or in the main menu\n", sigsOk ? "ok" : "MISMATCH", preflightOk ? "ok" : "MISSING", keyName);
}

void WriteDiagnostics(FILE* log) {
    if (!enabled) return;
    static char copy[kRingLines][kLineSize];
    AcquireSRWLockExclusive(&ringLock);
    const unsigned count = ringCount;
    for (unsigned i = 0; i < count; ++i) std::memcpy(copy[i], ring[(ringHead + i) % kRingLines], kLineSize);
    ringHead = ringCount = 0;
    ReleaseSRWLockExclusive(&ringLock);
    for (unsigned i = 0; i < count; ++i) std::fprintf(log, "%s\n", copy[i]);
    static LONG last = -1;
    const LONG now = starts + refusals * 3 + arrivals * 7 + kits * 11 + placedOk * 13 + placedFar * 17 + standing * 19 + falling * 23 + watchdogs * 29 +
                     rootRegistered * 31 + rootMissing * 37 + overridesCleared * 41 + linesLost * 43 + opensDropped * 47 + cpEvicted * 53 + cpFullNotOurs * 59 + ringBroken * 61 + obstaclesSkipped * 67 + navRefused * 71 + portalWalksCut * 73 + navAdded * 79 + navAddFailed * 83;
    if (now == last) return;
    last = now;
    std::fprintf(log, "ds1level summary starts=%ld refused=%ld arrivals=%ld root_registered=%ld root_missing=%ld placed_ok=%ld placed_far=%ld standing=%ld falling=%ld "
                      "kits=%ld watchdogs=%ld overrides_cleared=%ld lines_lost=%ld opens_dropped=%ld cp_evicted=%ld cp_full_ours=%ld nav_rings_cut=%ld nav_obstacles_skipped=%ld nav_refused=%ld nav_portal_walks_cut=%ld nav_added=%ld nav_add_failed=%ld hold=%d\n",
                 starts, refusals, arrivals, rootRegistered, rootMissing, placedOk, placedFar, standing, falling, kits, watchdogs, overridesCleared, linesLost, opensDropped,
                 cpEvicted, cpFullNotOurs, ringBroken, obstaclesSkipped, navRefused, portalWalksCut, navAdded, navAddFailed, ourHold ? 1 : 0);
    std::fprintf(log, "ds1level arriving hold: catches=%ld\n", arrivingCatches);
    std::fprintf(log, "ds1level suits registered=%ld already=%ld failed=%ld level1=%d\n", suitsRegistered, suitsAlready, suitsFailed, level1Usable ? 1 : 0);
}
}  // namespace ds1level
