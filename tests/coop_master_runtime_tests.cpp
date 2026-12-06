// Dead Space 2 United by Richard Hafer.
// Exercise the actual admission adapter with game and HTTP boundary stubs.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include "../src/coop_master_client.h"
#include "../src/coop_master_admission.h"
#include "../src/coop_lobby.h"
#include "../src/coop_mpmap.h"
#include <cassert>
#include <cstdio>
#pragma comment(lib, "ws2_32.lib")
namespace relay_io {
int Send(unsigned channel, SOCKET socket, const char* data, int length, int flags, const sockaddr* address, int bytes) {
    assert(channel == 3); return ::sendto(socket, data, length, flags, address, bytes);
}
}

bool session = false, fromEnvironmentRole = false;
namespace matchend { bool reusable = false; bool Reusable() { return reusable; } }
namespace gate { void Event(const char*, ...) {} }
namespace lobby {
SOCKET sock = INVALID_SOCKET;
coop_lobby::Host table;
coop_lobby::Joiner joiner;
uint32_t build = 1, randomizer = 2, hostIp = 0;
unsigned hostGamePort = 27015, starts = 0;
int launchedMap = -1;
enum class Role { None, Host, Join };
Role role = Role::None;
unsigned JoinerSeats() { return 7; }
uint32_t HeldMachines(DWORD) { return 0; }
bool StartJoin(const char* address, bool = false) {
    unsigned a, b, c, d, port;
    if (sscanf_s(address, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &port) != 5) return false;
    hostIp = htonl((a << 24) | (b << 16) | (c << 8) | d); hostGamePort = port;
    role = Role::Join; joiner = {}; ++starts; return true;
}
void Stop() { role = Role::None; }
}
namespace master {
namespace cm = coop_master;
std::string hosted = "host-lobby";
unsigned nextId = 0, challenges = 0, redemptions = 0, aborts = 0, abandons = 0, departures = 0, cancellations = 0;
unsigned closures = 0;
cm::Json redeemArgs;
std::string challengedEndpoint, challengedRoom;
uint32_t Challenge(const char*, const char* endpoint, unsigned, const char* room = "") { challengedEndpoint = endpoint; challengedRoom = room; ++challenges; return ++nextId; }
uint32_t Redeem(const cm::Json& args) { ++redemptions; redeemArgs = args; return ++nextId; }
uint32_t Abort(const char*, const char*) { ++aborts; return ++nextId; }
void AbandonHosting(const char*) { ++abandons; hosted.clear(); }
uint32_t Departed(const char*) { return ++departures; }
uint32_t Cancel(const char*) { return ++cancellations; }
uint32_t Close() { return ++closures; }
}
namespace master_relay {
bool active = false, bound = true, joinAvailable = true;
unsigned admissions = 0;
std::string room(32, 'a'), rid = "reservation";
void Reset() { active = false; }
bool Active() { return active; }
bool Binding(const sockaddr_in&, std::string& r, std::string& reservation) { r = room; reservation = rid; return bound; }
bool JoinRoom(std::string& r) { r = room; return bound; }
bool BeginJoin(const std::string&, const std::string&, uint32_t, unsigned) { active = joinAvailable; return active; }
void Admitted(const std::string&) { ++admissions; }
}
#include "../src/runtime_coop_master_admission.inc"

