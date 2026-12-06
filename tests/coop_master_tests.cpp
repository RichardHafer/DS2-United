// Dead Space 2 United by Richard Hafer.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include "../src/coop_master_client.h"
#include "../src/coop_master_admission.h"
#include <cassert>
#include <cstdio>
#pragma comment(lib, "ws2_32.lib")

static coop_master::Json UdpRoundtrip(uint8_t kind, const coop_master::Json& input) {
    WSADATA ws{}; assert(WSAStartup(MAKEWORD(2, 2), &ws) == 0);
    SOCKET sender = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), receiver = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    assert(sender != INVALID_SOCKET && receiver != INVALID_SOCKET);
    sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(receiver, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0);
    int size = sizeof(local); assert(getsockname(receiver, reinterpret_cast<sockaddr*>(&local), &size) == 0);
    DWORD timeout = 1000; assert(setsockopt(receiver, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0);
    const auto wire = coop_master_admission::Encode(kind, input); assert(!wire.empty());
    assert(sendto(sender, wire.data(), static_cast<int>(wire.size()), 0, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == static_cast<int>(wire.size()));
    char buffer[1200]; sockaddr_in from{}; size = sizeof(from);
    const int received = recvfrom(receiver, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &size);
    assert(received == static_cast<int>(wire.size()) && from.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    uint8_t actual = 0; coop_master::Json output;
    assert(coop_master_admission::Parse(buffer, received, actual, output) && actual == kind);
    closesocket(sender); closesocket(receiver); WSACleanup(); return output;
}

static coop_master::Result Wait(coop_master::Worker& worker, uint32_t id) {
    assert(id);
    const auto start = GetTickCount64();
    coop_master::Result result;
    while (!worker.Poll(result)) { assert(GetTickCount64() - start < 10000); Sleep(5); }
    if (!result.ok) std::fprintf(stderr, "master operation failed: %u %s\n", result.status, result.error.c_str());
    assert(result.id == id && result.ok);
    return result;
}

int main(int argc, char** argv) {
    using namespace coop_master;
    Json v;
    assert(Parser("{\"x\":[true,null,-4,\"hello\\nthere\"]}").Parse(v));
    assert(Parser(Serialize(v)).Parse(v));
    for (const auto* bad : {"{\"a\":1,\"a\":2}", "{\"x\":01}", "{\"x\":9223372036854775808}", "{\"x\":NaN}", "{\"x\":1.5}", "{\"x\":\"\\u0000\"}", "[1,]", "true false"}) assert(!Parser(bad).Parse(v));
    assert(!Parser(std::string(18, '[') + "0" + std::string(18, ']')).Parse(v));
    assert(!Parser(std::string(262145, ' ')).Parse(v));
    assert(Parser("{\"lobbies\":[]}").Parse(v) && ValidResponse(Operation::List, v));
    assert(Parser("{\"lobbies\":[{}]}").Parse(v) && !ValidResponse(Operation::List, v));
    assert(Parser("{\"ip\":\"127.0.0.1\",\"game_port\":27015,\"data_port\":28015,\"lobby_port\":29015}").Parse(v) && ValidEndpoint(v));
    v.object["ip"] = Json::Text("127.0.0.999"); assert(!ValidEndpoint(v));
    v.object["ip"] = Json::Text("127.0.0.1"); v.object["data_port"] = Json::Int(1); assert(!ValidEndpoint(v));
    for (const char* ip : {"10.0.0.1", "172.16.0.1", "172.31.255.254", "192.168.0.1"}) assert(PrivateIPv4(ip));
    for (const char* ip : {"127.0.0.1", "172.32.0.1", "169.254.0.1", "10.00.0.1", "0.0.0.0", "10.0.0.1.1", "10.0.0."}) assert(!PrivateIPv4(ip));
    Worker worker;
    assert(!worker.Start(Config{}));
    Config insecure; insecure.enabled = true; insecure.url = L"http://example.com"; assert(!worker.Start(insecure));
    insecure.url = L"https://user:password@example.com"; assert(!worker.Start(insecure));
    assert(worker.List(Compatibility{}) == 0);
    assert(!coop_master_admission::IsPacket(nullptr, 4));
    coop_master_admission::HostContract contract{2, 4, 1};
    assert(contract.Valid(1) && contract.Matches(2, 4, 1, 2));
    assert(!contract.Valid(0) && !contract.Matches(3, 4, 1, 2) && !contract.Matches(2, 0, 1, 2) && !contract.Matches(2, 4, 1, 3));
    contract.capacity = 9; assert(!contract.Valid(1)); contract.capacity = 1; assert(!contract.Valid(1)); contract.capacity = 4; contract.map = -1; assert(!contract.Valid(1));
    assert(coop_master_admission::FreeMachine(0x0F, 1) == 4 && coop_master_admission::FreeMachine(0xFF, 7) == 0);
    assert(coop_master_admission::Live(0x20, 0xFFFFFFF0) && !coop_master_admission::Live(20000, 0));
    auto packet = Json::Obj(); packet.object["ticket"] = Json::Text("ticket");
    const auto wire = coop_master_admission::Encode(coop_master_admission::Ticket, packet);
    uint8_t kind = 0; assert(!coop_master_admission::Parse(wire.data(), static_cast<int>(wire.size()) - 1, kind, v));
    packet.object["ticket"] = Json::Text(std::string(1001, 'a')); assert(coop_master_admission::Encode(coop_master_admission::Ticket, packet).empty());
    if (argc == 2) {
        Config local; local.enabled = true;
        const std::string url(argv[1]); local.url.assign(url.begin(), url.end());
        Worker host, guest;
        assert(host.Start(local) && guest.Start(local));
        Compatibility compat{"native-test", "test", "public", "casual"};
        auto create = Json::Obj();
        create.object = {{"name", Json::Text("Native test")}, {"map", Json::Text("mp_gov")}, {"region", Json::Text("eu")}, {"capacity", Json::Int(2)}, {"port", Json::Int(27015)}, {"compat", compat.ToJson()}};
        create.object["phase"] = Json::Text("waiting");
        auto lobby = Wait(host, host.Create(create));
        std::string lobbyId; assert(lobby.value.Find("lobby")->TextAt("id", lobbyId));
        auto listing = Wait(guest, guest.List(compat)); assert(listing.value.Find("lobbies")->array.size() == 1);
        auto match = Wait(guest, guest.QuickPlay(compat, "eu"));
        std::string ticket; assert(match.value.TextAt("ticket", ticket));
        auto challenge = Wait(host, host.Challenge(lobbyId, ticket, "127.0.0.1:29015", 1));
        std::string proofKey, reservation, challengeId, payload, proof;
        assert(match.value.TextAt("proof_key", proofKey) && match.value.TextAt("reservation", reservation));
        assert(challenge.value.TextAt("challenge", challengeId) && challenge.value.TextAt("payload", payload, 1024));
        auto challengeWire = Json::Obj();
        challengeWire.object = {{"lobby", Json::Text(lobbyId)}, {"reservation", Json::Text(reservation)}, {"challenge", Json::Text(challengeId)}, {"payload", Json::Text(payload)}, {"endpoint", Json::Text("127.0.0.1:29015")}, {"machine", Json::Int(1)}};
        const auto receivedChallenge = UdpRoundtrip(coop_master_admission::Challenge, challengeWire);
        assert(receivedChallenge.TextAt("payload", payload, 1024));
        assert(!MakeProof(proofKey, payload, "another-lobby", reservation, challengeId, "127.0.0.1:29015", 1, proof));
        assert(MakeProof(proofKey, payload, lobbyId, reservation, challengeId, "127.0.0.1:29015", 1, proof));
        auto proofWire = Json::Obj(); proofWire.object = {{"lobby", Json::Text(lobbyId)}, {"reservation", Json::Text(reservation)}, {"challenge", Json::Text(challengeId)}, {"proof", Json::Text(proof)}};
        const auto receivedProof = UdpRoundtrip(coop_master_admission::Proof, proofWire); assert(receivedProof.TextAt("proof", proof));
        auto redeem = Json::Obj();
        redeem.object = {{"lobby", Json::Text(lobbyId)}, {"ticket", Json::Text(ticket)}, {"endpoint", Json::Text("127.0.0.1:29015")}, {"machine", Json::Int(1)}, {"challenge", Json::Text(challengeId)}, {"proof", Json::Text(proof)}};
        auto admission = Wait(host, host.Redeem(redeem)); assert(admission.value.Find("admitted")->boolean);
        Wait(host, host.Close(lobbyId));
        host.Stop(); guest.Stop();
        std::puts("native WinHTTP directory/create/quickplay/redeem loopback passed");
    }
    std::puts("master protocol and worker configuration tests passed");
}
