// Dead Space 2 United by Richard Hafer.
#include "../src/coop_versus_lifecycle.h"
#include "../src/coop_versus_delivery.h"
#include <cassert>
#include <cstdio>

using namespace coop_versus_lifecycle;
namespace d = coop_versus_delivery;
enum Message { Load, Start, Prepare, Ready, Commit, Done, Confirm };
struct Wire { Message kind; uint64_t digest = 0; };
struct Node {
    d::Outbox<Wire> out;
    d::Inbox<Wire> in;
    Participants loaded{7, 0};
    Finish finish;
    Result result;
    bool local = false, started = false, failed = false;
    unsigned awards = 0;
};
struct Simulation {
    Node nodes[3];
    d::Epoch epoch{123456, 1};
    unsigned packets = 0, acknowledgements = 0;
    int isolateAt = -1;
    unsigned divergence = 0;
    Simulation() { for (auto& n : nodes) n.in.Begin(epoch); }
    void Capture(unsigned machine) {
        auto& r = nodes[machine].result;
        r.match = epoch.match; r.expected = 7; r.own = static_cast<uint8_t>(machine);
        r.winner[0] = 0; r.winner[1] = 1; r.scoringRules = 123;
        // Equivalent rosters may arrive in a different order.
        for (unsigned order = 0; order < 3; ++order) {
            const unsigned m = machine == 1 ? 2 - order : order;
            const int32_t first = static_cast<int32_t>(m * 100 + (machine == 2 && divergence == 1 && m == 0 ? 1 : 0));
            assert(r.Capture(m, m == 0 ? 0 : 1, first, 20));
        }
        if (machine == 2 && divergence == 2) r.winner[1] = 0;
        if (machine == 2 && divergence == 3) ++r.scoringRules;
        assert(r.Freeze(1000, machine == 2 && divergence == 4 ? 2001 : 2000));
    }
    void Send(unsigned from, Message message, uint32_t now) {
        Wire wire{message, message == Prepare || message == Ready ? nodes[from].result.Fingerprint() : 0};
        assert(nodes[from].out.Queue(epoch, wire, from ? 1 : 6, true, now) == d::Enqueue::Accepted);
    }
    void Receive(unsigned to, unsigned from, Wire message, uint32_t now) {
        auto& n = nodes[to];
        if (n.failed) return;
        switch (message.kind) {
        case Load: assert(to == 0 && n.loaded.Mark(from)); break;
        case Start:
            assert(to && n.local);
            assert(nodes[0].loaded.Complete());
            n.started = true;
            break;
        case Prepare:
            assert(to && n.started && n.finish.Begin(7, now, message.digest));
            Capture(to);
            if (n.result.Fingerprint() != message.digest) { n.failed = true; break; }
            assert(n.finish.Ready(to, n.result.Fingerprint()));
            Send(to, Ready, now);
            break;
        case Ready: assert(!to && n.finish.Ready(from, message.digest)); break;
        case Commit:
            assert(to && n.finish.phase == FinishPhase::Preparing);
            assert(nodes[0].finish.prepared.Complete());
            n.finish.prepared.ready = 7;
            assert(n.finish.Commit());
            ++n.awards;
            assert(n.finish.Done(to));
            Send(to, Done, now);
            break;
        case Done: assert(!to && n.finish.Done(from)); break;
        case Confirm:
            assert(to && n.awards == 1 && n.finish.HasCommitted());
            assert(nodes[0].finish.persisted.Complete());
            n.finish.persisted.ready = 7;
            assert(n.finish.Confirm());
            break;
        }
    }
    void Step(uint32_t now) {
        for (auto& n : nodes)
            if (n.finish.phase != FinishPhase::Idle && n.finish.phase != FinishPhase::Confirmed && now - n.finish.beganAt >= 30000) n.failed = true;
        // Different local load times exercise the frozen participant barrier.
        for (unsigned i = 0; i < 3; ++i) {
            auto& n = nodes[i];
            if (!n.local && now >= 200u * i) {
                n.local = true;
                assert(n.loaded.Mark(i));
                if (i) Send(i, Load, now);
            }
        }
        auto& h = nodes[0];
        if (!h.started && h.loaded.Complete()) { h.started = true; Send(0, Start, now); }
        if (h.started && !h.out.Count() && h.finish.phase == FinishPhase::Idle) {
            Capture(0);
            assert(h.finish.Begin(7, now, h.result.Fingerprint()));
            assert(h.finish.Ready(0, h.result.Fingerprint()));
            Send(0, Prepare, now);
        } else if (h.finish.phase == FinishPhase::Preparing && h.finish.prepared.Complete() && !h.out.Count()) {
            assert(h.finish.Commit());
            ++h.awards;
            assert(h.finish.Done(0));
            Send(0, Commit, now);
        } else if (h.finish.phase == FinishPhase::Committed && h.finish.persisted.Complete() && !h.out.Count()) {
            assert(h.finish.Confirm());
            Send(0, Confirm, now);
        }
        // Reverse sender order, deterministic event loss, and separate ACK loss.
        for (int from = 2; from >= 0; --from) {
            auto& n = nodes[from];
            d::Outbox<Wire>::Event expired;
            if (n.out.TakeExpired(now, expired)) n.failed = true;
            auto* next = n.out.FindDue(now);
            if (!next) continue;
            const auto event = *next;
            assert(n.out.MarkSent(event.id, now));
            for (unsigned to = 0; to < 3; ++to) {
                if (!(event.pending & (1u << to))) continue;
                if (isolateAt >= 0 && now >= static_cast<uint32_t>(isolateAt) && (from == 2 || to == 2)) continue;
                if (++packets % 3 == 0) continue;
                auto result = nodes[to].in.Push(epoch, event.id, from, event.payload);
                assert(result == d::Receive::Accepted || result == d::Receive::Duplicate);
                if (++acknowledgements % 4) n.out.Ack(epoch, event.id, to);
            }
        }
        for (unsigned to = 0; to < 3; ++to) {
            d::Inbox<Wire>::Event event;
            while (nodes[to].in.Pop(event)) Receive(to, event.sender, event.payload, now);
        }
    }
};

