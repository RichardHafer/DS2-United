// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cstddef>
#include <cstdint>

namespace coop_versus_delivery {
struct Epoch {
    uint64_t match = 0;
    uint8_t round = 0;
    bool Valid() const { return match && round >= 1 && round <= 2; }
    bool operator==(const Epoch& other) const { return match == other.match && round == other.round; }
};
inline bool Newer(uint32_t next, uint32_t previous) {
    const uint32_t delta = next - previous;
    return delta && delta < 0x80000000u;
}
struct Window {
    uint32_t top = 0;
    uint64_t bits = 0;
    bool Accept(uint32_t seq) {
        if (!seq) return false;
        if (!top || Newer(seq, top)) {
            const uint32_t shift = top ? seq - top : 64;
            bits = shift >= 64 ? 1 : (bits << shift) | 1;
            top = seq;
            return true;
        }
        const uint32_t back = top - seq;
        if (back >= 64 || (bits & (uint64_t{1} << back))) return false;
        bits |= uint64_t{1} << back;
        return true;
    }
};

enum class Enqueue { Accepted, Full, Invalid };
template<class Payload, size_t Capacity = 32, size_t ReservedCritical = 8>
struct Outbox {
    static_assert(Capacity > ReservedCritical, "critical reserve must leave ordinary slots");
    struct Event {
        Epoch epoch{};
        uint32_t id = 0, queuedAt = 0, sentAt = 0, attempts = 0;
        uint8_t pending = 0;
        bool critical = false;
        Payload payload{};
    };
    Event events[Capacity]{};
    uint32_t sequence = 0, retryMs = 150, lifetimeMs = 10000;
    size_t Count() const { size_t n = 0; for (const auto& e : events) n += e.id != 0; return n; }
    Enqueue Queue(Epoch epoch, const Payload& payload, uint8_t recipients, bool critical, uint32_t now) {
        if (!epoch.Valid() || !recipients || !retryMs || !lifetimeMs || lifetimeMs >= 0x80000000u) return Enqueue::Invalid;
        const size_t count = Count();
        if (count >= Capacity || (!critical && count >= Capacity - ReservedCritical)) return Enqueue::Full;
        uint32_t id = sequence;
        bool collision;
        do {
            if (!++id) ++id;
            collision = false;
            for (const auto& e : events) if (e.id == id) { collision = true; break; }
        } while (collision);
        sequence = id;
        for (auto& e : events) {
            if (e.id) continue;
            e = Event{epoch, id, now, 0, 0, recipients, critical, payload};
            return Enqueue::Accepted;
        }
        return Enqueue::Full;
    }
    bool Expired(const Event& e, uint32_t now) const { return e.id && now - e.queuedAt >= lifetimeMs; }
    // Critical transitions go first; the oldest due event wins within a lane.
    Event* FindDue(uint32_t now) {
        Event* best = nullptr;
        for (auto& e : events) {
            if (!e.id || Expired(e, now) || (e.attempts && now - e.sentAt < retryMs)) continue;
            if (!best || (e.critical && !best->critical) ||
                (e.critical == best->critical && now - e.queuedAt > now - best->queuedAt)) best = &e;
        }
        return best;
    }
    bool MarkSent(uint32_t id, uint32_t now) {
        if (!id) return false;
        for (auto& e : events) if (e.id == id) { e.sentAt = now; ++e.attempts; return true; }
        return false;
    }
    bool Ack(Epoch epoch, uint32_t id, unsigned sender) {
        if (!id || sender >= 8) return false;
        for (auto& e : events) {
            if (e.id != id || !(e.epoch == epoch) || !(e.pending & (1u << sender))) continue;
            e.pending = static_cast<uint8_t>(e.pending & ~(1u << sender));
            if (!e.pending) e = Event{};
            return true;
        }
        return false;
    }
    // The caller must handle failure before discarding an expired transition.
    bool TakeExpired(uint32_t now, Event& out) {
        for (auto& e : events) if (Expired(e, now)) { out = e; e = Event{}; return true; }
        return false;
    }
};

enum class Receive { Accepted, Duplicate, TooOld, Full, WrongEpoch, Invalid };
template<class Payload, size_t Capacity = 32>
struct Inbox {
    static_assert(Capacity > 0, "inbox must have room");
    struct Event { Epoch epoch{}; uint32_t id = 0; uint8_t sender = 0; Payload payload{}; };
    Epoch epoch{};
    Window seen[8]{};
    Event events[Capacity]{};
    size_t head = 0, count = 0;
    // Only the validated session controller may establish a new epoch.
    void Begin(Epoch next) { *this = Inbox{}; epoch = next; }
    Receive Push(Epoch incoming, uint32_t id, unsigned sender, const Payload& payload) {
        if (!incoming.Valid() || !id || sender >= 8) return Receive::Invalid;
        if (!(incoming == epoch)) return Receive::WrongEpoch;
        Window next = seen[sender];
        if (next.top && !Newer(id, next.top) && next.top - id >= 64) return Receive::TooOld;
        if (!next.Accept(id)) return Receive::Duplicate;
        if (count == Capacity) return Receive::Full;
        events[(head + count) % Capacity] = Event{incoming, id, static_cast<uint8_t>(sender), payload};
        ++count;
        seen[sender] = next;
        return Receive::Accepted;
    }
    bool Pop(Event& out) {
        if (!count) return false;
        out = events[head];
        events[head] = Event{};
        head = (head + 1) % Capacity;
        --count;
        return true;
    }
};
} // namespace coop_versus_delivery
