// Dead Space 2 United by Richard Hafer.
#include "../src/coop_versus_delivery.h"
#include <cassert>
#include <cstdio>

using namespace coop_versus_delivery;
static constexpr Epoch kEpoch{123, 1};

static void CapacityAndPriority() {
    Outbox<int, 4, 1> out;
    assert(out.Queue(kEpoch, 10, 6, false, 1) == Enqueue::Accepted);
    assert(out.Queue(kEpoch, 20, 6, false, 2) == Enqueue::Accepted);
    assert(out.Queue(kEpoch, 30, 6, false, 3) == Enqueue::Accepted);
    assert(out.Queue(kEpoch, 40, 6, false, 4) == Enqueue::Full);
    assert(out.Queue(kEpoch, 99, 6, true, 4) == Enqueue::Accepted);
    assert(out.FindDue(4)->payload == 99);
    const uint32_t critical = out.FindDue(4)->id;
    assert(out.MarkSent(critical, 4));
    assert(out.FindDue(4)->payload == 10);
    assert(!out.Ack({124, 1}, critical, 1));
    assert(!out.Ack({123, 2}, critical, 1));
    assert(!out.Ack(kEpoch, critical, 0));
    assert(!out.Ack(kEpoch, critical, 8));
    assert(out.Ack(kEpoch, critical, 1) && out.Count() == 4);
    assert(!out.Ack(kEpoch, critical, 1));
    assert(out.Ack(kEpoch, critical, 2) && out.Count() == 3);
    assert(out.Queue(kEpoch, 40, 6, false, 4) == Enqueue::Full);
    assert(out.Queue(kEpoch, 100, 6, true, 4) == Enqueue::Accepted);
    assert(out.Queue(kEpoch, 101, 6, true, 4) == Enqueue::Full);
}

static void InboxPressure() {
    Inbox<int, 1> inbox;
    inbox.Begin(kEpoch);
    assert(inbox.Push(kEpoch, 1, 0, 10) == Receive::Accepted);
    assert(inbox.Push(kEpoch, 2, 0, 20) == Receive::Full);
    assert(inbox.Push(kEpoch, 1, 0, 10) == Receive::Duplicate);
    Inbox<int, 1>::Event item;
    assert(inbox.Pop(item) && item.payload == 10);
    assert(inbox.Push(kEpoch, 2, 0, 20) == Receive::Accepted);
    assert(inbox.Pop(item) && item.payload == 20);
    assert(inbox.Push({124, 1}, 3, 0, 30) == Receive::WrongEpoch);
    assert(inbox.Push({123, 2}, 3, 0, 30) == Receive::WrongEpoch);
    assert(inbox.Push(kEpoch, 3, 8, 30) == Receive::Invalid);
    assert(inbox.Push(kEpoch, 0, 0, 30) == Receive::Invalid);
    inbox.Begin({123, 2});
    assert(inbox.Push(kEpoch, 3, 0, 30) == Receive::WrongEpoch);
    assert(inbox.Push({123, 2}, 1, 0, 40) == Receive::Accepted);
}

static void WrapAndReorder() {
    Inbox<int> inbox;
    inbox.Begin(kEpoch);
    assert(inbox.Push(kEpoch, 0xFFFFFFFEu, 0, 1) == Receive::Accepted);
    assert(inbox.Push(kEpoch, 1, 0, 3) == Receive::Accepted);
    assert(inbox.Push(kEpoch, 0xFFFFFFFFu, 0, 2) == Receive::Accepted);
    assert(inbox.Push(kEpoch, 0xFFFFFFFFu, 0, 2) == Receive::Duplicate);
    assert(inbox.Push(kEpoch, 100, 0, 4) == Receive::Accepted);
    assert(inbox.Push(kEpoch, 2, 0, 5) == Receive::TooOld);
    Outbox<int> out;
    out.sequence = 0xFFFFFFFEu;
    assert(out.Queue(kEpoch, 1, 2, false, 0xFFFFFF00u) == Enqueue::Accepted);
    assert(out.Queue(kEpoch, 2, 2, false, 0xFFFFFF01u) == Enqueue::Accepted);
    assert(out.events[0].id == 0xFFFFFFFFu && out.events[1].id == 1);
    assert(out.MarkSent(0xFFFFFFFFu, 0xFFFFFFF0u));
    assert(out.Ack(kEpoch, 1, 1));
    assert(!out.FindDue(0x10u));
    assert(out.FindDue(0x100u)->id == 0xFFFFFFFFu);
    Outbox<int>::Event expired;
    assert(out.TakeExpired(0x3000u, expired));
    assert(expired.pending == 2 && expired.payload == 1 && out.Count() == 0);
}

static void LossAndMissingPeer() {
    Outbox<int> out;
    Inbox<int> a, b;
    a.Begin(kEpoch); b.Begin(kEpoch);
    assert(out.Queue(kEpoch, 42, 6, true, 0) == Enqueue::Accepted);
    const uint32_t id = out.events[0].id;
    unsigned appliedA = 0, appliedB = 0;
    for (uint32_t now = 0; now < 1500; now += 50) {
        auto* e = out.FindDue(now);
        if (!e) continue;
        const auto copy = *e;
        assert(out.MarkSent(id, now));
        if (now == 0) continue; // both copies lost
        const Receive ra = a.Push(copy.epoch, copy.id, 0, copy.payload);
        if (now > 150 && (ra == Receive::Accepted || ra == Receive::Duplicate)) out.Ack(kEpoch, id, 1);
        Inbox<int>::Event item;
        while (a.Pop(item)) ++appliedA;
        if (now < 450) continue; // second peer and first ACK lost
        const Receive rb = b.Push(copy.epoch, copy.id, 0, copy.payload);
        if (rb == Receive::Accepted || rb == Receive::Duplicate) out.Ack(kEpoch, id, 2);
        while (b.Pop(item)) ++appliedB;
    }
    assert(appliedA == 1 && appliedB == 1 && out.Count() == 0);
    assert(out.Queue(kEpoch, 99, 6, true, 2000) == Enqueue::Accepted);
    assert(out.Ack(kEpoch, out.events[0].id, 1));
    Outbox<int>::Event expired;
    assert(!out.TakeExpired(11999, expired));
    assert(out.TakeExpired(12000, expired) && expired.pending == 4);
    assert(expired.critical && expired.payload == 99);
    assert(out.Queue({}, 0, 2, false, 0) == Enqueue::Invalid);
    assert(out.Queue(kEpoch, 0, 0, false, 0) == Enqueue::Invalid);
}

int main() {
    CapacityAndPriority(); InboxPressure(); WrapAndReorder(); LossAndMissingPeer();
    std::puts("Versus delivery: loss, ACK loss, reorder, overflow, epochs, expiry and wrap passed");
}
