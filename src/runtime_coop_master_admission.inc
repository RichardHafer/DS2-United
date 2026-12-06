// Dead Space 2 United by Richard Hafer.
// Only the game thread owns pending admission state and the lobby socket.
namespace master_admission {
namespace cm = coop_master;
namespace ma = coop_master_admission;
struct Pending {
    bool used = false, admitted = false, abandoned = false, redeemAttempted = false, aborting = false;
    sockaddr_in endpoint{};
    DWORD began = 0, lastSent = 0, retryAt = 0;
    uint8_t machine = 0;
    uint32_t request = 0;
    std::string ticket, reservation, challenge, payload, clientId, lobbyId, relayRoom;
    cm::Json redeemArgs;
    coop_lobby::Packet hello{};
};
Pending pending[7];
bool hostRequired = false, joinRequired = false;
DWORD joinAt = 0, sentAt = 0;
uint8_t assigned = 0;
std::string ticket, reservation, proofKey, joinLobby, joinMap, proof, challenge, payload, endpointText;
sockaddr_in expectedHost{};
std::string fallbackAddress;
bool triedFallback = false;
bool Same(const sockaddr_in& a, const sockaddr_in& b) { return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port; }
std::string Endpoint(const sockaddr_in& address) {
    const uint32_t ip = ntohl(address.sin_addr.s_addr);
    char text[64]; std::snprintf(text, sizeof(text), "%u.%u.%u.%u:%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, ntohs(address.sin_port)); return text;
}
std::string PendingEndpoint(const Pending& p) { return p.relayRoom.empty() ? Endpoint(p.endpoint) : "relay/" + p.relayRoom + "/1"; }
void Send(uint8_t kind, const cm::Json& data, const sockaddr_in& address) {
    if (lobby::sock == INVALID_SOCKET) return;
    const auto wire = ma::Encode(kind, data);
    if (!wire.empty()) relay_io::Send(3, lobby::sock, wire.data(), static_cast<int>(wire.size()), 0, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
}
void Reset() {
    master_relay::Reset();
    for (auto& p : pending) {
        if (p.admitted) { p.admitted = false; p.began = GetTickCount(); }
        if (p.request || p.redeemAttempted) { p.abandoned = true; p.aborting = p.redeemAttempted; } else p = Pending{};
    }
    hostRequired = joinRequired = false;
    if (!proofKey.empty()) SecureZeroMemory(&proofKey[0], proofKey.size());
    ticket.clear(); reservation.clear(); proofKey.clear(); joinLobby.clear(); joinMap.clear(); proof.clear(); challenge.clear(); payload.clear(); endpointText.clear(); assigned = 0;
    fallbackAddress.clear(); triedFallback = false;
}
void RequireHost() { Reset(); hostRequired = true; }
void Leave() {
    if (hostRequired) master::Close();
    if (joinRequired && !reservation.empty()) master::Cancel(reservation.c_str());
    Reset();
}
uint32_t Held(const sockaddr_in* except) {
    uint32_t mask = 0;
    for (const auto& p : pending) {
        if (!p.used || p.abandoned || !p.machine || (except && Same(p.endpoint, *except))) continue;
        bool member = false;
        for (const auto& m : lobby::table.members) if (m.used && m.ip == p.endpoint.sin_addr.s_addr && m.port == p.endpoint.sin_port) member = true;
        if (!member) mask |= 1u << p.machine;
    }
    return mask;
}
Pending* Find(const sockaddr_in& endpoint) { for (auto& p : pending) if (p.used && !p.abandoned && Same(p.endpoint, endpoint)) return &p; return nullptr; }
bool HelloAllowed(const coop_lobby::Packet& hello, const sockaddr_in& endpoint, DWORD now) {
    if (!hostRequired) return true;
    if (master::hosted.empty() || lobby::launchedMap >= 0) return false;
    Pending* p = Find(endpoint);
    if (p && master_relay::Active() && !p->ticket.empty()) {
        std::string room, rid;
        if (!master_relay::Binding(endpoint, room, rid) || room != p->relayRoom || rid != p->reservation) {
            lobby::table.Forget(endpoint.sin_addr.s_addr, endpoint.sin_port);
            p->admitted = false; p->abandoned = true; p->aborting = p->redeemAttempted; p->retryAt = now;
            if (!p->request && !p->redeemAttempted) *p = Pending{};
            gate::Event("master admission retired a replaced relay reservation");
            p = nullptr;
        }
    }
    if (p && !p->ticket.empty() && p->hello.gamePort != hello.gamePort) return false;
    if (p && p->admitted) {
        auto trial = lobby::table;
        const auto m = trial.Admit(endpoint.sin_addr.s_addr, endpoint.sin_port, hello.gamePort, now, lobby::JoinerSeats(), lobby::HeldMachines(now) | Held(&endpoint));
        return m && m == p->machine;
    }
    if (!p) {
        for (auto& free : pending) if (!free.used) { p = &free; *p = Pending{}; p->used = true; p->endpoint = endpoint; p->began = now; break; }
        if (!p) {
            // Unauthenticated hellos must not hold every pending slot for 20 seconds.
            for (auto& candidate : pending) if (candidate.ticket.empty() && !candidate.request &&
                (!p || now - candidate.began > now - p->began)) p = &candidate;
            if (p) { *p = Pending{}; p->used = true; p->endpoint = endpoint; p->began = now; }
        }
    }
    if (p) p->hello = hello;
    return false;
}
bool HostBytes(const void* data, int bytes, const sockaddr_in& source, DWORD now) {
    if (!ma::IsPacket(data, bytes)) return false;
    if (!hostRequired || master::hosted.empty() || lobby::launchedMap >= 0) return true;
    uint8_t kind = 0; cm::Json value;
    if (!ma::Parse(data, bytes, kind, value)) return true;
    Pending* p = Find(source);
    if (!p || !ma::Live(now, p->began) || p->admitted || p->hello.build != lobby::build || p->hello.randomizer != lobby::randomizer) return true;
    std::string lobbyId, requestTicket, requestReservation;
    if (!value.TextAt("lobby", lobbyId, 96) || lobbyId != master::hosted || !value.TextAt("reservation", requestReservation, 96)) return true;
    if (kind == ma::Ticket) {
        if (!value.TextAt("ticket", requestTicket, 512)) return true;
        if (!p->ticket.empty() && (p->ticket != requestTicket || p->reservation != requestReservation)) return true;
        if (p->request || !p->challenge.empty()) return true;
        std::string room, boundReservation;
        if (master_relay::Active() && (!master_relay::Binding(source, room, boundReservation) || boundReservation != requestReservation)) return true;
        auto trial = lobby::table;
        const uint8_t machine = trial.Admit(source.sin_addr.s_addr, source.sin_port, p->hello.gamePort, now, lobby::JoinerSeats(), lobby::HeldMachines(now) | Held(&source));
        if (!machine) return true;
        p->ticket = requestTicket; p->reservation = requestReservation; p->machine = machine; p->lobbyId = master::hosted;
        p->relayRoom = room;
        p->request = master::Challenge(p->ticket.c_str(), PendingEndpoint(*p).c_str(), machine, p->relayRoom.c_str());
    } else if (kind == ma::Proof && !p->challenge.empty() && !p->request && p->reservation == requestReservation) {
        std::string receivedChallenge, receivedProof;
        if (!value.TextAt("challenge", receivedChallenge, 96) || receivedChallenge != p->challenge || !value.TextAt("proof", receivedProof, 64)) return true;
        auto args = cm::Json::Obj();
        args.object = {{"lobby", cm::Json::Text(master::hosted)}, {"ticket", cm::Json::Text(p->ticket)}, {"endpoint", cm::Json::Text(PendingEndpoint(*p))},
                       {"machine", cm::Json::Int(p->machine)}, {"challenge", cm::Json::Text(p->challenge)}, {"proof", cm::Json::Text(receivedProof)}};
        if (!p->relayRoom.empty()) { args.object["relay_room"] = cm::Json::Text(p->relayRoom); args.object["relay_peer"] = cm::Json::Int(1); }
        p->redeemArgs = args;
        p->request = master::Redeem(args); p->redeemAttempted = p->request != 0;
    }
    return true;
}
bool OnResult(const cm::Result& result) {
    for (auto& p : pending) {
        if (!p.used || !p.request || p.request != result.id) continue;
        p.request = 0;
        const DWORD now = GetTickCount();
        if (result.operation == cm::Operation::Abort) {
            if (result.ok || result.status == 404 || result.status == 401) p = Pending{};
            else p.retryAt = now + 1000;
            return true;
        }
        if (result.operation == cm::Operation::Redeem && !result.ok && (!result.status || result.status == 200 || result.status >= 500)) {
            p.retryAt = now + 500;
            if (p.abandoned || !ma::Live(now, p.began) || lobby::launchedMap >= 0) p.aborting = true;
            return true;
        }
        if (p.abandoned || !ma::Live(now, p.began) || !hostRequired || master::hosted.empty() || lobby::launchedMap >= 0) {
            if (p.redeemAttempted) { p.aborting = true; p.retryAt = now; return true; }
            p = Pending{}; return true;
        }
        if (!result.ok) { p = Pending{}; return true; }
        if (result.operation == cm::Operation::Challenge) {
            if (!result.value.TextAt("challenge", p.challenge, 96) || !result.value.TextAt("payload", p.payload, 1024)) p = Pending{};
        } else if (result.operation == cm::Operation::Redeem) {
            if (!result.value.TextAt("client_id", p.clientId, 96) || !cm::IntegerAt(result.value, "seats", 1, 1)) {
                p.aborting = true; p.retryAt = now; return true;
            }
            p.admitted = true;
            master_relay::Admitted(p.reservation);
            gate::Event("master admission verified for machine %u", p.machine);
        }
        return true;
    }
    return false;
}
bool JoinReservation(const cm::Result& result) {
    if (!result.ok || (result.operation != cm::Operation::Reserve && result.operation != cm::Operation::QuickPlay) || !cm::ValidResponse(result.operation, result.value)) return false;
    // Admission joins only the lobby path, never a retained story/level shortcut.
    if ((session && !matchend::Reusable()) || fromEnvironmentRole) return false;
    const auto& endpoint = *result.value.Find("endpoint");
    std::string ip; if (!endpoint.TextAt("ip", ip, 45)) return false;
    const auto port = static_cast<unsigned>(endpoint.Find("game_port")->number);
    char address[80]; std::snprintf(address, sizeof(address), "%s:%u", ip.c_str(), port);
    const auto* relay = result.value.Find("lobby")->Find("relay_required");
    const bool requireRelay = relay && relay->boolean;
    Reset();
    if (const auto* lan = requireRelay ? nullptr : result.value.Find("lan_endpoint")) {
        std::string localIp;
        if (!lan->TextAt("ip", localIp, 15) || !cm::PrivateIPv4(localIp)) return false;
        fallbackAddress = address;
        std::snprintf(address, sizeof(address), "%s:%u", localIp.c_str(), port);
    }
    if (!lobby::StartJoin(address)) return false;
    if (!result.value.TextAt("ticket", ticket, 512) || !result.value.TextAt("reservation", reservation, 96) || !result.value.TextAt("proof_key", proofKey, 64) ||
        !result.value.Find("lobby")->TextAt("id", joinLobby, 96) || !result.value.Find("lobby")->TextAt("map", joinMap, 64)) return false;
    joinRequired = true; joinAt = GetTickCount(); sentAt = 0;
    expectedHost.sin_family = AF_INET; expectedHost.sin_addr.s_addr = lobby::hostIp; expectedHost.sin_port = htons(static_cast<u_short>(port + coop_lobby::kLobbyPortOffset));
    if (requireRelay && !master_relay::BeginJoin(joinLobby, reservation, lobby::hostIp, port)) {
        master::Cancel(reservation.c_str()); lobby::Stop(); Reset(); return false;
    }
    return true;
}
bool JoinBytes(const void* data, int bytes, const sockaddr_in& source, DWORD now) {
    if (!ma::IsPacket(data, bytes)) return false;
    if (!joinRequired || !Same(source, expectedHost) || !ma::Live(now, joinAt)) return true;
    uint8_t kind = 0; cm::Json value;
    if (!ma::Parse(data, bytes, kind, value) || kind != ma::Challenge) return true;
    std::string lobbyId, rid, challengeId, opaque, observed;
    if (!value.TextAt("lobby", lobbyId) || lobbyId != joinLobby || !value.TextAt("reservation", rid) || rid != reservation ||
        !value.TextAt("challenge", challengeId) || !value.TextAt("payload", opaque, 1024) || !value.TextAt("endpoint", observed, 64) || !cm::IntegerAt(value, "machine", 1, 7)) return true;
    const auto machine = static_cast<unsigned>(value.Find("machine")->number);
    std::string room;
    if (master_relay::Active() && !master_relay::JoinRoom(room)) return true;
    if (!cm::MakeProof(proofKey, opaque, joinLobby, reservation, challengeId, observed, machine, proof, room)) return true;
    challenge = challengeId; payload = opaque; endpointText = observed; assigned = static_cast<uint8_t>(machine); sentAt = 0;
    return true;
}
bool WelcomeAllowed(const coop_lobby::Packet& p) {
    if (!joinRequired) return true;
    if (p.type == static_cast<uint8_t>(coop_lobby::Type::Launch) &&
        (coop_lobby::ModeFromFlags(p.flags) != 4 || coop_mpmap::MapIndex(joinMap.c_str()) < 0 || p.map != coop_mpmap::MapIndex(joinMap.c_str()))) return false;
    const bool accepted = !proof.empty() && assigned && p.machine == assigned;
    if (accepted) master_relay::Admitted(reservation);
    return accepted;
}
bool ProtectedJoin() { return joinRequired; }
bool ProtectedHost() { return hostRequired; }
void Tick(DWORD now) {
    for (auto& p : pending) {
        if (!p.used) continue;
        if (!p.admitted && p.redeemAttempted && !ma::Live(now, p.began, 60000)) {
            // Stop renewal when an uncertain admission cannot be reconciled.
            master::AbandonHosting(p.lobbyId.c_str());
            p = Pending{};
            gate::Event("master admission reconciliation exhausted; listing withdrawn");
            continue;
        }
        if (p.request) continue;
        if (p.aborting || (p.redeemAttempted && !p.admitted && !ma::Live(now, p.began))) {
            p.aborting = true;
            if (static_cast<LONG>(now - p.retryAt) >= 0) {
                p.request = master::Abort(p.lobbyId.c_str(), p.ticket.c_str()); p.retryAt = now + 1000;
            }
            continue;
        }
        if (p.redeemAttempted && !p.admitted && p.redeemArgs.type == cm::Json::Object && static_cast<LONG>(now - p.retryAt) >= 0) {
            p.request = master::Redeem(p.redeemArgs); p.retryAt = now + 500; continue;
        }
        bool member = false;
        for (const auto& m : lobby::table.members) if (m.used && m.ip == p.endpoint.sin_addr.s_addr && m.port == p.endpoint.sin_port) member = true;
        if (p.admitted && member) continue;
        if (!ma::Live(now, p.began)) {
            // Keep the request owner until a possibly successful redemption returns.
            if (p.request) continue;
            if (p.admitted) { p.admitted = false; p.aborting = true; p.began = now; p.retryAt = now; continue; }
            p = Pending{}; continue;
        }
        if (!p.challenge.empty() && !p.admitted && now - p.lastSent >= 300) {
            p.lastSent = now;
            auto args = cm::Json::Obj();
            args.object = {{"lobby", cm::Json::Text(master::hosted)}, {"reservation", cm::Json::Text(p.reservation)}, {"challenge", cm::Json::Text(p.challenge)},
                           {"payload", cm::Json::Text(p.payload)}, {"endpoint", cm::Json::Text(PendingEndpoint(p))}, {"machine", cm::Json::Int(p.machine)}};
            Send(ma::Challenge, args, p.endpoint);
        }
    }
    if (!joinRequired || lobby::role != lobby::Role::Join || lobby::joiner.state == coop_lobby::Joiner::State::Welcomed || lobby::joiner.state == coop_lobby::Joiner::State::Launched) return;
    if (!ma::Live(now, joinAt)) { master::Cancel(reservation.c_str()); lobby::Stop(); Reset(); gate::Event("master admission timed out"); return; }
    if (!master_relay::Active() && proof.empty() && !fallbackAddress.empty() && !triedFallback && now - joinAt >= 3000) {
        triedFallback = true;
        if (!lobby::StartJoin(fallbackAddress.c_str(), true)) { master::Cancel(reservation.c_str()); lobby::Stop(); Reset(); return; }
        expectedHost.sin_addr.s_addr = lobby::hostIp;
        expectedHost.sin_port = htons(static_cast<u_short>(lobby::hostGamePort + coop_lobby::kLobbyPortOffset));
        sentAt = 0;
        gate::Event("master admission trying public endpoint after LAN timeout");
    }
    if (sentAt && now - sentAt < 300) return;
    sentAt = now;
    auto args = cm::Json::Obj(); args.object = {{"lobby", cm::Json::Text(joinLobby)}, {"reservation", cm::Json::Text(reservation)}};
    if (proof.empty()) { args.object["ticket"] = cm::Json::Text(ticket); Send(ma::Ticket, args, expectedHost); }
    else { args.object["challenge"] = cm::Json::Text(challenge); args.object["proof"] = cm::Json::Text(proof); Send(ma::Proof, args, expectedHost); }
}
} // namespace master_admission
