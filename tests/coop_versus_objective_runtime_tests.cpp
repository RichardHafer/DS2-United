// Dead Space 2 United by Richard Hafer.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>
#include "../src/coop_peers.h"
#include "../src/coop_versus.h"
#include "../src/coop_versus_objective_session.h"
#include "../src/generated_versus_objectives.h"

namespace obj = coop_versus_objectives;
namespace wire = coop_versus_objective_protocol;
namespace flow = coop_versus_objective_session;
namespace cat = coop_versus_catalog;
namespace delivery = coop_versus_delivery;
struct Boundary {
    bool onMap = true, gameplay = false, visit = true, restarting = false, change = false, returning = false;
    bool remotePresent = true, remoteConnected = true, remoteSilent = false, wrongSlot = false;
    bool failProject = false, catalog = true;
    unsigned projections = 0, consumed = 0, unlocks = 0, aborts = 0;
};
Boundary boundaries[2];
unsigned machineIndex = 0;
DWORD simulatedNow = 1;
DWORD TestTickCount() { return simulatedNow; }
bool network = true;
SOCKET dataSock = 1;
struct { uint32_t token = 100; } peerReadiness;
struct { coop_peers::Peer peers[coop_peers::kMaxPeers]; } peerTable;
bool IsHost() { return machineIndex == 0; }
constexpr unsigned kDataPortOffset = 1;
namespace reghost { uintptr_t ConnectionTo(uint32_t, unsigned) { return boundaries[machineIndex].remoteConnected ? 1u : 0u; } }
bool LevelChangePending() { return boundaries[machineIndex].change; }
namespace coop_mpmap { constexpr unsigned kRunning = 16; enum class Phase { Arrived, Returning }; }
namespace mpnative { bool enabled = true; bool InVersus() { return true; } }
namespace mpmap {
int mapIndex = 0;
struct { coop_mpmap::Phase phase = coop_mpmap::Phase::Arrived; } visit;
bool InVisit() { return boundaries[machineIndex].visit; }
unsigned LmState(void*) { return boundaries[machineIndex].onMap ? coop_mpmap::kRunning : 0; }
}
namespace lobby { uint64_t versusMatchId = 0x1234567800000001ull; uint8_t versusMembers = 3; }
namespace versus {
bool aborted = false, loadCycleSeen = true;
coop_versus::Match match;
bool OnMap() { return boundaries[machineIndex].onMap; }
bool GameplayReady() { return boundaries[machineIndex].gameplay; }
bool Restarting() { return boundaries[machineIndex].restarting; }
void AbortMatch(DWORD, const char*) { aborted = true; ++boundaries[machineIndex].aborts; }
}
namespace notice { void Enqueue(const char*) {} }
namespace gate { void Event(const char*, ...) {} }
struct Datagram { unsigned from, to; wire::Packet packet; };
std::deque<Datagram> packets;
unsigned packetCount = 0, ackCount = 0;
bool lossy = false;
bool corruptApplied = false;
int TestSendto(SOCKET, const char* data, int length, int, const sockaddr* address, int) {
    assert(length == sizeof(wire::Packet));
    const auto* to = reinterpret_cast<const sockaddr_in*>(address);
    const unsigned recipient = to->sin_addr.s_addr - 1;
    assert(recipient < 2 && recipient != machineIndex);
    wire::Packet packet;
    std::memcpy(&packet, data, sizeof(packet));
    if (corruptApplied && packet.kind == wire::Applied && packet.state == static_cast<uint8_t>(obj::State::Consumed)) ++packet.position.x;
    if (lossy && (++packetCount % 5 == 0 || (packet.kind == wire::Ack && ++ackCount % 3 == 0))) return length;
    packets.push_back({machineIndex, recipient, packet});
    return length;
}
namespace objective_native {
bool Installed() { return true; }
bool CatalogReady(unsigned map) { return map < 7 && boundaries[machineIndex].catalog; }
void Reset() {}
void SetMap(unsigned) {}
bool ValidateIntent(unsigned machine, obj::Command& command, const char*& reason) {
    reason = "stub native validation";
    command.position = {static_cast<float>(machine), 0, 0};
    return machine < 2;
}
bool Project(const obj::Item&, const obj::Item& after, obj::Key, uint64_t, bool, const char*& reason) {
    auto& b = boundaries[machineIndex];
    ++b.projections;
    if (b.failProject) { reason = "stub native mutation failed after side effect"; return false; }
    if (after.state == obj::State::Consumed) ++b.consumed;
    return true;
}
bool FinalizeConsume(const obj::Item& item, obj::Key, uint64_t, const char*&) {
    assert(machineIndex == 0 && item.state == obj::State::Consumed);
    // The real unlock may end the round; every native inventory must precede it.
    assert(boundaries[0].consumed && boundaries[1].consumed);
    ++boundaries[0].unlocks;
    return true;
}
}
#define GetTickCount TestTickCount
namespace relay_io {
int Send(unsigned channel, SOCKET s, const char* b, int n, int f, const sockaddr* a, int l) {
    assert(channel == 2); return TestSendto(s,b,n,f,a,l);
}
}
#include "../src/runtime_coop_versus_objective_net.inc"
#undef GetTickCount

