// Dead Space 2 United by Richard Hafer.
#include "../src/coop_versus_objectives.h"
#include <cassert>
#include <cstdio>

using namespace coop_versus_objectives;
constexpr Epoch kEpoch{123, 1};
constexpr Key kItem{{{1, 2, 3, 4}}, 1}, other{{{2, 2, 3, 4}}, 1};
constexpr Key kLock{{{9, 2, 3, 4}}, 1}, wrongLock{{{8, 2, 3, 4}}, 1};
Command Request(Key key, uint64_t player, uint64_t request, uint32_t revision, Action action) {
    Command result;
    result.epoch = kEpoch; result.item = key; result.player = player; result.request = request;
    result.revision = revision; result.action = action;
    return result;
}
void ContestedClaimAndReplay() {
    Ledger<> ledger;
    assert(ledger.Spawn(kItem, 7, {}) == Result::Invalid);
    assert(ledger.Begin(kEpoch));
    assert(ledger.Spawn(kItem, 7, {}) == Result::Applied);
    auto first = Request(kItem, 101, 1, 1, Action::Claim);
    auto competing = Request(kItem, 202, 1, 1, Action::Claim);
    assert(ledger.Apply(first) == Result::Applied);
    assert(ledger.Apply(first) == Result::Duplicate);
    assert(ledger.Apply(competing) == Result::StaleRevision);
    competing.revision = 2;
    assert(ledger.Apply(competing) == Result::Busy);
    auto stolenDrop = Request(kItem, 202, 2, 2, Action::Drop);
    assert(ledger.Apply(stolenDrop) == Result::NotOwner);
    auto drop = Request(kItem, 101, 2, 2, Action::Drop);
    drop.position = {5, 6, 7};
    assert(ledger.Apply(drop) == Result::Applied);
    assert(ledger.Apply(drop) == Result::Duplicate);
    assert(ledger.Apply(first) == Result::StaleRevision);
    competing.revision = 3;
    assert(ledger.Apply(competing) == Result::Applied);
    assert(ledger.Find(kItem)->owner == 202 && ledger.Find(kItem)->revision == 4);
    assert(ledger.Apply(drop) == Result::StaleRevision);
    assert(ledger.Begin(kEpoch) && ledger.Find(kItem)->owner == 202);
}
void TypedConsumeAndGeneration() {
    Ledger<> ledger;
    ledger.Begin(kEpoch);
    assert(ledger.Spawn(kItem, 7, {}) == Result::Applied);
    assert(ledger.RegisterLock(kLock, 7) == Result::Applied);
    assert(ledger.RegisterLock(wrongLock, 8) == Result::Applied);
    assert(ledger.Apply(Request(kItem, 101, 1, 1, Action::Claim)) == Result::Applied);
    auto consume = Request(kItem, 101, 2, 2, Action::Consume);
    consume.lock = wrongLock;
    assert(ledger.Apply(consume) == Result::WrongType);
    assert(ledger.Find(kItem)->revision == 2 && ledger.Find(kItem)->state == State::Carried);
    consume.lock = kLock;
    assert(ledger.Apply(consume) == Result::Applied);
    assert(ledger.Apply(consume) == Result::Duplicate);
    assert(ledger.Find(kItem)->state == State::Consumed && !ledger.Find(kItem)->owner);
    assert(ledger.FindLock(kLock)->consumedItem == kItem);
    assert(ledger.Apply(Request(kItem, 101, 3, 3, Action::Claim)) == Result::Busy);
    assert(ledger.Spawn(other, 7, {}) == Result::Applied);
    assert(ledger.Apply(Request(other, 101, 3, 1, Action::Claim)) == Result::Applied);
    auto second = Request(other, 101, 4, 2, Action::Consume); second.lock = kLock;
    assert(ledger.Apply(second) == Result::LockUsed);
    Key next = kItem; ++next.generation;
    assert(ledger.Spawn(next, 7, {}) == Result::Applied);
    assert(ledger.Apply(consume) == Result::StaleGeneration);
    assert(ledger.Spawn(kItem, 7, {}) == Result::StaleGeneration);
    assert(ledger.Spawn(next, 8, {}) == Result::WrongType);
    Key nextLock = kLock; ++nextLock.generation;
    assert(ledger.RegisterLock(nextLock, 7) == Result::Applied);
    assert(ledger.Apply(second) == Result::StaleGeneration);
    second.lock = nextLock;
    assert(ledger.Apply(second) == Result::Applied);
}
void DeathDisconnectAndEpoch() {
    Ledger<> ledger;
    ledger.Begin(kEpoch);
    ledger.Spawn(kItem, 7, {}); ledger.Spawn(other, 8, {});
    ledger.Apply(Request(kItem, 101, 1, 1, Action::Claim));
    ledger.Apply(Request(other, 101, 2, 1, Action::Claim));
    assert(!ledger.DropOwned(kEpoch, 202, {}).dropped);
    auto death = ledger.DropOwned(kEpoch, 101, {9, 8, 7});
    assert(death.result == Result::Applied && death.dropped == 2);
    assert(ledger.Find(kItem)->state == State::Dropped && ledger.Find(kItem)->position.x == 9);
    assert(!ledger.DropOwned(kEpoch, 101, {}).dropped);
    assert(ledger.Apply(Request(kItem, 303, 1, 3, Action::Claim)) == Result::Applied);
    assert(!ledger.DropOwned(kEpoch, 101, {}).dropped);
    assert(ledger.Find(kItem)->owner == 303);
    auto old = Request(kItem, 303, 2, 4, Action::Drop);
    assert(ledger.Begin({123, 2}));
    assert(!ledger.Find(kItem));
    assert(ledger.Spawn(kItem, 7, {}) == Result::Applied);
    assert(ledger.Apply(old) == Result::WrongEpoch);
    assert(ledger.DropOwned(kEpoch, 303, {}).result == Result::WrongEpoch);
}
void CapacityAndInvalidInput() {
    Ledger<1, 1> ledger;
    assert(!ledger.Begin({})); ledger.Begin(kEpoch);
    assert(ledger.Spawn(kItem, 0, {}) == Result::Invalid);
    assert(ledger.Spawn(kItem, 7, {std::numeric_limits<float>::infinity(), 0, 0}) == Result::Invalid);
    assert(ledger.Spawn(kItem, 7, {}) == Result::Applied);
    assert(ledger.Spawn(other, 7, {}) == Result::Full);
    assert(ledger.Spawn(kItem, 7, {9, 9, 9}) == Result::Duplicate);
    assert(ledger.Find(kItem)->position.x == 0);
    Key next = kItem; ++next.generation;
    assert(ledger.Spawn(next, 7, {}) == Result::Busy);
    assert(ledger.RegisterLock(kLock, 7) == Result::Applied);
    assert(ledger.RegisterLock(wrongLock, 7) == Result::Full);
    auto invalid = Request(kItem, 0, 1, 1, Action::Claim);
    assert(ledger.Apply(invalid) == Result::Invalid);
    invalid.player = 101; invalid.action = static_cast<Action>(99);
    assert(ledger.Apply(invalid) == Result::Invalid);
    invalid.action = Action::Claim; invalid.item.generation = 0;
    assert(ledger.Apply(invalid) == Result::Invalid);
    assert(ledger.Find(kItem)->revision == 1);
}
int main() {
    ContestedClaimAndReplay(); TypedConsumeAndGeneration(); DeathDisconnectAndEpoch(); CapacityAndInvalidInput();
    std::puts("Versus objective ownership tests passed");
}
