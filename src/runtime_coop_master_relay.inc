// Dead Space 2 United by Richard Hafer.
// Control state belongs to the game thread; UDP workers have process lifetime.
namespace master_relay {
namespace cm = coop_master;
namespace cr = coop_relay;
struct Pair {
    std::string reservation, room;
    cr::RouteEndpoint endpoint;
    uint64_t serial = 0, expires = 0, refresh = 0, retry = 0;
    uint32_t request = 0, closeRequest = 0;
    bool admitted = false, installed = false, closed = false, haveGrant = false;
    cm::RelayGrant grant;
};
cr::Worker* workers[8]{};
Pair pairs[7];
bool initialized = false, installAttempted = false, hostOption = false, active = false, host = false, failed = false;
bool frozenInstalled = false, haveFrozen = false, resultsSeen = false;
bool withdrawPending[8]{};
uint64_t serialCounter = 0, matchSerial = 0, frozenExpires = 0, matchRefresh = 0, matchBegan = 0, listAt = 0;
uint32_t listRequest = 0, matchRequest = 0;
unsigned ownMachine = 0;
uint8_t expectedMembers = 0;
std::string lobbyId, matchId, frozenRoom;
std::array<cr::RouteEndpoint,8> endpoints{};
cm::RelayGrant frozenGrant;
volatile LONG grants = 0, rejections = 0, failures = 0, migrations = 0;

bool Active() { return active; }
bool HostEnabled() { return hostOption; }
uint64_t NewSerial() { return serialCounter == UINT64_MAX ? 0 : ++serialCounter; }
void Wipe(cm::RelayGrant& value) { SecureZeroMemory(value.allocation.secret.data(), value.allocation.secret.size()); value = {}; }
void Retire(unsigned slot) {
    if (relay_io::routes) relay_io::routes->Remove(slot);
    if (workers[slot]) withdrawPending[slot] = !workers[slot]->Withdraw();
}
void Reset() {
    for (unsigned i = 0; i < 8; ++i) Retire(i);
    for (auto& pair : pairs) { Wipe(pair.grant); pair = {}; }
    Wipe(frozenGrant);
    active = host = failed = frozenInstalled = haveFrozen = resultsSeen = false;
    listRequest = matchRequest = 0; listAt = matchRefresh = matchBegan = frozenExpires = matchSerial = 0;
    lobbyId.clear(); matchId.clear(); frozenRoom.clear(); expectedMembers = 0; endpoints = {};
    if (relay_io::routes) relay_io::routes->SetActive(false);
}
void Fail(const char* reason) {
    if (!active || failed) return;
    failed = true; InterlockedIncrement(&failures);
    gate::Event("master relay failed: %s", reason);
    for (unsigned i = 0; i < 8; ++i) Retire(i);
    for (auto& pair : pairs) Wipe(pair.grant);
    Wipe(frozenGrant);
    if (!matchId.empty()) versus::AbortMatch(GetTickCount(), reason);
    if (host && !lobbyId.empty()) master::AbandonHosting(lobbyId.c_str());
    // Keep interception active until explicit teardown. There is no direct fallback.
}
void Install(FILE* log, const std::string& ini) {
    hostOption = GetPrivateProfileIntA("MasterServer", "Relay", 0, ini.c_str()) != 0;
    if (installAttempted || !master::Available()) return;
    installAttempted = true;
    if (!relay_io::routes) relay_io::routes = new relay_io::Routes;
    for (unsigned i = 0; i < 8; ++i) {
        workers[i] = new cr::Worker;
        if (!workers[i]->Start()) {
            std::fprintf(log, "master relay worker startup failed at slot %u\n", i);
            return;
        }
    }
    initialized = true;
    std::fprintf(log, "master relay workers ready; host preference %u; process lifetime\n", hostOption ? 1u : 0u);
}
bool BeginHost() {
    if (!HostEnabled() || !initialized || !master::Available()) return false;
    Reset(); active = host = true; relay_io::routes->SetActive(true); return true;
}
bool BeginJoin(const std::string& lobby, const std::string& reservation, uint32_t ip, unsigned port) {
    if (!initialized || !master::Available() || lobby.empty() || reservation.empty() || port > 63535) return false;
    cr::RouteEndpoint endpoint{ip, static_cast<uint16_t>(port)};
    if (!endpoint.Valid()) return false;
    Reset(); active = true; lobbyId = lobby;
    pairs[0].reservation = reservation; pairs[0].endpoint = endpoint; pairs[0].serial = NewSerial();
    endpoints[0] = endpoint; relay_io::routes->SetActive(true);
    if (!pairs[0].serial) { Fail("relay allocation serial exhausted"); return false; }
    return true;
}
bool Binding(const sockaddr_in& endpoint, std::string& room, std::string& reservation) {
    if (!active || !host || failed) return false;
    for (const auto& pair : pairs) if (pair.installed && !pair.closed && pair.endpoint.Valid() &&
        endpoint.sin_addr.s_addr == pair.endpoint.ip && ntohs(endpoint.sin_port) == pair.endpoint.gamePort + 2000) {
        room = pair.room; reservation = pair.reservation; return true;
    }
    return false;
}
bool JoinRoom(std::string& room) {
    if (!active || host || failed || !pairs[0].installed || pairs[0].closed) return false;
    room = pairs[0].room; return !room.empty();
}
void Admitted(const std::string& reservation) {
    if (!active || failed) return;
    for (auto& pair : pairs) if (pair.reservation == reservation) {
        pair.admitted = true; pair.refresh = 0;
        if (pair.haveGrant) { Wipe(pair.grant); pair.haveGrant = false; }
        return;
    }
}
void OnLaunch(uint64_t match, uint8_t members, const coop_lobby::RosterEntry* roster, unsigned count) {
    if (!active || failed) return;
    if (!match || !roster || count > 7 || machineIndex > 7 || !(members & 1u) || !(members & (1u << machineIndex))) { Fail("invalid relay launch roster"); return; }
    char text[24]; std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(match));
    if (!matchId.empty()) { if (matchId != text || members != expectedMembers) Fail("relay match epoch changed"); return; }
    std::array<cr::RouteEndpoint,8> next{};
    next[0] = host ? cr::RouteEndpoint{htonl(0xF0000001u), static_cast<uint16_t>(localPort)} : pairs[0].endpoint;
    uint8_t mask = 1;
    for (unsigned i = 0; i < count; ++i) if (roster[i].machine) {
        const auto machine = roster[i].machine;
        const cr::RouteEndpoint endpoint{roster[i].ip, roster[i].gamePort};
        if (machine > 7 || (mask & (1u << machine)) || !endpoint.Valid()) { Fail("invalid relay roster endpoint"); return; }
        for (unsigned j = 0; j < 8; ++j) if ((mask & (1u << j)) && next[j] == endpoint) { Fail("duplicate relay roster endpoint"); return; }
        mask |= static_cast<uint8_t>(1u << machine); next[machine] = endpoint;
    }
    if (mask != members || mask == 1) { Fail("relay frozen membership mismatch"); return; }
    endpoints = next; ownMachine = machineIndex; expectedMembers = members; matchId = text;
    matchSerial = NewSerial(); matchBegan = GetTickCount64(); matchRefresh = 0;
    if (!matchSerial) Fail("relay allocation serial exhausted");
}
bool HoldHeartbeat() { return active && host && !failed && !matchId.empty() && !frozenInstalled; }
bool RelayOperation(cm::Operation operation) {
    return operation == cm::Operation::RelayBootstrap || operation == cm::Operation::RelayBootstrapList ||
        operation == cm::Operation::RelayBootstrapClose || operation == cm::Operation::RelayProvision ||
        operation == cm::Operation::RelayCredential || operation == cm::Operation::RelayClose;
}
bool Transient(const cm::Result& result) { return !result.status || result.status >= 500 || result.status == 429; }
bool WorkerFailed(unsigned slot, uint64_t serial) {
    cr::Snapshot snapshot;
    if (!workers[slot]->Status(snapshot)) return false;
    if (snapshot.serial == serial && snapshot.state != cr::State::Failed && snapshot.state != cr::State::Expired) return false;
    gate::Event("master relay worker failure slot=%u serial=%llu state=%u reason=%u", slot,
        static_cast<unsigned long long>(serial), static_cast<unsigned>(snapshot.state), static_cast<unsigned>(snapshot.failure));
    return true;
}
bool OnResult(const cm::Result& result) {
    if (!RelayOperation(result.operation)) return false;
    if (!active || failed) return true;
    const uint64_t now = GetTickCount64();
    if (result.id == listRequest && listRequest) {
        listRequest = 0; listAt = now + 3000;
        if (!host || !matchId.empty()) return true;
        if (!result.ok || !cm::ValidBootstrapList(result.value)) {
            if (!Transient(result)) Fail("relay bootstrap directory unavailable");
            return true;
        }
        bool seen[7]{};
        for (unsigned i = 0; i < 7; ++i) if (!pairs[i].reservation.empty()) {
            bool present = false;
            for (const auto& entry : result.value.Find("bootstraps")->array) present |= entry.Find("reservation")->string == pairs[i].reservation;
            if (!present) { Retire(i); Wipe(pairs[i].grant); pairs[i] = {}; }
        }
        for (const auto& entry : result.value.Find("bootstraps")->array) {
            const auto& rid = entry.Find("reservation")->string;
            const auto& room = entry.Find("room")->string;
            unsigned slot = 7;
            for (unsigned i = 0; i < 7; ++i) if (pairs[i].reservation == rid) { slot = i; break; }
            if (slot == 7) for (unsigned i = 0; i < 7; ++i) if (pairs[i].reservation.empty()) { slot = i; break; }
            if (slot == 7) { Fail("relay bootstrap slots exhausted"); return true; }
            auto& pair = pairs[slot]; seen[slot] = true;
            if (pair.reservation.empty()) {
                pair.reservation = rid; pair.room = room; pair.serial = NewSerial();
                pair.endpoint.ip = htonl(0xF0000002u + slot);
                if (!pair.serial) { Fail("relay allocation serial exhausted"); return true; }
            } else if (pair.room != room) { Fail("relay bootstrap generation changed"); return true; }
            if (entry.Find("stage")->string == "admitted_lobby") pair.admitted = true;
        }
        for (unsigned i = 0; i < 7; ++i) if (!seen[i] && !pairs[i].reservation.empty()) {
            Retire(i); Wipe(pairs[i].grant); pairs[i] = {};
        }
        return true;
    }
    for (unsigned i = 0; i < 7; ++i) {
        auto& pair = pairs[i];
        if (result.id == pair.closeRequest && pair.closeRequest) {
            pair.closeRequest = 0;
            if (result.ok) {
                pair.closed = true; Retire(i); Wipe(pair.grant); pair.haveGrant = false;
                if (relay_io::routes->CommitFrozenLobby()) InterlockedIncrement(&migrations);
            } else if (result.status == 409 || Transient(result)) pair.retry = now + 1000;
            else Fail("relay lobby migration refused");
            return true;
        }
        if (result.id != pair.request || !pair.request) continue;
        pair.request = 0;
        if (pair.closed) return true;
        if (!result.ok) {
            cr::Snapshot snapshot;
            if (!host && frozenInstalled && result.status == 409 && workers[7]->Status(snapshot) &&
                snapshot.serial == matchSerial && snapshot.state == cr::State::Ready) {
                pair.closed = true; Retire(i); relay_io::routes->CommitFrozenLobby(); InterlockedIncrement(&migrations); return true;
            }
            pair.refresh = now + 1000;
            if (!Transient(result)) {
                if (!pair.admitted && host && matchId.empty()) { Retire(i); Wipe(pair.grant); pair = {}; }
                else Fail("relay lobby credential unavailable");
            }
            return true;
        }
        std::string stage; result.value.TextAt("stage", stage, 24);
        // A request sent before redemption may finish afterward; never restore pending grants.
        if (pair.admitted && stage == "pending") { pair.refresh = now; return true; }
        if (stage == "admitted_lobby") pair.admitted = true;
        cm::RelayGrant grant;
        if (!cm::BootstrapGrant(result, lobbyId, pair.reservation, host ? 0 : 1,
            pair.admitted ? "admitted_lobby" : "pending", pair.serial, 0, grant, now) ||
            (!pair.room.empty() && result.value.Find("room")->string != pair.room)) {
            Wipe(grant); Fail("invalid relay lobby credential binding"); return true;
        }
        pair.room = result.value.Find("room")->string; Wipe(pair.grant); pair.grant = grant; Wipe(grant);
        pair.haveGrant = true; pair.refresh = now + (pair.admitted ? 8000 : 20000);
        return true;
    }
    if (result.id == matchRequest && matchRequest) {
        matchRequest = 0;
        if (!result.ok) {
            matchRefresh = now + 500;
            if (!Transient(result) && !(result.status == 409 && !host && !frozenInstalled)) Fail("relay match credential unavailable");
            return true;
        }
        std::string phase; result.value.TextAt("phase", phase, 16);
        if (resultsSeen && phase != "results") { matchRefresh = now; return true; }
        cm::RelayGrant grant;
        if (!cm::MatchGrant(result, lobbyId, matchId, ownMachine, expectedMembers, phase, matchSerial, 0, grant, now) ||
            (!frozenRoom.empty() && result.value.Find("room")->string != frozenRoom)) {
            Wipe(grant); Fail("invalid frozen relay credential binding"); return true;
        }
        resultsSeen |= phase == "results"; frozenRoom = result.value.Find("room")->string;
        Wipe(frozenGrant); frozenGrant = grant; Wipe(grant); haveFrozen = true; matchRefresh = now + 8000;
        return true;
    }
    InterlockedIncrement(&rejections); // Stale replies cannot install a replacement generation.
    return true;
}
void Tick(DWORD) {
    const uint64_t now = GetTickCount64();
    for (unsigned i = 0; i < 8; ++i) if (withdrawPending[i] && workers[i]) withdrawPending[i] = !workers[i]->Withdraw();
    if (!active || failed) return;
    if (!master::Available()) { Fail("master worker unavailable for relay"); return; }
    if (host && lobbyId.empty()) lobbyId = master::hosted;
    if (lobbyId.empty()) return;
    if (host && master::hosted != lobbyId) { Fail("relay host listing ended"); return; }
    if (host && matchId.empty() && !listRequest && now >= listAt)
        listRequest = master::Count(master::worker->RelayBootstrapList(lobbyId));
    for (unsigned i = 0; i < 7; ++i) {
        auto& pair = pairs[i];
        if (pair.reservation.empty() || pair.closed) continue;
        if (pair.haveGrant) {
            if (now >= pair.grant.allocation.expiresAt) { Fail("relay lobby credential expired before install"); return; }
            if (!withdrawPending[i] && workers[i]->InstallAllocation(pair.grant.allocation)) {
                cr::RouteConfig<cr::Worker> config; config.worker = workers[i]; config.serial = pair.serial;
                config.localPeer = host ? 0 : 1; config.members = 3; config.endpoints[host ? 1 : 0] = pair.endpoint;
                if (!relay_io::routes->InstallBootstrap(i, config)) { Fail("relay lobby route conflicted"); return; }
                pair.installed = true; pair.expires = pair.grant.allocation.expiresAt; pair.haveGrant = false; Wipe(pair.grant);
                InterlockedIncrement(&grants);
            }
        }
        if (pair.installed && (now >= pair.expires || WorkerFailed(i, pair.serial))) {
            if (host && !pair.admitted && matchId.empty()) {
                Retire(i); Wipe(pair.grant); pair.haveGrant = false; pair.closed = true; continue;
            }
            Fail("relay lobby worker or lease failed"); return;
        }
        if (!pair.request && !pair.haveGrant && now >= pair.refresh)
            pair.request = master::Count(master::worker->RelayBootstrap(lobbyId, pair.reservation));
    }
    cr::Unresolved unresolved;
    for (unsigned budget = 0; budget < 7 && relay_io::routes->PollUnresolved(unresolved); ++budget) {
        coop_lobby::Packet hello;
        auto& pair = pairs[unresolved.slot];
        if (host && !pair.endpoint.gamePort && coop_lobby::Parse(unresolved.packet.data.data(), unresolved.packet.size, hello) &&
            hello.type == static_cast<uint8_t>(coop_lobby::Type::Hello) && hello.build == lobby::build && hello.randomizer == lobby::randomizer &&
            hello.gamePort >= 1024 && hello.gamePort <= 63535) {
            const cr::RouteEndpoint endpoint{pair.endpoint.ip, hello.gamePort};
            if (relay_io::routes->AcceptUnresolved(unresolved.slot, unresolved.ticket, endpoint)) { pair.endpoint = endpoint; continue; }
        }
        relay_io::routes->RejectUnresolved(unresolved.slot, unresolved.ticket); InterlockedIncrement(&rejections);
    }
    if (matchId.empty()) return;
    bool pairMigrationPending = false;
    if (host) for (const auto& pair : pairs) pairMigrationPending |= pair.admitted && !pair.closed;
    if ((!frozenInstalled || !relay_io::routes->FrozenLobbyCommitted() || pairMigrationPending) && now - matchBegan >= 25000) { Fail("relay match migration timed out"); return; }
    if (haveFrozen) {
        if (now >= frozenGrant.allocation.expiresAt) { Fail("relay match credential expired before install"); return; }
        if (!withdrawPending[7] && workers[7]->InstallAllocation(frozenGrant.allocation)) {
            cr::RouteConfig<cr::Worker> config; config.worker = workers[7]; config.serial = matchSerial;
            config.localPeer = frozenGrant.allocation.peer; config.members = frozenGrant.allocation.members;
            for (unsigned peer = 0; peer < 8; ++peer) if (config.members & (1u << peer)) config.endpoints[peer] = endpoints[frozenGrant.machineByPeer[peer]];
            if (!relay_io::routes->InstallFrozen(config)) { Fail("frozen relay endpoint mapping conflicted"); return; }
            frozenInstalled = true; frozenExpires = frozenGrant.allocation.expiresAt; haveFrozen = false; Wipe(frozenGrant);
            InterlockedIncrement(&grants);
        }
    }
    if (frozenInstalled && now >= frozenExpires) { Fail("frozen relay lease expired"); return; }
    if (frozenInstalled && WorkerFailed(7, matchSerial)) { Fail("frozen relay worker failed"); return; }
    if (!host && frozenInstalled && !pairs[0].closed) {
        cr::Snapshot snapshot;
        if (workers[7]->Status(snapshot) && snapshot.serial == matchSerial && snapshot.state == cr::State::Ready) {
            relay_io::routes->CommitFrozenLobby(); pairs[0].closed = true; Retire(0);
            Wipe(pairs[0].grant); pairs[0].haveGrant = false; InterlockedIncrement(&migrations);
        }
    }
    if (!matchRequest && !haveFrozen && now >= matchRefresh) {
        if (host && !frozenInstalled) {
            cm::Json args = cm::Json::Obj(), members; members.type = cm::Json::Array;
            for (unsigned machine = 1; machine < 8; ++machine) if (expectedMembers & (1u << machine)) {
                const master_admission::Pending* found = nullptr;
                for (const auto& pending : master_admission::pending) if (pending.used && pending.admitted && !pending.abandoned && pending.machine == machine &&
                    pending.endpoint.sin_addr.s_addr == endpoints[machine].ip && ntohs(pending.endpoint.sin_port) == endpoints[machine].gamePort + 2000) {
                    if (found) { Fail("duplicate admitted relay machine"); return; } found = &pending;
                }
                if (!found || found->clientId.empty()) { Fail("relay launch lacks admitted member identity"); return; }
                members.array.push_back(cm::Json::Text(found->clientId));
            }
            args.object = {{"lobby", cm::Json::Text(lobbyId)}, {"match_id", cm::Json::Text(matchId)}, {"members", members}};
            matchRequest = master::Count(master::worker->RelayProvision(args));
        } else matchRequest = master::Count(master::worker->RelayCredential(lobbyId, matchId));
    }
    if (host && frozenInstalled) {
        cr::Snapshot snapshot;
        if (!workers[7]->Status(snapshot) || snapshot.serial != matchSerial || snapshot.state != cr::State::Ready) return;
        // One probe is enough to establish the service's all-bound migration gate.
        bool probing = false;
        for (const auto& pair : pairs) probing |= pair.closeRequest != 0;
        for (auto& pair : pairs) if (pair.admitted && !pair.closed) {
            if (!pair.closeRequest && now >= pair.retry && (!probing || relay_io::routes->FrozenLobbyCommitted())) {
                pair.closeRequest = master::Count(master::worker->RelayBootstrapClose(lobbyId, pair.reservation, pair.room, matchId));
                probing |= pair.closeRequest != 0;
            }
            if (!relay_io::routes->FrozenLobbyCommitted()) break;
        }
    }
}
void WriteDiagnostics(FILE* log) {
    std::fprintf(log, "master relay active=%u host=%u failed=%u frozen=%u results=%u grants=%ld rejected=%ld failures=%ld migrations=%ld\n",
        active ? 1u : 0u, host ? 1u : 0u, failed ? 1u : 0u, frozenInstalled ? 1u : 0u, resultsSeen ? 1u : 0u,
        grants, rejections, failures, migrations);
}
} // namespace master_relay
