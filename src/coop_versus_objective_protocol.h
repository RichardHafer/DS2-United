// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_versus_objectives.h"
#include <cstring>

namespace coop_versus_objective_protocol {
namespace obj = coop_versus_objectives;
constexpr uint32_t kMagic = 0x4A424F56; // VOBJ
constexpr uint8_t kVersion = 1;
enum Kind : uint8_t { Request = 1, Snapshot = 2, Applied = 3, Ack = 4, Rejected = 5, Failed = 6 };

inline uint64_t Identity(uint32_t token, unsigned machine) {
    return token && machine < 8 ? (static_cast<uint64_t>(token) << 32) | (machine + 1u) : 0;
}
inline int Machine(uint64_t identity) {
    const uint32_t slot = static_cast<uint32_t>(identity);
    return (identity >> 32) && slot >= 1 && slot <= 8 ? static_cast<int>(slot - 1) : -1;
}

#pragma pack(push, 1)
struct Packet {
    uint32_t magic = kMagic;
    uint8_t version = kVersion, kind = 0, machine = 0, round = 0;
    uint32_t token = 0, seq = 0;
    uint64_t match = 0, request = 0, owner = 0, actor = 0;
    obj::Guid item{}, lock{};
    uint32_t generation = 0, lockGeneration = 0, revision = 0, type = 0;
    uint8_t state = 0, action = 0, status = 0, recipient = 0;
    obj::Position position{};
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 112, "objective packet size");

inline bool Parse(const void* data, int length, Packet& out) {
    if (!data || length != sizeof(Packet)) return false;
    std::memcpy(&out, data, sizeof(out));
    return out.magic == kMagic;
}
inline bool ValidSender(const Packet& p, uint32_t sourceToken, unsigned sourceMachine, bool sourceIsHost, bool hosting, uint8_t members) {
    if (p.magic != kMagic || p.version != kVersion || p.kind < Request || p.kind > Failed ||
        !p.match || p.round < 1 || p.round > 2 || !p.seq || !sourceToken || sourceMachine >= 8 ||
        p.token != sourceToken || p.machine != sourceMachine || !(members & (1u << sourceMachine))) return false;
    if (p.kind == Ack || p.kind == Failed) return hosting ? sourceMachine != 0 : sourceMachine == 0 && sourceIsHost;
    if (p.kind == Request || p.kind == Applied) return hosting && sourceMachine != 0;
    return !hosting && sourceIsHost && sourceMachine == 0;
}
inline bool ValidPayload(const Packet& p) {
    if (p.kind == Ack) return p.recipient < 8;
    if (p.kind == Failed) return p.status != 0;
    if (!p.item.Valid() || !p.generation || !p.revision || !p.position.Valid()) return false;
    if (p.kind == Request) {
        if (!p.request || p.actor || p.owner || p.type || p.state || p.status || p.recipient || p.action > static_cast<uint8_t>(obj::Action::Consume)) return false;
        return p.action == static_cast<uint8_t>(obj::Action::Consume) ? p.lock.Valid() && p.lockGeneration : !p.lock.Valid() && !p.lockGeneration;
    }
    if (p.kind == Applied || p.kind == Rejected) return (p.request || (p.kind == Applied && p.revision == 1)) && p.status <= static_cast<uint8_t>(obj::Result::Exhausted);
    if (p.kind != Snapshot || !p.type || p.status || p.recipient || p.state > static_cast<uint8_t>(obj::State::Consumed)) return false;
    if (p.owner && Machine(p.owner) < 0) return false;
    if (p.actor && Machine(p.actor) < 0) return false;
    if ((p.state == static_cast<uint8_t>(obj::State::Carried)) != (p.owner != 0)) return false;
    if (p.revision == 1) return !p.actor && !p.request && p.state == static_cast<uint8_t>(obj::State::Available) && !p.lock.Valid() && !p.lockGeneration;
    if (!p.actor || !p.request) return false;
    if (p.state == static_cast<uint8_t>(obj::State::Carried) && (p.action != static_cast<uint8_t>(obj::Action::Claim) || p.owner != p.actor)) return false;
    if (p.state == static_cast<uint8_t>(obj::State::Dropped) && p.action != static_cast<uint8_t>(obj::Action::Drop)) return false;
    if (p.state == static_cast<uint8_t>(obj::State::Consumed) && p.action != static_cast<uint8_t>(obj::Action::Consume)) return false;
    if (p.state == static_cast<uint8_t>(obj::State::Available)) return false;
    return p.state == static_cast<uint8_t>(obj::State::Consumed) ? p.lock.Valid() && p.lockGeneration : !p.lock.Valid() && !p.lockGeneration;
}
inline obj::Item Item(const Packet& p) {
    obj::Item item;
    item.key = {p.item, p.generation}; item.type = p.type; item.revision = p.revision;
    item.state = static_cast<obj::State>(p.state); item.owner = p.owner; item.position = p.position;
    return item;
}
inline bool SameProjection(Packet a, Packet b) {
    a.kind = b.kind = Snapshot;
    a.machine = b.machine = 0;
    a.token = b.token = a.seq = b.seq = 0;
    a.status = b.status = a.recipient = b.recipient = 0;
    return std::memcmp(&a, &b, sizeof(a)) == 0;
}
inline Packet StatePacket(obj::Epoch epoch, const obj::Item& item, const obj::Command& cause) {
    Packet p; p.kind = Snapshot; p.match = epoch.match; p.round = static_cast<uint8_t>(epoch.round);
    p.item = item.key.guid; p.generation = item.key.generation; p.revision = item.revision;
    p.type = item.type; p.state = static_cast<uint8_t>(item.state); p.owner = item.owner; p.position = item.position;
    p.actor = cause.player; p.request = cause.request; p.action = static_cast<uint8_t>(cause.action);
    p.lock = cause.lock.guid; p.lockGeneration = cause.lock.generation;
    return p;
}

enum class Projection { Applied, Duplicate, Invalid, Gap, Conflict, Full, NativeFailed };
// Every successful projection is recorded before its acknowledgement is sent.
template<size_t Capacity = 32> class Replica {
    obj::Epoch epoch_{};
    Packet states_[Capacity]{};
    bool failed_ = false;
public:
    void Begin(obj::Epoch epoch) { if (!(epoch == epoch_)) { *this = Replica{}; epoch_ = epoch; } }
    bool Failed() const { return failed_; }
    const Packet* Find(obj::Key key) const {
        for (const auto& p : states_) if (p.item == key.guid && p.generation == key.generation) return &p;
        return nullptr;
    }
    template<class Project> Projection Apply(const Packet& p, Project project) {
        if (failed_ || p.kind != Snapshot || !ValidPayload(p) || p.match != epoch_.match || p.round != epoch_.round) return Projection::Invalid;
        Packet* previous = nullptr;
        for (auto& s : states_) if (s.item == p.item && s.generation) { previous = &s; break; }
        if (previous) {
            if (p.generation < previous->generation || (p.generation == previous->generation && p.revision < previous->revision)) return Projection::Duplicate;
            if (p.generation == previous->generation && p.revision == previous->revision) {
                Packet a = p, b = *previous;
                a.seq = b.seq = 0; a.token = b.token = 0;
                return std::memcmp(&a, &b, sizeof(a)) == 0 ? Projection::Duplicate : Projection::Conflict;
            }
            if (p.generation != previous->generation) {
                if (previous->generation == UINT32_MAX || p.generation != previous->generation + 1 ||
                    previous->state != static_cast<uint8_t>(obj::State::Consumed) || p.revision != 1) return Projection::Gap;
            } else if (p.revision != previous->revision + 1) return Projection::Gap;
        } else {
            if (p.revision != 1) return Projection::Gap;
            for (auto& s : states_) if (!s.generation) { previous = &s; break; }
            if (!previous) return Projection::Full;
        }
        const obj::Item before = previous->generation ? Item(*previous) : obj::Item{};
        // A failed native mutation may already have side effects. Never retry it.
        if (!project(before, Item(p), obj::Key{p.lock, p.lockGeneration}, p.actor)) { failed_ = true; return Projection::NativeFailed; }
        *previous = p;
        return Projection::Applied;
    }
};
} // namespace coop_versus_objective_protocol
