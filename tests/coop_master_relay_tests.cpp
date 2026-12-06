// Dead Space 2 United by Richard Hafer.
#include "../src/coop_master_relay.h"
#include "../src/coop_master_admission.h"
#include <cassert>
#include <cstdio>
using namespace coop_master;

template<class F> void Until(F check) {
    const auto start = GetTickCount64();
    while (!check()) { assert(GetTickCount64() - start < 5000); Sleep(2); }
}
static Result Wait(Worker& worker, uint32_t id, bool expected = true) {
    assert(id); Result result;
    Until([&] { return worker.Poll(result); });
    if (result.ok != expected) std::fprintf(stderr, "unexpected control result: %u %s\n", result.status, result.error.c_str());
    assert(result.id == id && result.ok == expected); return result;
}
static std::string Field(const Json& value, const char* key) {
    std::string text; assert(value.TextAt(key, text, 1024)); return text;
}
static Json Array(std::initializer_list<int> values) {
    Json array; array.type = Json::Array;
    for (int value : values) array.array.push_back(Json::Int(value)); return array;
}
static Json Fixture(bool bootstrap) {
    auto v = Json::Obj();
    v.object = {{"protocol", Json::Text(bootstrap ? "united-relay-bootstrap-1" : "united-relay-1")},
        {"lobby", Json::Text("lobby")}, {"room", Json::Text(std::string(32, 'a'))}, {"secret", Json::Text(std::string(43, 'A'))},
        {"peer", Json::Int(1)}, {"members", Array({0, 1})}, {"channels", bootstrap ? Array({3}) : Array({1, 2, 3})},
        {"expires_in", Json::Int(20)}};
    auto endpoint = Json::Obj(); endpoint.object = {{"ip", Json::Text("127.0.0.1")}, {"port", Json::Int(41000)}}; v.object["endpoint"] = endpoint;
    if (bootstrap) {
        v.object["reservation"] = Json::Text("reservation"); v.object["remote_peer"] = Json::Int(0); v.object["stage"] = Json::Text("pending");
        auto route = Json::Obj(); route.object = {{"kind", Json::Text("relay")}, {"room", v.object["room"]}, {"peer", Json::Int(1)},
            {"endpoint", Json::Text("relay/" + std::string(32, 'a') + "/1")}}; v.object["route"] = route;
    } else {
        v.object["match_id"] = Json::Text("0123456789abcdef"); v.object["phase"] = Json::Text("loading");
        Json roster; roster.type = Json::Array;
        for (int peer : {0, 1}) { auto row = Json::Obj(); row.object = {{"peer", Json::Int(peer)}, {"machine", Json::Int(peer ? 5 : 0)}}; roster.array.push_back(row); }
        v.object["roster"] = roster;
    }
    return v;
}
static Result Response(const Json& value, Operation operation) {
    Result r; r.value = value; r.operation = operation; r.ok = true; r.requestStartedAt = 1000; return r;
}
static void Schemas() {
    for (bool bootstrap : {false, true}) {
        const auto good = Fixture(bootstrap);
        const auto operation = bootstrap ? Operation::RelayBootstrap : Operation::RelayCredential;
        assert(ValidResponse(operation, good));
        for (const auto& field : good.object) {
            auto bad = good; bad.object.erase(field.first); assert(!ValidResponse(operation, bad));
            bad = good; bad.object[field.first] = Json::Bool(true); assert(!ValidResponse(operation, bad));
        }
        auto bad = good; bad.object["secret"] = Json::Text(std::string(42, 'A') + "B"); assert(!ValidResponse(operation, bad));
        bad = good; bad.object["members"] = Array({1, 0}); assert(!ValidResponse(operation, bad));
        bad = good; bad.object["channels"] = Array({3, 3}); assert(!ValidResponse(operation, bad));
        bad = good; bad.object["endpoint"].object["ip"] = Json::Text("127.00.0.1"); assert(!ValidResponse(operation, bad));
        bad = good; bad.object["endpoint"].object["ip"] = Json::Text("224.0.0.1"); assert(!ValidResponse(operation, bad));
        bad = good; bad.object["expires_in"] = Json::Int(46); assert(!ValidResponse(operation, bad));
    }
    auto boot = Fixture(true); RelayGrant grant;
    auto br = Response(boot, Operation::RelayBootstrap);
    assert(BootstrapGrant(br, "lobby", "reservation", 1, "pending", 1, 0, grant, 2000));
    assert(grant.allocation.channels == 8 && grant.allocation.members == 3 && grant.machineByPeer[1] == 255);
    assert(grant.allocation.expiresAt == 20000 && grant.allocation.lifetimeMs == 18000);
    assert(!BootstrapGrant(br, "other", "reservation", 1, "pending", 1, 0, grant, 2000));
    assert(!BootstrapGrant(br, "lobby", "old-reservation", 1, "pending", 1, 0, grant, 2000));
    assert(!BootstrapGrant(br, "lobby", "reservation", 0, "pending", 1, 0, grant, 2000));
    assert(!BootstrapGrant(br, "lobby", "reservation", 1, "pending", 0, 0, grant, 2000));
    assert(!BootstrapGrant(br, "lobby", "reservation", 1, "admitted_lobby", 1, 0, grant, 2000));
    assert(!BootstrapGrant(br, "lobby", "reservation", 1, "pending", 1, 0, grant, 20000));
    assert(!BootstrapGrant(br, "lobby", "reservation", 1, "pending", 1, 0, grant, 999));
    br.requestStartedAt = 0; assert(!BootstrapGrant(br, "lobby", "reservation", 1, "pending", 1, 0, grant, 2000));
    boot.object["route"].object["room"] = Json::Text(std::string(32, 'b')); assert(!ValidRelayResponse(boot, true));
    auto match = Fixture(false);
    auto mr = Response(match, Operation::RelayCredential);
    assert(MatchGrant(mr, "lobby", "0123456789abcdef", 5, 0x21, "loading", 2, 0, grant, 2000));
    assert(grant.allocation.peer == 1 && grant.machineByPeer[1] == 5 && grant.allocation.channels == 14);
    assert(!MatchGrant(mr, "lobby", "0123456789abcdee", 5, 0x21, "loading", 2, 0, grant, 2000));
    assert(!MatchGrant(mr, "lobby", "0123456789abcdef", 1, 0x21, "loading", 2, 0, grant, 2000));
    assert(!MatchGrant(mr, "lobby", "0123456789abcdef", 5, 0x23, "loading", 2, 0, grant, 2000));
    assert(!MatchGrant(mr, "lobby", "0123456789abcdef", 5, 0x21, "results", 2, 0, grant, 2000));
    assert(!MatchGrant(mr, "lobby", "0123456789abcdef", 5, 0x21, "loading", 2, 0, grant, 20000));
    match.object["roster"].array[1].object["machine"] = Json::Int(0); assert(!ValidRelayResponse(match, false));
    match = Fixture(false); match.object["members"] = Array({0, 1, 2});
    auto unordered = Json::Obj(); unordered.object = {{"peer", Json::Int(2)}, {"machine", Json::Int(2)}};
    match.object["roster"].array.push_back(unordered); assert(!ValidRelayResponse(match, false));
    match = Fixture(false); match.object["phase"] = Json::Text("results"); assert(!ValidRelayResponse(match, false));
    match.object["channels"] = Array({2, 3}); assert(ValidRelayResponse(match, false));
    auto list = Json::Obj(); Json entries; entries.type = Json::Array; list.object["bootstraps"] = entries;
    assert(ValidResponse(Operation::RelayBootstrapList, list));
    entries.array.push_back(Fixture(true)); list.object["bootstraps"] = entries; assert(ValidBootstrapList(list));
    entries.array.push_back(Fixture(true)); list.object["bootstraps"] = entries; assert(!ValidBootstrapList(list));
    assert(!DecodeRelayGrant(Result{}, 1, 0, 2000, grant));
    const auto room = std::string(32, 'a'), endpoint = "relay/" + room + "/1", key = std::string(43, 'A');
    auto claims = Json::Obj(); claims.object = {{"lobby", Json::Text("lobby")}, {"reservation", Json::Text("reservation")},
        {"id", Json::Text("challenge")}, {"endpoint", Json::Text(endpoint)}, {"machine", Json::Int(5)},
        {"relay_room", Json::Text(room)}, {"relay_peer", Json::Int(1)}};
    const auto raw = Serialize(claims), payload = Base64(reinterpret_cast<const unsigned char*>(raw.data()), raw.size()); std::string proof;
    assert(MakeProof(key, payload, "lobby", "reservation", "challenge", endpoint, 5, proof, room));
    assert(!MakeProof(key, payload, "lobby", "reservation", "challenge", endpoint, 5, proof) && proof.empty());
    assert(!MakeProof(key, payload, "lobby", "reservation", "challenge", endpoint, 5, proof, std::string(32, 'b')));
    assert(!MakeProof(key, payload, "lobby", "reservation", "challenge", endpoint, 4, proof, room));
    std::puts("native relay control schema and identity tests passed");
}
static void Install(coop_relay::Worker& worker, const RelayGrant& grant) {
    Until([&] { return worker.InstallAllocation(grant.allocation); });
    Until([&] { coop_relay::Snapshot s; return worker.Status(s) && s.serial == grant.allocation.serial && s.state == coop_relay::State::Ready; });
}
static std::vector<uint8_t> Transfer(coop_relay::Worker& sender, coop_relay::Worker& receiver, uint64_t serial,
                                    uint8_t target, uint8_t channel, const void* data, size_t size) {
    Until([&] { return sender.QueueDatagram(serial, target, channel, data, size); });
    coop_relay::Datagram d;
    Until([&] { return receiver.PollDatagram(d); });
    assert(d.serial == serial && d.channel == channel && d.source == 1 - target && d.size == size);
    assert(!size || !std::memcmp(data, d.data.data(), size));
    return std::vector<uint8_t>(d.data.begin(), d.data.begin() + size);
}
static Json Message(coop_relay::Worker& sender, coop_relay::Worker& receiver, uint8_t target, uint8_t kind, const Json& value) {
    const auto wire = coop_master_admission::Encode(kind, value); assert(!wire.empty());
    const auto received = Transfer(sender, receiver, 1, target, 3, wire.data(), wire.size());
    Json out; uint8_t actual = 0;
    assert(coop_master_admission::Parse(reinterpret_cast<const char*>(received.data()), static_cast<int>(received.size()), actual, out) && actual == kind);
    return out;
}
static void Live(const char* url) {
    Config config; config.enabled = true; const std::string address(url); config.url.assign(address.begin(), address.end());
    Worker host, guest; assert(host.Start(config) && guest.Start(config));
    Compatibility compat{"native-relay", "test", "public", "casual"};
    auto create = Json::Obj(); create.object = {{"name", Json::Text("Native relay test")}, {"map", Json::Text("mp_gov")},
        {"region", Json::Text("eu")}, {"capacity", Json::Int(2)}, {"port", Json::Int(27015)}, {"compat", compat.ToJson()}, {"phase", Json::Text("waiting")}, {"relay_required", Json::Bool(true)}};
    const auto created = Wait(host, host.Create(create)); const auto lobby = Field(*created.value.Find("lobby"), "id");
    const auto reserved = Wait(guest, guest.QuickPlay(compat, "eu"));
    assert(created.value.Find("lobby")->Find("relay_required")->boolean && reserved.value.Find("lobby")->Find("relay_required")->boolean);
    const auto rid = Field(reserved.value, "reservation"), ticket = Field(reserved.value, "ticket"), key = Field(reserved.value, "proof_key");
    const auto gb = Wait(guest, guest.RelayBootstrap(lobby, rid)); const auto room = Field(gb.value, "room");
    const auto listed = Wait(host, host.RelayBootstrapList(lobby)); assert(listed.value.Find("bootstraps")->array.size() == 1);
    assert(Field(listed.value.Find("bootstraps")->array[0], "reservation") == rid);
    const auto hb = Wait(host, host.RelayBootstrap(lobby, rid));
    RelayGrant hg, gg; assert(BootstrapGrant(hb, lobby, rid, 0, "pending", 1, htonl(INADDR_LOOPBACK), hg));
    assert(BootstrapGrant(gb, lobby, rid, 1, "pending", 1, htonl(INADDR_LOOPBACK), gg));
    auto hu = std::make_unique<coop_relay::Worker>(), gu = std::make_unique<coop_relay::Worker>(); assert(hu->Start() && gu->Start());
    Install(*hu, hg); Install(*gu, gg);
    auto ticketWire = Json::Obj(); ticketWire.object = {{"lobby", Json::Text(lobby)}, {"reservation", Json::Text(rid)}, {"ticket", Json::Text(ticket)}};
    const auto arrived = Message(*gu, *hu, 0, coop_master_admission::Ticket, ticketWire);
    const auto endpoint = "relay/" + room + "/1";
    const auto challenge = Wait(host, host.Challenge(lobby, Field(arrived, "ticket"), endpoint, 5, room));
    auto challengeWire = Json::Obj(); challengeWire.object = {{"lobby", Json::Text(lobby)}, {"reservation", Json::Text(rid)},
        {"challenge", *challenge.value.Find("challenge")}, {"payload", *challenge.value.Find("payload")}, {"endpoint", Json::Text(endpoint)}, {"machine", Json::Int(5)}};
    const auto received = Message(*hu, *gu, 1, coop_master_admission::Challenge, challengeWire); std::string proof;
    assert(MakeProof(key, Field(received, "payload"), lobby, rid, Field(received, "challenge"), endpoint, 5, proof, room));
    auto proofWire = Json::Obj(); proofWire.object = {{"lobby", Json::Text(lobby)}, {"reservation", Json::Text(rid)},
        {"challenge", *received.Find("challenge")}, {"proof", Json::Text(proof)}};
    const auto receivedProof = Message(*gu, *hu, 0, coop_master_admission::Proof, proofWire);
    auto redeem = Json::Obj(); redeem.object = {{"lobby", Json::Text(lobby)}, {"ticket", Json::Text(ticket)}, {"endpoint", Json::Text(endpoint)},
        {"machine", Json::Int(5)}, {"challenge", *receivedProof.Find("challenge")}, {"proof", *receivedProof.Find("proof")},
        {"relay_room", Json::Text(room)}, {"relay_peer", Json::Int(1)}};
    const auto admitted = Wait(host, host.Redeem(redeem)); Wait(host, host.Redeem(redeem));
    auto wrong = redeem; wrong.object.erase("relay_room"); assert(Wait(host, host.Redeem(wrong), false).status == 403);
    const auto renewed = Wait(guest, guest.RelayBootstrap(lobby, rid)); assert(Field(renewed.value, "stage") == "admitted_lobby");
    const std::string match = "0123456789abcdef";
    auto provision = Json::Obj(); Json members; members.type = Json::Array; members.array.push_back(*admitted.value.Find("client_id"));
    provision.object = {{"lobby", Json::Text(lobby)}, {"match_id", Json::Text(match)}, {"members", members}};
    const auto hp = Wait(host, host.RelayProvision(provision)); const auto gp = Wait(guest, guest.RelayCredential(lobby, match));
    assert(Wait(host, host.RelayBootstrapClose(lobby, rid, room, match), false).status == 409);
    auto hm = std::make_unique<coop_relay::Worker>(), gm = std::make_unique<coop_relay::Worker>(); assert(hm->Start() && gm->Start());
    assert(MatchGrant(hp, lobby, match, 0, 0x21, "loading", 2, htonl(INADDR_LOOPBACK), hg));
    assert(MatchGrant(gp, lobby, match, 5, 0x21, "loading", 2, htonl(INADDR_LOOPBACK), gg));
    Install(*hm, hg); Install(*gm, gg);
    for (uint8_t channel : {uint8_t(1), uint8_t(2), uint8_t(3)}) {
        std::vector<uint8_t> data(8192); for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i + channel);
        Transfer(*hm, *gm, 2, 1, channel, data.data(), data.size()); Transfer(*gm, *hm, 2, 0, channel, data.data(), data.size());
    }
    Wait(host, host.RelayBootstrapClose(lobby, rid, room, match)); Wait(host, host.RelayBootstrapClose(lobby, rid, room, match));
    auto heartbeat = Json::Obj(); heartbeat.object = {{"lobby", Json::Text(lobby)}, {"phase", Json::Text("playing")}};
    Wait(host, host.Heartbeat(heartbeat));
    heartbeat.object["phase"] = Json::Text("results"); Wait(host, host.Heartbeat(heartbeat));
    assert(!MatchGrant(hp, lobby, match, 0, 0x21, "results", 2, htonl(INADDR_LOOPBACK), hg));
    const auto hr = Wait(host, host.RelayCredential(lobby, match)), gr = Wait(guest, guest.RelayCredential(lobby, match));
    assert(MatchGrant(hr, lobby, match, 0, 0x21, "results", 2, htonl(INADDR_LOOPBACK), hg));
    assert(MatchGrant(gr, lobby, match, 5, 0x21, "results", 2, htonl(INADDR_LOOPBACK), gg));
    Install(*hm, hg); Install(*gm, gg);
    assert(!hm->QueueDatagram(2, 1, 1, "x", 1));
    Transfer(*hm, *gm, 2, 1, 2, "result", 6); Transfer(*gm, *hm, 2, 0, 3, "ack", 3);
    Wait(host, host.RelayClose(lobby, match)); Wait(host, host.Close(lobby));
    std::puts("native WinHTTP + U2RL bootstrap/admission/frozen-match/close loopback passed");
}
int main(int argc, char** argv) { Schemas(); if (argc == 2) Live(argv[1]); }