int main() {
    namespace cm = coop_master;
    namespace ma = master_admission;
    namespace wire = coop_master_admission;
    sockaddr_in client{}; client.sin_family = AF_INET; client.sin_addr.s_addr = htonl(INADDR_LOOPBACK); client.sin_port = htons(29016);
    auto other = client; other.sin_port = htons(29017);
    auto hello = coop_lobby::Make(coop_lobby::Type::Hello, 0, 1, 27016, lobby::build, lobby::randomizer);
    ma::RequireHost(); assert(ma::ProtectedHost());
    assert(!ma::HelloAllowed(hello, client, GetTickCount()));
    auto ticket = cm::Json::Obj();
    ticket.object = {{"lobby", cm::Json::Text(master::hosted)}, {"reservation", cm::Json::Text("reservation")}, {"ticket", cm::Json::Text("opaque-ticket")}};
    auto bytes = wire::Encode(wire::Ticket, ticket);
    assert(ma::HostBytes(bytes.data(), static_cast<int>(bytes.size()), other, GetTickCount())); assert(!master::challenges);
    ma::HostBytes(bytes.data(), static_cast<int>(bytes.size()), client, GetTickCount()); assert(master::challenges == 1);
    auto* pending = ma::Find(client); assert(pending && pending->request && pending->machine == 1);
    auto changed = hello; ++changed.gamePort; assert(!ma::HelloAllowed(changed, client, GetTickCount()));
    cm::Result challenge; challenge.id = pending->request; challenge.operation = cm::Operation::Challenge; challenge.ok = true;
    challenge.value = cm::Json::Obj(); challenge.value.object = {{"challenge", cm::Json::Text("challenge")}, {"payload", cm::Json::Text("bound-payload")}};
    assert(ma::OnResult(challenge));
    auto proof = cm::Json::Obj(); proof.object = {{"lobby", cm::Json::Text(master::hosted)}, {"reservation", cm::Json::Text("reservation")}, {"challenge", cm::Json::Text("challenge")}, {"proof", cm::Json::Text("proof")}};
    bytes = wire::Encode(wire::Proof, proof);
    ma::HostBytes(bytes.data(), static_cast<int>(bytes.size()), other, GetTickCount()); assert(!master::redemptions);
    ma::HostBytes(bytes.data(), static_cast<int>(bytes.size()), client, GetTickCount()); assert(master::redemptions == 1);
    assert(!ma::HelloAllowed(hello, client, GetTickCount()));
    cm::Result lost; lost.id = pending->request; lost.operation = cm::Operation::Redeem;
    ma::OnResult(lost); assert(!pending->admitted && pending->redeemAttempted);
    ma::Tick(GetTickCount() + 501); assert(master::redemptions == 2 && pending->request);
    cm::Result accepted; accepted.id = pending->request; accepted.operation = cm::Operation::Redeem; accepted.ok = true;
    accepted.value = cm::Json::Obj(); accepted.value.object = {{"client_id", cm::Json::Text("client")}, {"seats", cm::Json::Int(1)}};
    ma::OnResult(accepted); assert(pending->admitted && ma::HelloAllowed(hello, client, GetTickCount()));
    lobby::launchedMap = 1; assert(ma::ProtectedHost() && !ma::HelloAllowed(hello, client, GetTickCount())); lobby::launchedMap = -1;
    ma::Reset(); assert(pending->aborting && pending->abandoned);
    ma::Tick(GetTickCount() + 1001); assert(master::aborts == 1);
    cm::Result aborted; aborted.id = pending->request; aborted.operation = cm::Operation::Abort; aborted.ok = true;
    ma::OnResult(aborted); assert(!pending->used);

    ma::RequireHost(); pending = &ma::pending[0]; pending->used = true; pending->redeemAttempted = true;
    pending->began = GetTickCount() - 60001; pending->lobbyId = master::hosted;
    ma::Tick(GetTickCount()); assert(master::abandons == 1 && master::hosted.empty() && ma::ProtectedHost());

    ma::Reset(); ma::joinRequired = true; ma::joinAt = GetTickCount(); ma::expectedHost = other;
    ma::joinLobby = "join-lobby"; ma::reservation = "reservation";
    unsigned char secret[32]{}; ma::proofKey = cm::Base64(secret, sizeof(secret));
    auto claims = cm::Json::Obj(); claims.object = {{"id", cm::Json::Text("challenge")}, {"lobby", cm::Json::Text(ma::joinLobby)}, {"reservation", cm::Json::Text(ma::reservation)}, {"endpoint", cm::Json::Text("127.0.0.1:29016")}, {"machine", cm::Json::Int(2)}};
    auto payload = cm::Serialize(claims);
    auto message = claims; message.object.erase("id"); message.object["challenge"] = cm::Json::Text("challenge");
    message.object["payload"] = cm::Json::Text(cm::Base64(reinterpret_cast<const unsigned char*>(payload.data()), payload.size()));
    bytes = wire::Encode(wire::Challenge, message);
    ma::JoinBytes(bytes.data(), static_cast<int>(bytes.size()), client, GetTickCount()); assert(ma::proof.empty());
    ma::JoinBytes(bytes.data(), static_cast<int>(bytes.size()), other, GetTickCount()); assert(!ma::proof.empty() && ma::assigned == 2);
    coop_lobby::Packet welcome; welcome.machine = 1; assert(!ma::WelcomeAllowed(welcome)); welcome.machine = 2; assert(ma::WelcomeAllowed(welcome));
    ma::joinMap = "mp_gov"; welcome.type = static_cast<uint8_t>(coop_lobby::Type::Launch);
    welcome.map = static_cast<uint8_t>(coop_mpmap::MapIndex(ma::joinMap.c_str())); welcome.flags = coop_lobby::ModeFlags(4); assert(ma::WelcomeAllowed(welcome));
    welcome.flags = coop_lobby::ModeFlags(0); assert(!ma::WelcomeAllowed(welcome));
    welcome.flags = coop_lobby::ModeFlags(4); welcome.map = coop_lobby::kArenaFlag; assert(!ma::WelcomeAllowed(welcome));
    ma::Reset(); ma::joinRequired = true; ma::joinAt = GetTickCount() - 3001; ma::fallbackAddress = "127.0.0.1:27015";
    lobby::role = lobby::Role::Join; ma::Tick(GetTickCount()); assert(ma::triedFallback && lobby::starts == 1 && ma::ProtectedJoin());
    ma::Tick(GetTickCount()); assert(lobby::starts == 1);
    ma::joinAt = GetTickCount() - 20001; ma::Tick(GetTickCount()); assert(lobby::role == lobby::Role::None && !ma::ProtectedJoin() && master::cancellations == 1);
    for (auto& p : ma::pending) p = {};
    master::hosted = "relay-host"; ma::RequireHost(); master_relay::active = true;
    assert(!ma::HelloAllowed(hello, client, GetTickCount()));
    ticket.object["lobby"] = cm::Json::Text(master::hosted);
    bytes = wire::Encode(wire::Ticket, ticket);
    master_relay::rid = "another-reservation";
    const auto priorChallenges = master::challenges;
    ma::HostBytes(bytes.data(), static_cast<int>(bytes.size()), client, GetTickCount()); assert(master::challenges == priorChallenges);
    master_relay::rid = "reservation";
    ma::HostBytes(bytes.data(), static_cast<int>(bytes.size()), client, GetTickCount());
    pending = ma::Find(client); assert(pending && pending->request && master::challengedRoom == master_relay::room);
    assert(master::challengedEndpoint == "relay/" + master_relay::room + "/1");
    pending->request = 0; pending->challenge = "relay-challenge";
    auto relayProof = cm::Json::Obj(); relayProof.object = {{"lobby", cm::Json::Text(master::hosted)}, {"reservation", cm::Json::Text("reservation")},
        {"challenge", cm::Json::Text("relay-challenge")}, {"proof", cm::Json::Text("opaque-proof")}};
    bytes = wire::Encode(wire::Proof, relayProof);
    ma::HostBytes(bytes.data(), static_cast<int>(bytes.size()), client, GetTickCount());
    assert(master::redeemArgs.Find("relay_room")->string == master_relay::room && master::redeemArgs.Find("relay_peer")->number == 1);
    assert(master::redeemArgs.Find("endpoint")->string == master::challengedEndpoint);
    pending->request = 0; pending->admitted = true;
    assert(lobby::table.Admit(client.sin_addr.s_addr, client.sin_port, hello.gamePort, GetTickCount()) == pending->machine);
    master_relay::rid = "new-reservation"; master_relay::room.assign(32, 'b');
    assert(!ma::HelloAllowed(hello, client, GetTickCount()));
    assert(!pending->admitted && pending->abandoned && pending->aborting && lobby::table.Count() == 0);
    auto* replacement = ma::Find(client); assert(replacement && replacement != pending && replacement->ticket.empty());
    const auto retiredAborts = master::aborts;
    ma::Tick(GetTickCount()); assert(master::aborts == retiredAborts + 1);
    ticket.object["reservation"] = cm::Json::Text("new-reservation"); bytes = wire::Encode(wire::Ticket, ticket);
    ma::HostBytes(bytes.data(), static_cast<int>(bytes.size()), client, GetTickCount());
    assert(replacement->request && !replacement->admitted && replacement->relayRoom == master_relay::room);
    master_relay::room.assign(32, 'a'); master_relay::rid = "reservation";

    ma::Reset(); ma::joinRequired = true; ma::joinAt = GetTickCount(); ma::expectedHost = other;
    ma::joinLobby = "join-lobby"; ma::reservation = "reservation"; ma::proofKey = cm::Base64(secret, sizeof(secret));
    master_relay::active = true;
    claims.object["relay_room"] = cm::Json::Text(master_relay::room); claims.object["relay_peer"] = cm::Json::Int(1);
    claims.object["endpoint"] = cm::Json::Text("relay/" + master_relay::room + "/1");
    payload = cm::Serialize(claims);
    message.object["endpoint"] = claims.object["endpoint"];
    message.object["payload"] = cm::Json::Text(cm::Base64(reinterpret_cast<const unsigned char*>(payload.data()), payload.size()));
    bytes = wire::Encode(wire::Challenge, message);
    master_relay::room.assign(32, 'b');
    ma::JoinBytes(bytes.data(), static_cast<int>(bytes.size()), other, GetTickCount()); assert(ma::proof.empty());
    master_relay::room.assign(32, 'a');
    ma::JoinBytes(bytes.data(), static_cast<int>(bytes.size()), other, GetTickCount()); assert(!ma::proof.empty());
    ma::proof.clear(); ma::fallbackAddress = "127.0.0.1:27015"; ma::joinAt = GetTickCount() - 3001;
    lobby::role = lobby::Role::Join; lobby::joiner = {}; const auto priorStarts = lobby::starts;
    ma::Tick(GetTickCount()); assert(lobby::starts == priorStarts && !ma::triedFallback && master_relay::Active());

    cm::Result reservationReply; reservationReply.ok = true; reservationReply.operation = cm::Operation::Reserve;
    assert(cm::Parser(R"({"ticket":"ticket","proof_key":"key","reservation":"rid","expires_in":20,
        "endpoint":{"ip":"203.0.113.1","game_port":27015,"data_port":28015,"lobby_port":29015},
        "lan_endpoint":{"ip":"192.168.1.2","game_port":27015,"data_port":28015,"lobby_port":29015},
        "lobby":{"id":"lobby","name":"name","map":"mp_gov","region":"eu","phase":"waiting","relay_required":true,
        "transport_verified":false,"capacity":2,"players":1,"bots":0,"available":1,
        "compat":{"protocol":"p","build":"b","content":"c","rules":"r"}}})").Parse(reservationReply.value));
    assert(ma::JoinReservation(reservationReply) && master_relay::Active() && ma::fallbackAddress.empty());
    assert(lobby::hostIp == htonl(0xCB007101));
    const auto beforeLeave = master::cancellations;
    ma::Leave(); assert(!ma::ProtectedJoin() && !master_relay::Active() && master::cancellations == beforeLeave + 1);
    assert(ma::proofKey.empty() && ma::reservation.empty());
    session = true; matchend::reusable = false; assert(!ma::JoinReservation(reservationReply));
    matchend::reusable = true; assert(ma::JoinReservation(reservationReply));
    ma::Leave(); session = false; matchend::reusable = false;
    master_relay::joinAvailable = false;
    assert(!ma::JoinReservation(reservationReply) && lobby::role == lobby::Role::None && !ma::ProtectedJoin());
    std::puts("master runtime admission source, reconciliation, protection and fallback tests passed");
}
