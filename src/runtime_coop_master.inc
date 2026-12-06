// Dead Space 2 United by Richard Hafer.
// Directory requests run on their own worker; this adapter runs on the game thread.
namespace master_admission { void RequireHost(); bool ProtectedHost(); bool OnResult(const coop_master::Result&); }
namespace master {
namespace cm = coop_master;
cm::Worker* worker = nullptr;
cm::Compatibility compat;
coop_master_admission::HostContract hostContract;
std::deque<cm::Result> completed;
std::map<uint32_t, std::string> closing;
std::string hosted, hostMap, desiredPhase = "checking", lanAddress;
std::string heartbeatLobby;
DWORD heartbeatAt = 0;
uint32_t heartbeatPending = 0, createPending = 0;
bool enabled = false, transportVerified = false;
volatile LONG requests = 0, failures = 0, responses = 0, resultCount = 0, hostingMirror = 0, transportMirror = 0;

std::string Hex(uint32_t value) {
    char text[16]; std::snprintf(text, sizeof(text), "%08X", value); return text;
}
void Install(FILE* log, const std::string& ini) {
    enabled = GetPrivateProfileIntA("MasterServer", "Enabled", 0, ini.c_str()) != 0;
    if (!enabled) { std::fprintf(log, "master server off\n"); return; }
    char url[512]{};
    GetPrivateProfileStringA("MasterServer", "Url", "", url, sizeof(url), ini.c_str());
    char lan[32]{};
    GetPrivateProfileStringA("MasterServer", "LanAddress", "", lan, sizeof(lan), ini.c_str());
    if (*lan && !cm::PrivateIPv4(lan)) { enabled = false; std::fprintf(log, "master server invalid LAN address\n"); return; }
    lanAddress = lan;
    cm::Config config; config.enabled = true;
    for (const unsigned char c : std::string(url)) {
        if (c < 32 || c >= 127) { enabled = false; std::fprintf(log, "master server invalid URL\n"); return; }
        config.url += static_cast<wchar_t>(c);
    }
    // Exclude personal directory settings from the shared gameplay fingerprint.
    auto rules = configcheck::own;
    for (auto it = rules.entries.begin(); it != rules.entries.end();) {
        auto name = rules.names.find(it->key);
        const auto label = name == rules.names.end() ? std::string() : coop_config::Lower(name->second);
        if (label.find("[masterserver]") == 0) it = rules.entries.erase(it); else ++it;
    }
    if (rules.entries.empty()) { enabled = false; std::fprintf(log, "master server requires config fingerprint\n"); return; }
    coop_config::Finish(rules);
    std::string manifest;
    for (const auto& file : ::ds2::kStreamProbeFiles) {
        char entry[240];
        std::snprintf(entry, sizeof(entry), "%s:%u:%016llX;", file.name, file.size, file.fingerprint);
        manifest += entry;
    }
    compat = {"united-versus-" + std::to_string(coop_versus::kVersion), Hex(configcheck::ownBuild), "expected-" + Hex(coop_config::Fnv(manifest)), Hex(rules.digest)};
    auto* candidate = new cm::Worker;
    if (!candidate->Start(config)) { delete candidate; enabled = false; std::fprintf(log, "master server worker refused configuration\n"); return; }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCSTR>(&__ImageBase), &pinned)) {
        candidate->Stop(); delete candidate; enabled = false; std::fprintf(log, "master server module pin failed\n"); return;
    }
    worker = candidate;
    master_relay::Install(log, ini);
    std::fprintf(log, "master server worker ready; process lifetime, transport unverified, protocol %s build %s content %s rules %s\n",
                 compat.protocol.c_str(), compat.build.c_str(), compat.content.c_str(), compat.rules.c_str());
}
bool Available() { return enabled && worker; }
uint32_t Count(uint32_t id) { if (id) InterlockedIncrement(&requests); return id; }
unsigned ActualBots() { return bot::enabled ? bot::wantedBots : 0; }
bool LaunchMatches(const char* map, int mode) {
    if (!master_admission::ProtectedHost()) return true;
    return !hosted.empty() && !createPending && lobby::role == lobby::Role::Host && network && IsHost() &&
        mode == gamemode::Versus && InterlockedCompareExchange(&gamemode::mode, 0, 0) == gamemode::Versus &&
        hostContract.Matches(coop_mpmap::MapIndex(map), static_cast<unsigned>(mode), ActualBots(), lobby::table.Count());
}