// Only engine/transport boundaries are stubbed. Save/restore the actual runtime
// globals to execute two independent processes in one deterministic test.
struct Runtime {
    flow::Host<> host;
    wire::Replica<> replica;
    delivery::Outbox<wire::Packet, 32, 8> outbox;
    delivery::Inbox<wire::Packet, 64> inbox;
    obj::Epoch epoch;
    uint64_t identities[8]{};
    uint8_t members = 0;
    unsigned map = 7, bootstrap = 0;
    bool failed = false, finalizePending = false, aborted = false, loadCycleSeen = true;
    DWORD failedAt = 0, failedSentAt = 0, pendingAt = 0, disconnectedAt = 0;
    bool connectionMissing = false;
    uint64_t pendingRequest = 0, nextRequest = 0;
    std::deque<wire::Packet> intents;
    coop_versus::Match match;
} runtimes[2];
void Save(unsigned index) {
    auto& r = runtimes[index];
    r.host = objective_net::host; r.replica = objective_net::replica; r.outbox = objective_net::outbox; r.inbox = objective_net::inbox;
    r.epoch = objective_net::epoch; std::copy(std::begin(objective_net::identities), std::end(objective_net::identities), r.identities);
    r.members = objective_net::members; r.map = objective_net::map; r.bootstrap = objective_net::bootstrap;
    r.failed = objective_net::failed; r.finalizePending = objective_net::finalizePending;
    r.failedAt = objective_net::failedAt; r.failedSentAt = objective_net::failedSentAt; r.pendingAt = objective_net::pendingAt;
    r.disconnectedAt = objective_net::disconnectedAt; r.connectionMissing = objective_net::connectionMissing;
    r.pendingRequest = objective_net::pendingRequest; r.nextRequest = objective_net::nextRequest; r.intents = objective_net::intents;
    r.aborted = versus::aborted; r.loadCycleSeen = versus::loadCycleSeen; r.match = versus::match;
}
void Load(unsigned index) {
    machineIndex = index; peerReadiness.token = 100 + index;
    mpmap::visit.phase = boundaries[index].returning ? coop_mpmap::Phase::Returning : coop_mpmap::Phase::Arrived;
    peerTable = {};
    auto& peer = peerTable.peers[0];
    peer.used = true; peer.ip = 2 - index; peer.port = 1234; peer.machine = peer.expectedMachine = 1 - index; peer.token = 101 - index;
    peer.used = boundaries[index].remotePresent;
    peer.lastSeen = boundaries[index].remoteSilent ? simulatedNow - 11000u : simulatedNow;
    if (boundaries[index].wrongSlot) peer.expectedMachine = 7;
    const auto& r = runtimes[index];
    objective_net::host = r.host; objective_net::replica = r.replica; objective_net::outbox = r.outbox; objective_net::inbox = r.inbox;
    objective_net::epoch = r.epoch; std::copy(std::begin(r.identities), std::end(r.identities), objective_net::identities);
    objective_net::members = r.members; objective_net::map = r.map; objective_net::bootstrap = r.bootstrap;
    objective_net::failed = r.failed; objective_net::finalizePending = r.finalizePending;
    objective_net::failedAt = r.failedAt; objective_net::failedSentAt = r.failedSentAt; objective_net::pendingAt = r.pendingAt;
    objective_net::disconnectedAt = r.disconnectedAt; objective_net::connectionMissing = r.connectionMissing;
    objective_net::pendingRequest = r.pendingRequest; objective_net::nextRequest = r.nextRequest; objective_net::intents = r.intents;
    versus::aborted = r.aborted; versus::loadCycleSeen = r.loadCycleSeen; versus::match = r.match;
}
void Deliver(Datagram datagram) {
    Load(datagram.to);
    const auto source = peerTable.peers[0];
    if (!source.Addressable()) return;
    assert(source.machine == datagram.from);
    assert(objective_net::OnBytes(&datagram.packet, sizeof(datagram.packet), source, datagram.from == 0));
    Save(datagram.to);
}
void Run(unsigned duration) {
    const DWORD until = simulatedNow + duration;
    for (; simulatedNow < until; simulatedNow += 25) {
        for (unsigned index = 0; index < 2; ++index) { Load(index); objective_net::Tick(simulatedNow); Save(index); }
        for (unsigned budget = 0; budget < 64 && !packets.empty(); ++budget) {
            // Alternating dequeue direction creates reordering independently of loss.
            const bool reverse = lossy && budget % 2;
            auto packet = reverse ? packets.back() : packets.front();
            if (reverse) packets.pop_back(); else packets.pop_front();
            Deliver(packet);
        }
    }
}
void Setup(bool impair = false) {
    runtimes[0] = {}; runtimes[1] = {}; boundaries[0] = {}; boundaries[1] = {};
    simulatedNow = 1; packets.clear(); packetCount = ackCount = 0; lossy = impair;
    corruptApplied = false;
    lobby::versusMatchId = 0x1234567800000001ull; lobby::versusMembers = 3;
    Load(0);
}
void Request(unsigned machine, obj::Action action) {
    Load(machine);
    objective_net::Request(action, cat::kItems[1].guid, action == obj::Action::Consume ? cat::kLocks[1].guid : obj::Guid{});
    Save(machine);
}
void Bootstrap() {
    Run(4000);
    for (unsigned i = 0; i < 2; ++i) { Load(i); assert(objective_net::ReadyForRound() && objective_net::Idle() && !objective_net::failed); }
    boundaries[0].gameplay = boundaries[1].gameplay = true;
}
int main() {
    for (bool impair : {false, true}) {
        Setup(impair); Bootstrap();
        Request(1, obj::Action::Claim); Run(4000);
        const auto* item = runtimes[0].host.Ledger().Find({cat::kItems[1].guid, 1});
        assert(item && item->state == obj::State::Carried && wire::Machine(item->owner) == 1);
        Request(1, obj::Action::Consume); Run(4000);
        assert(boundaries[0].consumed == 1 && boundaries[1].consumed == 1 && boundaries[0].unlocks == 1);
        for (unsigned i = 0; i < 2; ++i) { Load(i); assert(objective_net::Idle() && !objective_net::failed); }
    }
    Setup(); Bootstrap();
    Load(1);
    wire::Packet wrong = *objective_net::replica.Find({cat::kItems[1].guid, 1});
    wrong.seq = 999; wrong.token = 100; wrong.machine = 0; ++wrong.match;
    const unsigned before = boundaries[1].projections;
    auto source = peerTable.peers[0];
    assert(objective_net::OnBytes(&wrong, sizeof(wrong), source, true));
    --wrong.match; ++wrong.token;
    assert(objective_net::OnBytes(&wrong, sizeof(wrong), source, true));
    assert(!objective_net::inbox.count && boundaries[1].projections == before);
    Save(1);

    Setup(); Bootstrap();
    boundaries[1].failProject = true;
    const unsigned failedBefore = boundaries[1].projections;
    Request(1, obj::Action::Claim); Run(12000);
    assert(runtimes[0].failed && runtimes[1].failed && boundaries[1].projections == failedBefore + 1);
    assert(!boundaries[0].unlocks);

    Setup(); Bootstrap();
    Request(1, obj::Action::Claim); Run(1000);
    Request(1, obj::Action::Drop); Run(1000);
    const auto* dropped = runtimes[0].host.Ledger().Find({cat::kItems[1].guid, 1});
    assert(dropped && dropped->state == obj::State::Dropped);
    Request(0, obj::Action::Claim); Run(1000);
    assert(wire::Machine(runtimes[0].host.Ledger().Find({cat::kItems[1].guid, 1})->owner) == 0);
    Load(0);
    versus::match.round = 2;
    objective_net::ObservedDrop(cat::kItems[1].guid, {});
    assert(!objective_net::failed && !versus::aborted);
    Save(0);
    boundaries[0].returning = true;
    Load(0);
    versus::match.stage = coop_versus::Stage::MatchOver;
    objective_net::ObservedDrop(cat::kItems[1].guid, {});
    assert(!objective_net::Active() && !objective_net::failed && !versus::aborted);

    Setup();
    boundaries[1].onMap = false;
    Run(15000);
    assert(!runtimes[0].failed && !runtimes[1].failed && !runtimes[0].host.Idle());
    boundaries[1].onMap = true;
    Bootstrap();

    Setup(); Bootstrap();
    Request(1, obj::Action::Claim); Run(1000);
    corruptApplied = true;
    Request(1, obj::Action::Consume); Run(12000);
    assert(boundaries[0].consumed == 1 && boundaries[1].consumed == 1 && !boundaries[0].unlocks);
    assert(runtimes[0].failed && runtimes[1].failed);

    Setup(); Bootstrap();
    Request(1, obj::Action::Claim); Run(1000);
    boundaries[0].remotePresent = false;
    Run(25);
    assert(runtimes[0].failed && boundaries[0].aborts == 1);

    Setup(); Bootstrap();
    boundaries[0].remoteConnected = false;
    Run(5000);
    assert(!runtimes[0].failed && runtimes[0].connectionMissing);
    boundaries[0].remoteConnected = true;
    Run(1000);
    assert(!runtimes[0].failed && !runtimes[0].connectionMissing);
    boundaries[0].remoteConnected = false;
    Run(10200);
    assert(runtimes[0].failed);

    Setup(); Bootstrap();
    Request(0, obj::Action::Claim); Run(1000);
    Request(0, obj::Action::Consume);
    Load(0); objective_net::Tick(simulatedNow);
    assert(objective_net::finalizePending && boundaries[0].consumed == 1);
    versus::match.stage = coop_versus::Stage::RoundOver; Save(0);
    Run(4000);
    assert(runtimes[0].failed && !boundaries[0].unlocks);

    Setup(); Bootstrap();
    boundaries[0].remoteSilent = true;
    Run(10200);
    assert(runtimes[0].failed);

    Setup(); Bootstrap();
    boundaries[0].wrongSlot = true;
    Run(25);
    assert(runtimes[0].failed);
    std::puts("Versus objective production runtime: bootstrap, claim/drop/consume, native acknowledgement barrier, loss/reorder, source/epoch rejection and fail-once projection passed");
}
