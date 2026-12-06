// Dead Space 2 United by Richard Hafer.
// The game thread serializes mutations; transport ACKs never confirm native application.
namespace objective_net {
namespace obj = coop_versus_objectives;
namespace wire = coop_versus_objective_protocol;
namespace delivery = coop_versus_delivery;
namespace cat = coop_versus_catalog;
namespace flow = coop_versus_objective_session;
flow::Host<> host;
wire::Replica<> replica;
delivery::Outbox<wire::Packet, 32, 8> outbox;
delivery::Inbox<wire::Packet, 64> inbox;
obj::Epoch epoch;
uint64_t identities[8]{};
uint8_t members = 0;
unsigned map = 7, bootstrap = 0;
bool failed = false, finalizePending = false;
DWORD failedAt = 0, failedSentAt = 0, pendingAt = 0;
DWORD disconnectedAt = 0;
bool connectionMissing = false;
uint64_t pendingRequest = 0, nextRequest = 0;
std::deque<wire::Packet> intents;
unsigned rejected = 0, applied = 0, duplicates = 0, nativeFailures = 0, lines = 0;

bool Active() {
    return network && machineIndex < 8 && mpnative::enabled && mpnative::InVersus() && mpmap::InVisit() &&
        mpmap::visit.phase != coop_mpmap::Phase::Returning && lobby::versusMatchId && !versus::aborted;
}
bool Current() { return epoch.match == lobby::versusMatchId && epoch.round == versus::match.round && epoch.Valid(); }
uint8_t Recipients() { return IsHost() ? static_cast<uint8_t>(members & ~1u) : 1u; }
void Send(wire::Packet packet, uint8_t recipients) {
    if (dataSock == INVALID_SOCKET) return;
    packet.magic = wire::kMagic; packet.version = wire::kVersion;
    packet.token = peerReadiness.token; packet.machine = static_cast<uint8_t>(machineIndex);
    for (const auto& peer : peerTable.peers) {
        if (!peer.Addressable() || peer.machine >= 8 || !(recipients & (1u << peer.machine))) continue;
        sockaddr_in to{}; to.sin_family = AF_INET; to.sin_addr.s_addr = peer.ip; to.sin_port = peer.port;
        relay_io::Send(2, dataSock, reinterpret_cast<const char*>(&packet), sizeof(packet), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
    }
}
void Fail(const char* reason) {
    if (failed) return;
    failed = true; failedAt = GetTickCount(); failedSentAt = 0;
    host.Fail();
    gate::Event("versus objective ABORT: match=%016llX round=%u reason=%s", epoch.match, epoch.round, reason);
    versus::AbortMatch(GetTickCount(), reason);
}
bool Queue(wire::Packet packet, uint8_t recipients) {
    if (!recipients) return true;
    packet.match = epoch.match; packet.round = static_cast<uint8_t>(epoch.round);
    if (outbox.Queue({epoch.match, static_cast<uint8_t>(epoch.round)}, packet, recipients, packet.kind != wire::Request, GetTickCount()) != delivery::Enqueue::Accepted) {
        Fail("objective delivery queue exhausted"); return false;
    }
    return true;
}
void Flush(DWORD now) {
    if (!epoch.Valid()) return;
    if (failed) {
        if (now - failedAt < 3000 && (!failedSentAt || now - failedSentAt >= 300)) {
            wire::Packet p; p.kind = wire::Failed; p.match = epoch.match; p.round = static_cast<uint8_t>(epoch.round); p.seq = 1; p.status = 1;
            Send(p, Recipients()); failedSentAt = now;
        }
        return;
    }
    outbox.lifetimeMs = versus::GameplayReady() ? 10000 : 30000;
    decltype(outbox)::Event expired;
    if (outbox.TakeExpired(now, expired)) { Fail("objective delivery expired"); return; }
    for (unsigned budget = 0; budget < 8; ++budget) {
        auto* event = outbox.FindDue(now); if (!event) break;
        auto p = event->payload; p.seq = event->id;
        Send(p, event->pending); outbox.MarkSent(event->id, now);
    }
}
bool OnBytes(const void* data, int bytes, const coop_peers::Peer& source, bool fromHost) {
    wire::Packet p;
    if (!wire::Parse(data, bytes, p)) return false;
    if (!wire::ValidSender(p, source.token, source.machine, fromHost, IsHost(), members) || !wire::ValidPayload(p) ||
        !Current() || p.match != epoch.match || p.round != epoch.round || identities[source.machine] != wire::Identity(source.token, source.machine)) { ++rejected; return true; }
    if (p.kind == wire::Failed) { Fail("a participant could not project an objective state"); return true; }
    if (failed) return true;
    if (p.kind == wire::Ack) {
        if (p.recipient == machineIndex) outbox.Ack({p.match, p.round}, p.seq, p.machine);
        return true;
    }
    const auto result = inbox.Push({p.match, p.round}, p.seq, p.machine, p);
    if (result == delivery::Receive::Accepted || result == delivery::Receive::Duplicate) {
        wire::Packet ack; ack.kind = wire::Ack; ack.match = p.match; ack.round = p.round; ack.seq = p.seq; ack.recipient = p.machine;
        Send(ack, static_cast<uint8_t>(1u << p.machine));
    }
    if (result == delivery::Receive::TooOld) Fail("objective event exceeded duplicate history");
    if (result == delivery::Receive::Duplicate) ++duplicates;
    return true;
}
const obj::Item* HostItem(obj::Guid guid) {
    for (size_t i = 0; i < host.Ledger().Capacity(); ++i) {
        const auto& item = host.Ledger().Items()[i];
        if (item.key.Valid() && item.key.guid == guid) return &item;
    }
    return nullptr;
}
bool ReadyForRound() {
    if (!network || !mpnative::InVersus()) return true;
    if (!Current() || failed || !objective_native::Installed() || map >= 7) return false;
    if (IsHost()) return bootstrap == std::size(cat::kItems) && host.Idle() && !finalizePending && !outbox.Count();
    for (const auto& row : cat::kItems)
        if ((row.maps & (1u << map)) && !replica.Find({row.guid, 1})) return false;
    return true;
}
bool Idle() {
    if (!network || !mpnative::InVersus()) return true;
    return Current() && !failed && (!IsHost() || host.Idle()) && !finalizePending && !pendingRequest && intents.empty() && !inbox.count && !outbox.Count();
}
void Request(obj::Action action, obj::Guid item, obj::Guid lock) {
    if (!Active() || !Current() || failed || !versus::GameplayReady() || versus::match.stage != coop_versus::Stage::Playing || pendingRequest) return;
    wire::Packet p;
    if (IsHost()) {
        const auto* known = HostItem(item); if (!known) return;
        p.generation = known->key.generation; p.revision = known->revision;
    } else {
        const auto* known = replica.Find({item, 1}); if (!known) return;
        p.generation = known->generation; p.revision = known->revision;
    }
    p.kind = wire::Request; p.item = item; p.lock = lock; p.lockGeneration = lock.Valid() ? 1u : 0u;
    p.action = static_cast<uint8_t>(action); p.machine = static_cast<uint8_t>(machineIndex); p.token = peerReadiness.token;
    if (!++nextRequest) ++nextRequest;
    p.request = pendingRequest = nextRequest; pendingAt = GetTickCount();
    if (IsHost()) {
        if (intents.size() == 32) { Fail("objective request queue exhausted"); return; }
        intents.push_back(p);
    } else Queue(p, 1);
}
void ObservedDrop(obj::Guid item, obj::Position) {
    // Round teardown releases native inventory without starting a new transaction.
    if (!Active() || !Current() || !versus::GameplayReady() || versus::match.stage != coop_versus::Stage::Playing) return;
    // The host chooses the drop position from its own actor evidence.
    if (pendingRequest) { Fail("native objective drop overlapped an unfinished action"); return; }
    Request(obj::Action::Drop, item, {});
    if (!pendingRequest && Active()) Fail("native objective drop could not be submitted");
}
bool Project(const obj::Item& before, const obj::Item& after, obj::Key key, uint64_t actor) {
    const char* reason = "ok";
    const bool ok = objective_native::Project(before, after, key, actor, IsHost(), reason);
    if (!ok) { ++nativeFailures; gate::Event("versus objective native projection failed: %s", reason); }
    return ok;
}
void ProcessIntent(const wire::Packet& p, DWORD now) {
    obj::Command command;
    command.epoch = epoch; command.item = {p.item, p.generation}; command.lock = {p.lock, p.lockGeneration};
    command.revision = p.revision; command.action = static_cast<obj::Action>(p.action);
    command.player = identities[p.machine]; command.request = p.request;
    const char* reason = "match round closed";
    obj::Result verdict = obj::Result::Invalid;
    flow::Submit result = flow::Submit::Rejected;
    if (versus::match.stage == coop_versus::Stage::Playing && objective_native::ValidateIntent(p.machine, command, reason))
        result = host.Apply(command, now, Project, verdict);
    if (result == flow::Submit::Failed) { Fail("host objective projection failed after reservation"); return; }
    if (result == flow::Submit::Committed) {
        const auto snapshot = host.Current().snapshot;
        finalizePending = snapshot.state == static_cast<uint8_t>(obj::State::Consumed);
        Queue(snapshot, static_cast<uint8_t>(members & ~1u));
        if (p.machine == machineIndex && p.request == pendingRequest) pendingRequest = 0;
        ++applied;
        gate::Event("versus objective committed: actor=%u request=%llu guid=%08X-%08X-%08X-%08X generation=%u revision=%u state=%u",
            p.machine, p.request, p.item.words[0], p.item.words[1], p.item.words[2], p.item.words[3], snapshot.generation, snapshot.revision, snapshot.state);
    } else {
        if (p.action == static_cast<uint8_t>(obj::Action::Drop) && versus::match.stage == coop_versus::Stage::Playing) { Fail("native objective drop was rejected by the host"); return; }
        ++rejected;
        if (p.machine == machineIndex) { pendingRequest = 0; notice::Enqueue("OBJECTIVE ACTION REFUSED"); }
        else { auto response = p; response.kind = wire::Rejected; response.status = static_cast<uint8_t>(verdict); Queue(response, static_cast<uint8_t>(1u << p.machine)); }
        if (lines++ < 100) gate::Event("versus objective refused: actor=%u request=%llu action=%u ledger=%u native=%s", p.machine, p.request, p.action, static_cast<unsigned>(verdict), reason);
    }
}
void ConsumeInbox() {
    decltype(inbox)::Event event;
    for (unsigned budget = 0; budget < 32 && inbox.Pop(event); ++budget) {
        const auto& p = event.payload;
        if (p.kind == wire::Request && IsHost()) {
            if (intents.size() == 32) { Fail("objective accepted request backlog exhausted"); return; }
            intents.push_back(p);
        } else if (p.kind == wire::Applied && IsHost()) {
            host.Confirm(p.machine, p, p.status == 0);
            if (host.Failed()) { Fail("participant objective projection failed"); return; }
        } else if (p.kind == wire::Snapshot && !IsHost()) {
            const auto result = replica.Apply(p, Project);
            if (result != wire::Projection::Applied && result != wire::Projection::Duplicate) { Fail("objective snapshot has a gap, conflict or native failure"); return; }
            auto response = p; response.kind = wire::Applied; response.status = 0;
            Queue(response, 1);
            if (p.actor == identities[machineIndex] && p.request == pendingRequest) pendingRequest = 0;
        } else if (p.kind == wire::Rejected && !IsHost() && p.request == pendingRequest) {
            pendingRequest = 0; notice::Enqueue("OBJECTIVE ACTION REFUSED"); ++rejected;
        }
    }
}
bool BeginRound() {
    uint64_t next[8]{};
    const uint8_t expected = lobby::versusMembers;
    if (!(expected & (1u << machineIndex)) || !(expected & 1u)) return false;
    next[machineIndex] = wire::Identity(peerReadiness.token, machineIndex);
    for (const auto& peer : peerTable.peers)
        if (peer.Addressable() && peer.machine < 8 && peer.expectedMachine == peer.machine && peer.token)
            next[peer.machine] = wire::Identity(peer.token, peer.machine);
    for (unsigned m = 0; m < 8; ++m) if ((expected & (1u << m)) && !next[m]) return false;
    if (!objective_native::Installed() || mpmap::mapIndex < 0 || !objective_native::CatalogReady(static_cast<unsigned>(mpmap::mapIndex))) return false;
    epoch = {lobby::versusMatchId, versus::match.round}; members = expected; map = static_cast<unsigned>(mpmap::mapIndex);
    std::copy(std::begin(next), std::end(next), std::begin(identities));
    host = {}; host.Begin(epoch, members); replica = {}; replica.Begin(epoch);
    outbox = {}; inbox.Begin({epoch.match, static_cast<uint8_t>(epoch.round)});
    intents.clear(); pendingRequest = 0; bootstrap = 0; failed = finalizePending = false;
    connectionMissing = false; disconnectedAt = 0;
    objective_native::Reset(); objective_native::SetMap(map);
    if (IsHost()) for (const auto& row : cat::kLocks) if (row.maps & (1u << map)) {
        if (host.RegisterLock({row.guid, 1}, row.type) != obj::Result::Applied) { Fail("objective lock catalog registration failed"); return false; }
    }
    gate::Event("versus objective epoch: match=%016llX round=%u map=%u members=%02X", epoch.match, epoch.round, map, members);
    return true;
}
void Tick(DWORD now) {
    if (failed) { Flush(now); if (Current()) return; }
    if (!Active() || !versus::OnMap()) return;
    if (!Current()) {
        if (!versus::loadCycleSeen || versus::Restarting() || LevelChangePending() || mpmap::LmState(nullptr) != coop_mpmap::kRunning || !BeginRound()) return;
    }
    uint8_t present = static_cast<uint8_t>(1u << machineIndex);
    uint8_t connectedMask = present;
    for (const auto& peer : peerTable.peers) {
        if (!peer.Addressable() || peer.machine >= 8 || !(members & (1u << peer.machine))) continue;
        if (peer.expectedMachine != peer.machine || identities[peer.machine] != wire::Identity(peer.token, peer.machine)) {
            Fail("objective participant identity changed during match"); return;
        }
        present |= static_cast<uint8_t>(1u << peer.machine);
        if (now - peer.lastSeen < 10000 && ntohs(peer.port) > kDataPortOffset &&
            reghost::ConnectionTo(peer.ip, ntohs(peer.port) - kDataPortOffset)) connectedMask |= static_cast<uint8_t>(1u << peer.machine);
    }
    if (versus::GameplayReady() && !versus::Restarting() && !LevelChangePending()) {
        if ((present & members) != members) { Fail("a frozen objective participant left the match"); return; }
        if ((connectedMask & members) != members) {
            if (!connectionMissing) { connectionMissing = true; disconnectedAt = now; }
            else if (now - disconnectedAt >= 10000) { Fail("a frozen objective participant lost its connection"); return; }
        } else connectionMissing = false;
    } else connectionMissing = false;
    ConsumeInbox();
    if (failed) { Flush(now); return; }
    if (pendingRequest && now - pendingAt >= 10000) { Fail("objective request outcome timed out"); return; }
    if (IsHost()) {
        if (host.Expire(now, versus::GameplayReady() ? 10000 : 30000)) { Fail("objective native acknowledgements timed out"); return; }
        if (host.Idle() && finalizePending) {
            if (versus::match.stage != coop_versus::Stage::Playing) { Fail("round ended before objective unlock completed"); return; }
            finalizePending = false;
            const auto& p = host.Current().snapshot; const char* reason = "ok";
            if (!objective_native::FinalizeConsume(wire::Item(p), {p.lock, p.lockGeneration}, p.actor, reason)) { Fail(reason); return; }
            gate::Event("versus objective native unlock finalized: request=%llu revision=%u", p.request, p.revision);
        }
        if (host.Idle() && !outbox.Count()) {
            while (bootstrap < std::size(cat::kItems) && !(cat::kItems[bootstrap].maps & (1u << map))) ++bootstrap;
            if (bootstrap < std::size(cat::kItems)) {
                const auto& row = cat::kItems[bootstrap];
                if (host.Spawn({row.guid, 1}, row.type, {}, now, Project) != flow::Submit::Committed) { Fail("objective item catalog registration failed"); return; }
                ++bootstrap; Queue(host.Current().snapshot, static_cast<uint8_t>(members & ~1u));
            } else if (!intents.empty()) {
                const auto intent = intents.front(); intents.pop_front(); ProcessIntent(intent, now);
            }
        }
    }
    Flush(now);
}
void WriteDiagnostics(FILE* log) {
    if (!mpnative::enabled) return;
    std::fprintf(log, "versus objectives match=%016llX round=%u ready=%d idle=%d failed=%d applied=%u rejected=%u duplicate=%u native_failures=%u outbox=%u inbox=%u intents=%u\n",
        epoch.match, epoch.round, ReadyForRound() ? 1 : 0, Idle() ? 1 : 0, failed ? 1 : 0, applied, rejected, duplicates, nativeFailures,
        static_cast<unsigned>(outbox.Count()), static_cast<unsigned>(inbox.count), static_cast<unsigned>(intents.size()));
}
} // namespace objective_net