uint32_t Host(const char* name, const char* map, const char* region, unsigned capacity, unsigned bots,
              bool privateLobby = true, const char* password = "") {
    if (!Available() || !hosted.empty() || createPending || !name || !map || !region || !password) return 0;
    if ((session && !matchend::Reusable()) || fromEnvironmentRole || lobby::role != lobby::Role::None || !gamemode::versusOn) return 0;
    const coop_master_admission::HostContract proposed{coop_mpmap::MapIndex(map), capacity, bots};
    if (!proposed.Valid(ActualBots())) { gate::Event("master host refused: map or slot allocation does not match runtime"); return 0; }
    char why[240]{}, fix[200]{};
    if (versus::LaunchReady(map, why, sizeof(why), fix, sizeof(fix)) != 1) {
        gate::Event("master host refused: Versus prerequisites incomplete"); return 0;
    }
    if (!lobby::StartHost(lobby::Mode::Survival)) return 0;
    master_admission::RequireHost();
    if (!ConfigureAsHost()) { lobby::Stop(); gate::Event("master host refused: native host role unavailable"); return 0; }
    if (master_relay::HostEnabled() && !master_relay::BeginHost()) {
        lobby::Stop(); if (ConfigureSolo()) master_admission::Reset();
        gate::Event("master host refused: relay workers unavailable"); return 0;
    }
    InterlockedExchange(&gamemode::mode, gamemode::Versus);
    hostContract = proposed;
    auto args = cm::Json::Obj();
    args.object = {{"name", cm::Json::Text(name)}, {"map", cm::Json::Text(coop_mpmap::MapName(proposed.map))}, {"region", cm::Json::Text(region)},
                   {"capacity", cm::Json::Int(capacity)}, {"bots", cm::Json::Int(bots)}, {"port", cm::Json::Int(localPort)},
                   {"private", cm::Json::Bool(privateLobby)}, {"password", cm::Json::Text(password)},
                   {"phase", cm::Json::Text("waiting")}, {"compat", compat.ToJson()}};
    if (!lanAddress.empty()) args.object["lan_ip"] = cm::Json::Text(lanAddress);
    args.object["relay_required"] = cm::Json::Bool(master_relay::HostEnabled());
    transportVerified = false; desiredPhase = "waiting"; hostMap = coop_mpmap::MapName(proposed.map);
    createPending = Count(worker->Create(args));
    if (!createPending) { lobby::Stop(); if (ConfigureSolo()) master_admission::Reset(); }
    return createPending;
}
uint32_t List(const char* cursor = "") { return Available() && cursor ? Count(worker->List(compat, cursor)) : 0; }
uint32_t QuickPlay(const char* region, unsigned seats = 1) { return Available() && region && seats == 1 ? Count(worker->QuickPlay(compat, region, seats)) : 0; }
uint32_t Reserve(const char* lobbyId, const char* code = "", const char* password = "", unsigned seats = 1) {
    if (!Available() || !lobbyId || !code || !password || seats != 1) return 0;
    auto args = cm::Json::Obj();
    args.object = {{"lobby", cm::Json::Text(lobbyId)}, {"join_code", cm::Json::Text(code)}, {"password", cm::Json::Text(password)}, {"seats", cm::Json::Int(seats)}, {"compat", compat.ToJson()}};
    return Count(worker->Reserve(args));
}
uint32_t Challenge(const char* ticket, const char* endpoint, unsigned machine, const char* room = "") { return Available() && ticket && endpoint && room && !hosted.empty() ? Count(worker->Challenge(hosted, ticket, endpoint, machine, room)) : 0; }
uint32_t Redeem(const cm::Json& args) {
    std::string lobbyId;
    return Available() && !hosted.empty() && args.TextAt("lobby", lobbyId) && lobbyId == hosted ? Count(worker->Redeem(args)) : 0;
}
uint32_t Abort(const char* lobbyId, const char* ticket) { return Available() && lobbyId && ticket ? Count(worker->Abort(lobbyId, ticket)) : 0; }
uint32_t Cancel(const char* reservation) { return Available() && reservation ? Count(worker->Cancel(reservation)) : 0; }
uint32_t Close() {
    if (!Available() || hosted.empty()) return 0;
    const auto id = Count(worker->Close(hosted)); if (id) closing[id] = hosted; return id;
}
void AbandonHosting(const char* lobbyId) {
    if (!lobbyId) return;
    if (Available()) { const auto id = Count(worker->Close(lobbyId)); if (id) closing[id] = lobbyId; }
    if (hosted == lobbyId) { hosted.clear(); transportVerified = false; }
}
bool SetPhase(const char* phase) {
    if (!phase || (std::strcmp(phase, "waiting") && std::strcmp(phase, "loading") && std::strcmp(phase, "playing") && std::strcmp(phase, "results") && std::strcmp(phase, "checking"))) return false;
    desiredPhase = phase;
    heartbeatAt = 0; return true;
}
void UpdateLifecycle(DWORD now) {
    if (hosted.empty()) return;
    if (!master_admission::ProtectedHost() || lobby::role != lobby::Role::Host || matchend::Busy()) {
        const auto id = hosted; AbandonHosting(id.c_str()); return;
    }
    const char* phase = "waiting";
    if (lobby::launchedMap >= 0) {
        if (mpmap::visit.phase == coop_mpmap::Phase::Idle && now - lobby::launchedAt >= 5000) {
            const auto id = hosted; AbandonHosting(id.c_str()); return;
        }
        if (versus::aborted || versus::finish.phase != coop_versus_lifecycle::FinishPhase::Idle ||
            (versus::match.round == 2 && versus::match.stage == coop_versus::Stage::RoundOver)) phase = "results";
        else phase = versus::OnMap() && versus::gameplayMatch == lobby::versusMatchId &&
            InterlockedCompareExchange(&versus::gameplayReady, 0, 0) != 0 ? "playing" : "loading";
    } else if (lobby::sock == INVALID_SOCKET || !LaunchMatches(hostMap.c_str(), gamemode::Versus)) phase = "checking";
    if (desiredPhase != phase) {
        SetPhase(phase);
        gate::Event("master lifecycle %s; transport remains unverified by directory", phase);
    }
}
uint32_t Departed(const char* clientId) {
    if (!Available() || hosted.empty() || !clientId) return 0;
    auto args = cm::Json::Obj(); auto ids = cm::Json{}; ids.type = cm::Json::Array; ids.array.push_back(cm::Json::Text(clientId));
    args.object = {{"lobby", cm::Json::Text(hosted)}, {"departed", ids}};
    return Count(worker->Heartbeat(args));
}
bool TakeResult(cm::Result& out) {
    if (completed.empty()) return false;
    out = std::move(completed.front()); completed.pop_front(); return true;
}
void Tick(DWORD now) {
    if (!enabled || !worker) return;
    cm::Result result;
    while (worker->Poll(result)) {
        if (result.id == createPending && result.ok && master_relay::HostEnabled()) {
            const auto* published = result.value.Find("lobby");
            const auto* required = published ? published->Find("relay_required") : nullptr;
            if (!required || required->type != cm::Json::Boolean || !required->boolean) {
                std::string id;
                if (published && published->TextAt("id", id)) Count(worker->Close(id));
                result.ok = false; result.error = "Directory did not preserve required relay transport";
            }
        }
        InterlockedIncrement(&responses); if (!result.ok) InterlockedIncrement(&failures);
        gate::Event("master response id=%u operation=%u ok=%d http=%u", result.id, static_cast<unsigned>(result.operation), result.ok ? 1 : 0, result.status);
        if (result.id == createPending) {
            createPending = 0;
            if (result.ok) result.value.Find("lobby")->TextAt("id", hosted);
            else if (master_admission::ProtectedHost() && lobby::role == lobby::Role::Host) {
                lobby::Stop(); if (ConfigureSolo()) master_admission::Reset();
            }
            heartbeatAt = now;
        }
        auto closed = closing.find(result.id);
        if (closed != closing.end()) {
            if (result.ok && hosted == closed->second) hosted.clear();
            closing.erase(closed);
        }
        if (result.status == 401 || (result.status == 404 && result.id == heartbeatPending && hosted == heartbeatLobby)) {
            hosted.clear(); transportVerified = false;
        }
        if (result.id == heartbeatPending) { heartbeatPending = 0; continue; }
        if (master_relay::OnResult(result)) continue;
        if (master_admission::OnResult(result)) continue;
        if (completed.size() == 32) {
            completed.pop_front();
            gate::Event("master result history full; oldest result discarded");
        }
        completed.push_back(std::move(result));
    }
    master_relay::Tick(now);
    UpdateLifecycle(now);
    if (!master_relay::HoldHeartbeat() && !hosted.empty() && !heartbeatPending && (!heartbeatAt || now - heartbeatAt >= 10000)) {
        auto args = cm::Json::Obj();
        args.object = {{"lobby", cm::Json::Text(hosted)}, {"phase", cm::Json::Text(desiredPhase)}};
        heartbeatPending = Count(worker->Heartbeat(args)); heartbeatAt = now; heartbeatLobby = hosted;
    }
    InterlockedExchange(&resultCount, static_cast<LONG>(completed.size()));
    InterlockedExchange(&hostingMirror, hosted.empty() ? 0 : 1);
    InterlockedExchange(&transportMirror, transportVerified ? 1 : 0);
}
void WriteDiagnostics(FILE* log) {
    if (!enabled) return;
    master_relay::WriteDiagnostics(log);
    std::fprintf(log, "master server requests=%ld responses=%ld failed=%ld pending_results=%ld hosting=%ld transport_verified=%ld\n",
                 InterlockedCompareExchange(&requests, 0, 0), InterlockedCompareExchange(&responses, 0, 0), InterlockedCompareExchange(&failures, 0, 0),
                 InterlockedCompareExchange(&resultCount, 0, 0), InterlockedCompareExchange(&hostingMirror, 0, 0), InterlockedCompareExchange(&transportMirror, 0, 0));
}
} // namespace master
