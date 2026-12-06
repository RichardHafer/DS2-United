// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace coop_versus_objectives {
struct Guid {
    uint32_t words[4]{};
    bool Valid() const { return words[0] || words[1] || words[2] || words[3]; }
    bool operator==(const Guid& other) const {
        for (unsigned i = 0; i < 4; ++i) if (words[i] != other.words[i]) return false;
        return true;
    }
};
struct Key {
    Guid guid{};
    uint32_t generation = 0;
    bool Valid() const { return guid.Valid() && generation; }
    bool operator==(const Key& other) const { return guid == other.guid && generation == other.generation; }
};
struct Epoch {
    uint64_t match = 0;
    uint32_t round = 0;
    bool Valid() const { return match && round >= 1 && round <= 2; }
    bool operator==(const Epoch& other) const { return match == other.match && round == other.round; }
};
struct Position {
    float x = 0, y = 0, z = 0;
    bool Valid() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
    bool operator==(const Position& other) const { return x == other.x && y == other.y && z == other.z; }
};
enum class State { Available, Carried, Dropped, Consumed };
enum class Action { Claim, Drop, Consume };
enum class Result { Applied, Duplicate, Invalid, WrongEpoch, Missing, StaleGeneration, StaleRevision,
                    Busy, NotOwner, WrongType, LockUsed, Full, Exhausted };
struct Command {
    Epoch epoch{};
    Key item{}, lock{};
    uint64_t player = 0, request = 0;
    uint32_t revision = 0;
    Action action = Action::Claim;
    Position position{};
    bool operator==(const Command& other) const {
        return epoch == other.epoch && item == other.item && lock == other.lock && player == other.player &&
            request == other.request && revision == other.revision && action == other.action && position == other.position;
    }
};
struct Item {
    Key key{};
    uint32_t type = 0, revision = 0;
    State state = State::Available;
    uint64_t owner = 0;
    Position position{};
    Command last{};
};
struct Lock {
    Key key{}, consumedItem{};
    uint32_t type = 0;
};
struct DropResult { Result result = Result::Applied; size_t dropped = 0, exhausted = 0; };

// Host game thread only. The runtime validates admission, team, life and range.
// Player IDs identify an admission incarnation, never a reusable machine slot.
template<size_t ItemCapacity = 32, size_t LockCapacity = 32> class Ledger {
    static_assert(ItemCapacity && LockCapacity, "objective ledger needs storage");
    Epoch epoch_{};
    Item items_[ItemCapacity]{};
    Lock locks_[LockCapacity]{};
    Item* ItemByGuid(const Guid& guid) {
        for (auto& item : items_) if (item.key.Valid() && item.key.guid == guid) return &item;
        return nullptr;
    }
    Lock* LockByGuid(const Guid& guid) {
        for (auto& lock : locks_) if (lock.key.Valid() && lock.key.guid == guid) return &lock;
        return nullptr;
    }
public:
    bool Begin(Epoch epoch) {
        if (!epoch.Valid()) return false;
        if (epoch == epoch_) return true;
        *this = Ledger{};
        epoch_ = epoch;
        return true;
    }
    Epoch CurrentEpoch() const { return epoch_; }
    const Item* Find(Key key) const {
        for (const auto& item : items_) if (item.key.Valid() && item.key == key) return &item;
        return nullptr;
    }
    const Lock* FindLock(Key key) const {
        for (const auto& lock : locks_) if (lock.key.Valid() && lock.key == key) return &lock;
        return nullptr;
    }
    const Item* Items() const { return items_; }
    size_t Capacity() const { return ItemCapacity; }
    Result Spawn(Key key, uint32_t type, Position position) {
        if (!epoch_.Valid() || !key.Valid() || !type || !position.Valid()) return Result::Invalid;
        Item* slot = ItemByGuid(key.guid);
        if (slot) {
            if (key.generation < slot->key.generation) return Result::StaleGeneration;
            if (key.generation == slot->key.generation) return type == slot->type ? Result::Duplicate : Result::WrongType;
            if (slot->state != State::Consumed) return Result::Busy;
        } else {
            for (auto& item : items_) if (!item.key.Valid()) { slot = &item; break; }
        }
        if (!slot) return Result::Full;
        *slot = Item{};
        slot->key = key; slot->type = type; slot->revision = 1; slot->position = position;
        return Result::Applied;
    }
    Result RegisterLock(Key key, uint32_t type) {
        if (!epoch_.Valid() || !key.Valid() || !type) return Result::Invalid;
        Lock* slot = LockByGuid(key.guid);
        if (slot) {
            if (key.generation < slot->key.generation) return Result::StaleGeneration;
            if (key.generation == slot->key.generation) return type == slot->type ? Result::Duplicate : Result::WrongType;
            if (!slot->consumedItem.Valid()) return Result::Busy;
        } else {
            for (auto& lock : locks_) if (!lock.key.Valid()) { slot = &lock; break; }
        }
        if (!slot) return Result::Full;
        *slot = Lock{}; slot->key = key; slot->type = type;
        return Result::Applied;
    }
    Result Apply(const Command& command) {
        if (!command.epoch.Valid() || !command.item.Valid() || !command.player || !command.request ||
            !command.revision || !command.position.Valid() ||
            (command.action != Action::Claim && command.action != Action::Drop && command.action != Action::Consume)) return Result::Invalid;
        if (!(command.epoch == epoch_)) return Result::WrongEpoch;
        Item* item = ItemByGuid(command.item.guid);
        if (!item) return Result::Missing;
        if (!(item->key == command.item)) return Result::StaleGeneration;
        if (item->last.request && item->last == command) return Result::Duplicate;
        if (item->revision != command.revision) return Result::StaleRevision;
        if (item->revision == (std::numeric_limits<uint32_t>::max)()) return Result::Exhausted;
        Lock* lock = nullptr;
        if (command.action == Action::Claim) {
            if (item->state != State::Available && item->state != State::Dropped) return Result::Busy;
        } else {
            if (item->state != State::Carried || item->owner != command.player) return Result::NotOwner;
            if (command.action == Action::Consume) {
                if (!command.lock.Valid()) return Result::Invalid;
                lock = LockByGuid(command.lock.guid);
                if (!lock) return Result::Missing;
                if (!(lock->key == command.lock)) return Result::StaleGeneration;
                if (lock->type != item->type) return Result::WrongType;
                if (lock->consumedItem.Valid()) return Result::LockUsed;
            }
        }
        ++item->revision;
        item->last = command;
        if (command.action == Action::Claim) { item->state = State::Carried; item->owner = command.player; }
        else if (command.action == Action::Drop) { item->state = State::Dropped; item->owner = 0; item->position = command.position; }
        else { item->state = State::Consumed; item->owner = 0; lock->consumedItem = item->key; }
        return Result::Applied;
    }
    // Called for death/disconnect after the runtime resolves a safe drop position.
    DropResult DropOwned(Epoch epoch, uint64_t player, Position position) {
        if (!epoch.Valid() || !player || !position.Valid()) return {Result::Invalid};
        if (!(epoch == epoch_)) return {Result::WrongEpoch};
        DropResult result;
        for (auto& item : items_) {
            if (item.state != State::Carried || item.owner != player) continue;
            if (item.revision == (std::numeric_limits<uint32_t>::max)()) { ++result.exhausted; result.result = Result::Exhausted; continue; }
            ++item.revision;
            item.state = State::Dropped; item.owner = 0; item.position = position; item.last = Command{};
            ++result.dropped;
        }
        return result;
    }
};
} // namespace coop_versus_objectives
