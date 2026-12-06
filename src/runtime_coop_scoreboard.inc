// Dead Space 2 United by Richard Hafer.
// The game over scoreboard ([Coop] Scoreboard): kills, downs, revives and deaths of everybody who
// played the run, the bots and the players who left included, shown when the run ends in a game
// over, as horde modes do. coop_scoreboard.h has the counting rules: each machine counts what
// happens to its own bodies (the local Isaac, and on the host its bots) and the kills its own
// bodies make, and sends those counts with the names every 2 s; the totals are the sums.
//   kills    the hit measurement (hits::AfterHits) on the machine that owns the enemy: a hit that
//            took its health from above 0 to 0 or below, credited to whoever struck it (our Isaac,
//            our bot, or a partner through his ghost). A client's copy of the host's enemy is left
//            to the host, so a kill is never counted twice.
//   downs    the downed module, a body of ours going down
//   revives  the downed module, a body of ours getting up from a revive: the reviver gets it
//   deaths   our body's health reaching 0 (a downed body keeps a sliver, so only real deaths)
// The table opens on the survival director's game over (the host's state on a client) and a new
// run (the director arming) starts a new board.
namespace scoreboard {
namespace cs = coop_scoreboard;
constexpr bool SizeFree(size_t size) {
    for (size_t s : kPacketSizes)
        if (s == size) return false;
    return size != sizeof(coop_emotes::Packet) && size != static_cast<size_t>(mesh::kPacketBytes) && size != sizeof(coop_downed::StatePacket) &&
           size != sizeof(coop_downed::RevivePacket) && size != sizeof(coop_groupheal::Packet) && size != sizeof(survnet::Packet) &&
           size != sizeof(respawn::LifePacket) && size != sizeof(nameplate::NamePacket) && size != sizeof(hits::WorldPacket) && size != sizeof(necro::PoolPacket);
}
static_assert(SizeFree(sizeof(cs::Packet)), "the scoreboard packet shares a size with another co-op packet");
bool enabled = true, installed = false;
DWORD showMs = 20000;
cs::Board board;
SRWLOCK lock = SRWLOCK_INIT;
DWORD sentAt = 0, resetAt = 0;
LONG lastState = 0;
struct Watch { uint32_t entity = 0; bool alive = false; };
Watch watch[1 + kMaxBots];   // [0] the local Isaac, [1 + n] the host's bot n
volatile LONG killsByPartners = 0, killsOnCopies = 0, killsNoStriker = 0;
volatile LONG kills = 0, downs = 0, revives = 0, deaths = 0, sent = 0, received = 0, rejected = 0, echoes = 0, staleAfterReset = 0, shows = 0, resets = 0;

uint8_t LocalKeyOf() { return static_cast<uint8_t>(machineIndex & 0xFF); }
// The key of a body this machine owns, or -1.
int KeyOfOwned(uint32_t entity) {
    if (!entity) return -1;
    if (entity == LocalCampaignPlayer()) return LocalKeyOf();
    if (!IsHost()) return -1;
    for (unsigned i = 0; i < kMaxBots; ++i)
        if (bot::units[i].entity == entity) return static_cast<int>(0xF0 + i);
    return -1;
}
void Note(uint8_t key, cs::Stat s) {
    if (!installed) return;
    AcquireSRWLockExclusive(&lock);
    board.Count(machineIndex & 15u, key, s);
    ReleaseSRWLockExclusive(&lock);
}

// Game thread, from hits::AfterHits.
void OnHit(const void* damage, uint32_t component, float before, float after) {
    if (!installed || !(before > 0.0f) || after > 0.0f || !damage) return;
    uint32_t victim = 0;
    if (!progress::VictimCounts(component, &victim)) return;
    const uint32_t owner = MachineOf(victim);
    if (owner != kNoMachine && owner != (machineIndex & 0xFFu)) { InterlockedIncrement(&killsOnCopies); return; }
    const uint32_t striker = hits::AttackerEntity(damage);
    int key = KeyOfOwned(striker);
    if (key < 0 && striker && IsGhostPlayer(striker) && !bot::IsBotGhost(striker)) {
        const uint32_t machine = MachineOf(striker);
        if (machine < 16) { key = static_cast<int>(machine); InterlockedIncrement(&killsByPartners); }
    }
    if (key < 0) { InterlockedIncrement(&killsNoStriker); return; }
    Note(static_cast<uint8_t>(key), cs::Stat::Kill);
    InterlockedIncrement(&kills);
}
// From the downed module, for bodies this machine owns.
void OnDown(uint8_t key) {
    Note(key, cs::Stat::Down);
    InterlockedIncrement(&downs);
}
void OnRevive(uint8_t reviverKey) {
    if (reviverKey == 0xFF) return;
    Note(reviverKey, cs::Stat::Revive);
    InterlockedIncrement(&revives);
}

// --- names and deaths ---
void Names() {
    char own[24];
    AcquireSRWLockExclusive(&lock);
    board.Name(LocalKeyOf(), nameplate::OwnName(own), true);
    if (IsHost())
        for (unsigned i = 0; i < kMaxBots; ++i)
            if (bot::units[i].entity) board.Name(static_cast<uint8_t>(0xF0 + i), bot::units[i].name, true);
    for (cs::Row& r : board.rows)
        if (r.used && !r.name[0] && nameplate::names[r.key][0]) board.Name(r.key, nameplate::names[r.key], false);
    ReleaseSRWLockExclusive(&lock);
}
float HealthOf(uint32_t entity) {
    const uint32_t c = hits::FindHealthComponent(entity);
    float h = -1.0f;
    if (!c || !Read(c + hits::kHealthCurrent, &h, 4) || !std::isfinite(h)) return -1.0f;
    return h;
}
void WatchBody(Watch& w, uint32_t entity, uint8_t key) {
    if (entity != w.entity) { w = Watch{entity, entity && HealthOf(entity) > 0.0f}; return; }   // a new body (respawn, a new level)
    if (!entity) return;
    const float h = HealthOf(entity);
    if (h < 0.0f) return;
    const bool alive = h > 0.0f;
    if (w.alive && !alive) {
        Note(key, cs::Stat::Death);
        InterlockedIncrement(&deaths);
    }
    w.alive = alive;
}

// --- the wire ---
void Send(DWORD now) {
    if (!network || !peerTable.Count() || !peerReadiness.token || now - sentAt < 2000) return;
    sentAt = now;
    unsigned from = 0;
    for (int part = 0; part < 4; ++part) {
        cs::Packet p{};
        p.magic = cs::kMagic;
        p.version = cs::kVersion;
        p.source = static_cast<uint8_t>(machineIndex & 15u);
        p.token = peerReadiness.token;
        unsigned next = 0;
        AcquireSRWLockShared(&lock);
        p.epoch = board.epoch;
        p.count = static_cast<uint8_t>(board.Fill(p.source, p.entries, cs::kWireEntries, from, &next));
        ReleaseSRWLockShared(&lock);
        if (p.count && SendToPeers(&p, sizeof(p)) > 0) InterlockedIncrement(&sent);
        if (!next) break;
        from = next;
    }
}
bool OnBytes(const void* data, int size, unsigned slot, DWORD now) {
    if (size != static_cast<int>(sizeof(cs::Packet))) return false;
    cs::Packet p{};
    std::memcpy(&p, data, sizeof(p));
    if (p.magic != cs::kMagic) return false;
    if (p.version != cs::kVersion || p.count > cs::kWireEntries || p.source >= cs::kMaxSources || !KnownPeerToken(p.token)) {
        InterlockedIncrement(&rejected);
        return true;
    }
    if (p.token == peerReadiness.token) { InterlockedIncrement(&echoes); return true; }
    if (IsHost()) RelayToOthers(data, size, slot);
    if (!installed) return true;
    // counts a machine sent before its own new board
    if (resetAt && now - resetAt < 3000) { InterlockedIncrement(&staleAfterReset); return true; }
    InterlockedIncrement(&received);
    AcquireSRWLockExclusive(&lock);
    for (unsigned i = 0; i < p.count; ++i) board.Merge(p.source, p.entries[i], now);
    ReleaseSRWLockExclusive(&lock);
    return true;
}

// --- the table ---
void Show(DWORD now) {
    overlay::TableCard card{};
    const LONG wave = InterlockedCompareExchange(&survmusic::wave, 0, 0);
    std::snprintf(card.title, sizeof(card.title), "GAME OVER");
    if (wave > 0) std::snprintf(card.subtitle, sizeof(card.subtitle), "REACHED WAVE %ld", wave);
    card.columns = 5;
    static const char* const kHeader[5] = {"PLAYER", "KILLS", "DOWNS", "REVIVES", "DEATHS"};
    for (int i = 0; i < 5; ++i) std::snprintf(card.header[i], sizeof(card.header[i]), "%s", kHeader[i]);
    AcquireSRWLockShared(&lock);
    const cs::Row* rows[cs::kMaxKeys];
    const unsigned n = board.Sorted(rows, cs::kMaxKeys);
    for (unsigned i = 0; i < n && card.rows < 16; ++i) {
        const cs::Row& r = *rows[i];
        const cs::Counts t = cs::Board::Total(r);
        char name[24];
        if (r.name[0]) std::snprintf(name, sizeof(name), "%s", r.name);
        else cs::FallbackName(r.key, name);
        // a human who stopped sending: he left (a bot's row is the host's to keep)
        const bool left = r.key < 0xF0 && r.key != LocalKeyOf() && (!r.lastSeen || now - r.lastSeen > 10000);
        const int k = card.rows++;
        std::snprintf(card.cells[k][0], sizeof(card.cells[k][0]), "%s%s", name, left ? " (left)" : "");
        std::snprintf(card.cells[k][1], sizeof(card.cells[k][1]), "%u", static_cast<unsigned>(t.kills));
        std::snprintf(card.cells[k][2], sizeof(card.cells[k][2]), "%u", static_cast<unsigned>(t.downs));
        std::snprintf(card.cells[k][3], sizeof(card.cells[k][3]), "%u", static_cast<unsigned>(t.revives));
        std::snprintf(card.cells[k][4], sizeof(card.cells[k][4]), "%u", static_cast<unsigned>(t.deaths));
        card.dim[k] = left;
    }
    ReleaseSRWLockShared(&lock);
    overlay::ShowTable(card, showMs);
    InterlockedIncrement(&shows);
    gate::Event("scoreboard: game over at wave %ld, %d row(s) shown", wave, card.rows);
    for (int k = 0; k < card.rows; ++k)
        gate::Event("scoreboard:   %s  kills %s downs %s revives %s deaths %s", card.cells[k][0], card.cells[k][1], card.cells[k][2], card.cells[k][3], card.cells[k][4]);
}
void Reset(DWORD now, const char* why) {
    AcquireSRWLockExclusive(&lock);
    board.Reset();
    ReleaseSRWLockExclusive(&lock);
    for (Watch& w : watch) w = Watch{};
    resetAt = now ? now : 1;
    InterlockedIncrement(&resets);
    gate::Event("scoreboard: a new board (%s)", why);
}

// Game thread, each coop tick.
void Tick(DWORD now) {
    if (!installed) return;
    const LONG state = InterlockedCompareExchange(&survmusic::state, 0, 0);
    if (state != lastState) {
        if (state == coop_respawn::GameOver) Show(now);
        else if (state == coop_respawn::Arming && lastState != coop_respawn::Arming) Reset(now, "the director arms a new run");
        lastState = state;
    }
    static DWORD watchedAt = 0;
    if (now - watchedAt >= 250) {
        watchedAt = now;
        const uint32_t local = LocalCampaignPlayer();
        WatchBody(watch[0], local, LocalKeyOf());
        for (unsigned i = 0; i < kMaxBots; ++i) WatchBody(watch[1 + i], IsHost() ? bot::units[i].entity : 0, static_cast<uint8_t>(0xF0 + i));
        static DWORD namedAt = 0;
        if (now - namedAt >= 1000) { namedAt = now; Names(); }
    }
    Send(now);
}

void Install(FILE* log, const std::string& ini) {
    enabled = GetPrivateProfileIntA("Coop", "Scoreboard", 1, ini.c_str()) != 0;
    const int seconds = static_cast<int>(GetPrivateProfileIntA("Coop", "ScoreboardSeconds", 20, ini.c_str()));
    showMs = static_cast<DWORD>((seconds < 5 ? 5 : seconds > 120 ? 120 : seconds) * 1000);
    installed = enabled;
    std::fprintf(log, "coop scoreboard=%d (kills, downs, revives and deaths of every player at a game over, %lu s)\n", installed ? 1 : 0,
                 static_cast<unsigned long>(showMs / 1000));
}
void WriteDiagnostics(FILE* log) {
    if (!installed) return;
    static LONG last = -1;
    const LONG sum = kills + downs * 3 + revives * 5 + deaths * 7 + sent * 11 + received * 13 + shows * 17 + resets * 19 + rejected * 23;
    if (sum == last) return;
    last = sum;
    std::fprintf(log, "coop scoreboard kills by partners=%ld left to the owner=%ld without a striker=%ld\n", killsByPartners, killsOnCopies, killsNoStriker);
    std::fprintf(log, "coop scoreboard counted kills=%ld downs=%ld revives=%ld deaths=%ld | packets sent=%ld received=%ld rejected=%ld echoes=%ld stale=%ld | shows=%ld resets=%ld\n",
                 kills, downs, revives, deaths, sent, received, rejected, echoes, staleAfterReset, shows, resets);
}
}  // namespace scoreboard