int main() {
    Fingerprint64 scalar, bytes;
    scalar.U32(0x04030201u);
    for (uint8_t b = 1; b <= 4; ++b) bytes.Byte(b);
    assert(scalar.Get() == bytes.Get());
    Result result;
    result.match = 42; result.expected = 3; result.own = 0;
    result.winner[0] = 0; result.winner[1] = 1;
    assert(result.Capture(0, 0, 10, 20));
    assert(!result.Capture(0, 0, 99, 99) && !result.Capture(2, 0, 1, 1));
    assert(!result.Freeze(1000, 2000)); // A missing or failed native read cannot become a zero score.
    assert(result.Capture(1, 1, 30, 40) && result.Freeze(1000, 2000));
    assert(result.earned == 4030 && result.Total(1) == 70);
    Result equivalent;
    equivalent.match = 42; equivalent.expected = 3; equivalent.own = 1;
    equivalent.winner[0] = 0; equivalent.winner[1] = 1;
    assert(equivalent.Capture(1, 1, 30, 40) && equivalent.Capture(0, 0, 10, 20) && equivalent.Freeze(1000, 2000));
    assert(equivalent.earned != result.earned && equivalent.Fingerprint() == result.Fingerprint());
    Result roundMismatch = equivalent;
    ++roundMismatch.scores[0][0];
    --roundMismatch.scores[0][1];
    assert(roundMismatch.Total(0) == result.Total(0) && roundMismatch.Fingerprint() != result.Fingerprint());
    Result teamMismatch = equivalent;
    teamMismatch.teams[0] ^= 1;
    assert(teamMismatch.Fingerprint() != result.Fingerprint());
    Result rosterMismatch = equivalent;
    rosterMismatch.expected = 1;
    assert(rosterMismatch.Fingerprint() != result.Fingerprint());
    assert(!result.Capture(0, 0, 0, 0) && !result.Freeze(0, 0) && result.earned == 4030);
    Result invalid;
    invalid.expected = 1;
    assert(invalid.Capture(0, 0, 0, 0) && !invalid.Freeze(1000, 2000));
    invalid.winner[0] = 0; invalid.winner[1] = 1;
    invalid.own = 1;
    assert(!invalid.Freeze(1000, 2000));
    invalid.own = 0;
    assert(invalid.Freeze(1000, 2000) && invalid.earned == 4000);
    Result saturated;
    saturated.expected = 1;
    saturated.winner[0] = 0; saturated.winner[1] = 1;
    assert(saturated.Capture(0, 0, INT32_MAX, INT32_MAX) && saturated.Freeze(INT32_MAX, INT32_MAX));
    assert(saturated.earned == UINT32_MAX);
    Result negative;
    negative.expected = 1;
    negative.winner[0] = 1; negative.winner[1] = 0;
    assert(negative.Capture(0, 0, INT32_MIN, INT32_MIN) && negative.Freeze(1000, 2000) && negative.earned == 0);
    Participants p{0x85, 0};
    assert(!p.Mark(1) && !p.Mark(8) && !p.Complete());
    assert(p.Mark(0) && p.Mark(2) && p.Mark(2) && p.Missing() == 0x80);
    assert(p.Mark(7) && p.Complete());
    Finish f;
    assert(!f.Commit() && !f.Done(0) && !f.Confirm() && !f.Begin(0, 0));
    assert(f.Begin(3, 0xFFFFFF00u) && !f.Begin(3, 0));
    assert(f.Ready(0) && !f.Commit() && f.Ready(1) && f.Commit());
    assert(!f.Ready(1) && f.Done(0) && !f.Confirm() && f.Done(1) && f.Confirm());
    Finish disagreement;
    assert(disagreement.Begin(3, 0, result.Fingerprint()));
    assert(disagreement.Ready(0, result.Fingerprint()));
    assert(!disagreement.Ready(1, teamMismatch.Fingerprint()) && !disagreement.Commit());
    Simulation finite;
    for (uint32_t now = 0; now < 15000; now += 25) finite.Step(now);
    for (const auto& n : finite.nodes) {
        assert(n.started && !n.failed && n.awards == 1);
        assert(n.finish.phase == FinishPhase::Confirmed && !n.out.Count());
    }
    for (unsigned mismatch = 1; mismatch <= 4; ++mismatch) {
        Simulation diverged;
        diverged.divergence = mismatch;
        for (uint32_t now = 0; now < 15000; now += 25) diverged.Step(now);
        assert(diverged.nodes[2].failed && !diverged.nodes[0].finish.HasCommitted());
        for (const auto& n : diverged.nodes) assert(n.awards == 0);
    }
    Simulation partition;
    partition.isolateAt = 0;
    for (uint32_t now = 0; now < 12000; now += 25) partition.Step(now);
    assert(!partition.nodes[0].started && !partition.nodes[0].finish.HasCommitted());
    assert(partition.nodes[2].failed);
    for (const auto& n : partition.nodes) assert(n.awards == 0);
    Simulation committedPartition;
    for (uint32_t now = 0; now < 40000; now += 25) {
        if (committedPartition.nodes[0].finish.HasCommitted()) committedPartition.isolateAt = 0;
        committedPartition.Step(now);
    }
    assert(committedPartition.nodes[0].finish.HasCommitted());
    assert(committedPartition.nodes[0].awards == 1 && committedPartition.nodes[0].failed);
    assert(committedPartition.nodes[0].finish.phase != FinishPhase::Confirmed);
    std::puts("Versus lifecycle: load barrier, result consensus, finite loss, and pre/post-commit partitions passed");
}
