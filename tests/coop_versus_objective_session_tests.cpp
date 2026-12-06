// Dead Space 2 United by Richard Hafer.
#include "../src/coop_versus_objective_session.h"
#include <cassert>
#include <cstdio>

namespace obj = coop_versus_objectives;
namespace wire = coop_versus_objective_protocol;
namespace session = coop_versus_objective_session;
int main() {
    const obj::Epoch epoch{0x1234567800000001ull, 1};
    const obj::Key item{{{1,2,3,4}},1}, lock{{{5,6,7,8}},1};
    session::Host<> host;
    wire::Replica<> client, second;
    assert(host.Begin(epoch, 7)); client.Begin(epoch); second.Begin(epoch);
    assert(host.RegisterLock(lock, 1) == obj::Result::Applied);
    unsigned hostCalls = 0, clientCalls = 0;
    const auto hostProject = [&](const obj::Item&, const obj::Item&, obj::Key, uint64_t) { ++hostCalls; return true; };
    const auto clientProject = [&](const obj::Item&, const obj::Item&, obj::Key, uint64_t) { ++clientCalls; return true; };
    assert(host.Spawn(item, 1, {1,2,3}, 1, hostProject) == session::Submit::Committed);
    auto packet = host.Current().snapshot;
    assert(wire::ValidPayload(packet));
    assert(client.Apply(packet, clientProject) == wire::Projection::Applied);
    assert(client.Apply(packet, clientProject) == wire::Projection::Duplicate && clientCalls == 1);
    assert(host.Confirm(1, packet, true));
    assert(!host.Idle());
    assert(second.Apply(packet, clientProject) == wire::Projection::Applied);
    assert(host.Confirm(2, packet, true) && host.Idle());
    obj::Command claim; claim.epoch = epoch; claim.item = item; claim.revision = 1;
    claim.player = wire::Identity(42,1); claim.request = 10;
    obj::Result reason{};
    assert(host.Apply(claim, 2, hostProject, reason) == session::Submit::Committed);
    auto competitor = claim; competitor.player = wire::Identity(43,2); competitor.request = 11;
    assert(host.Apply(competitor, 3, hostProject, reason) == session::Submit::Busy);
    packet = host.Current().snapshot;
    assert(wire::ValidPayload(packet));
    assert(client.Apply(packet, clientProject) == wire::Projection::Applied);
    assert(client.Apply(packet, clientProject) == wire::Projection::Duplicate);
    assert(host.Confirm(1, packet, true));
    assert(!host.Confirm(7, packet, true));
    auto stale = packet; stale.revision = 1;
    assert(!host.Confirm(2, stale, true));
    auto altered = packet; altered.owner = wire::Identity(43,2);
    assert(!host.Confirm(2, altered, true));
    altered = packet; altered.position.z += 1;
    assert(!host.Confirm(2, altered, true));
    altered = packet; altered.lock = lock.guid;
    assert(!host.Confirm(2, altered, true));
    altered = packet; altered.type += 1;
    assert(!host.Confirm(2, altered, true));
    altered = packet; altered.state = static_cast<uint8_t>(obj::State::Dropped);
    assert(!host.Confirm(2, altered, true));
    altered = packet; altered.action = static_cast<uint8_t>(obj::Action::Consume);
    assert(!host.Confirm(2, altered, true) && !host.Idle());
    assert(host.Confirm(2, packet, true));
    assert(host.Apply(competitor, 4, hostProject, reason) == session::Submit::Rejected && reason == obj::Result::StaleRevision);
    assert(host.Ledger().Find(item)->owner == claim.player);
    auto consume = claim; consume.action = obj::Action::Consume; consume.revision = 2; consume.request = 12; consume.lock = lock;
    assert(host.Apply(consume, 5, hostProject, reason) == session::Submit::Committed);
    packet = host.Current().snapshot;
    assert(wire::ValidPayload(packet));
    assert(second.Apply(packet, clientProject) == wire::Projection::Gap); // Missing claim is never hidden.
    assert(client.Apply(packet, clientProject) == wire::Projection::Applied);
    const unsigned calls = clientCalls;
    assert(client.Apply(packet, clientProject) == wire::Projection::Duplicate && clientCalls == calls);
    auto conflict = packet; conflict.position.x += 1;
    assert(client.Apply(conflict, clientProject) == wire::Projection::Conflict);
    assert(host.Confirm(1, packet, true));
    assert(host.Expire(10005));
    assert(host.Apply(competitor, 10006, hostProject, reason) == session::Submit::Failed);
    assert(host.Ledger().Find(item)->state == obj::State::Consumed);

    // A native call can fail after side effects. It is not retried or rolled back.
    session::Host<> broken;
    assert(broken.Begin(epoch, 3));
    unsigned attempts = 0;
    const auto fail = [&](const obj::Item&, const obj::Item&, obj::Key, uint64_t) { ++attempts; return false; };
    assert(broken.Spawn(item, 1, {}, 1, fail) == session::Submit::Failed);
    assert(broken.Spawn(item, 1, {}, 2, fail) == session::Submit::Failed && attempts == 1);
    wire::Replica<> bad; bad.Begin(epoch);
    auto initial = broken.Current().snapshot;
    assert(bad.Apply(initial, fail) == wire::Projection::NativeFailed);
    assert(bad.Apply(initial, fail) == wire::Projection::Invalid && attempts == 2);

    wire::Packet request;
    request.kind = wire::Request; request.match = epoch.match; request.round = 1;
    request.token = 42; request.machine = 1; request.seq = 1; request.request = 1;
    request.item = item.guid; request.generation = request.revision = 1;
    assert(wire::ValidPayload(request));
    assert(wire::ValidSender(request, 42, 1, false, true, 7));
    assert(!wire::ValidSender(request, 41, 1, false, true, 7));
    assert(!wire::ValidSender(request, 42, 2, false, true, 7));
    request.owner = claim.player;
    assert(!wire::ValidPayload(request));
    request.owner = 0; request.position.x = std::numeric_limits<float>::quiet_NaN();
    assert(!wire::ValidPayload(request));
    assert(!wire::Parse(nullptr, sizeof(request), packet));
    assert(wire::Machine(wire::Identity(42,7)) == 7);
    assert(!wire::Identity(42,8) && !wire::Identity(0,1));
    std::puts("objective session: ownership, native failure, loss, gaps, replay and source checks passed");
}
