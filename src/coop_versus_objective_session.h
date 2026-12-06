// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_versus_objective_protocol.h"

namespace coop_versus_objective_session {
namespace wire = coop_versus_objective_protocol;
namespace obj = coop_versus_objectives;
enum class Submit { Committed, Rejected, Busy, Failed };
struct Transaction {
    wire::Packet snapshot{};
    uint8_t expected = 0, applied = 0;
    uint32_t began = 0;
    bool pending = false;
};

// One irreversible mutation at a time; missing projection confirmation never
// makes the item available to a second claimant.
template<size_t Capacity = 32> class Host {
    obj::Ledger<Capacity, Capacity> ledger_;
    Transaction transaction_;
    uint8_t members_ = 0;
    bool failed_ = false;
public:
    bool Begin(obj::Epoch epoch, uint8_t members) {
        if (!epoch.Valid() || !(members & 1u)) return false;
        if (ledger_.CurrentEpoch() == epoch) return members_ == members;
        *this = Host{}; members_ = members; return ledger_.Begin(epoch);
    }
    const obj::Ledger<Capacity, Capacity>& Ledger() const { return ledger_; }
    const Transaction& Current() const { return transaction_; }
    bool Idle() const { return !failed_ && !transaction_.pending; }
    bool Failed() const { return failed_; }
    void Fail() { failed_ = true; }
    obj::Result RegisterLock(obj::Key key, uint32_t type) { return failed_ ? obj::Result::Invalid : ledger_.RegisterLock(key, type); }
    template<class Project> Submit Spawn(obj::Key key, uint32_t type, obj::Position position, uint32_t now, Project project) {
        if (failed_) return Submit::Failed;
        if (transaction_.pending) return Submit::Busy;
        auto candidate = ledger_;
        const auto result = candidate.Spawn(key, type, position);
        if (result != obj::Result::Applied) return Submit::Rejected;
        const auto after = *candidate.Find(key);
        transaction_ = {wire::StatePacket(candidate.CurrentEpoch(), after, {}), members_, 0, now, true};
        ledger_ = candidate;
        if (!project(obj::Item{}, after, obj::Key{}, uint64_t{0})) { failed_ = true; return Submit::Failed; }
        Confirm(0, transaction_.snapshot, true);
        return Submit::Committed;
    }
    template<class Project> Submit Apply(obj::Command command, uint32_t now, Project project, obj::Result& reason) {
        if (failed_) return Submit::Failed;
        if (transaction_.pending) return Submit::Busy;
        const int machine = wire::Machine(command.player);
        if (machine < 0 || !(members_ & (1u << machine))) { reason = obj::Result::Invalid; return Submit::Rejected; }
        auto candidate = ledger_;
        reason = candidate.Apply(command);
        if (reason != obj::Result::Applied) return Submit::Rejected;
        const obj::Item before = *ledger_.Find(command.item), after = *candidate.Find(command.item);
        transaction_ = {wire::StatePacket(candidate.CurrentEpoch(), after, command), members_, 0, now, true};
        ledger_ = candidate;
        if (!project(before, after, command.lock, command.player)) { failed_ = true; return Submit::Failed; }
        Confirm(0, transaction_.snapshot, true);
        return Submit::Committed;
    }
    bool Confirm(unsigned machine, const wire::Packet& p, bool success) {
        const auto& expected = transaction_.snapshot;
        if (failed_ || !transaction_.pending || machine >= 8 || !(transaction_.expected & (1u << machine)) ||
            !wire::SameProjection(p, expected)) return false;
        if (!success) { failed_ = true; return true; }
        transaction_.applied |= static_cast<uint8_t>(1u << machine);
        if ((transaction_.applied & transaction_.expected) == transaction_.expected) transaction_.pending = false;
        return true;
    }
    bool Expire(uint32_t now, uint32_t lifetime = 10000) {
        if (transaction_.pending && now - transaction_.began >= lifetime) failed_ = true;
        return failed_;
    }
};
} // namespace coop_versus_objective_session
