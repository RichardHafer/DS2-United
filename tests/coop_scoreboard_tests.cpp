// Dead Space 2 United by Richard Hafer.
// The game over scoreboard without a game: counting, merging, leavers and the order.
#include <cassert>
#include <cstdio>
#include <cstring>
#include "../src/coop_scoreboard.h"

namespace {
using namespace coop_scoreboard;

void Counting() {
    Board b;
    b.Name(0, "Host", true);
    b.Count(0, 0, Stat::Kill);
    b.Count(0, 0, Stat::Kill);
    b.Count(0, 0xF0, Stat::Kill);          // the host's bot
    b.Count(0, 1, Stat::Revive);           // the host owns the bot the partner revived
    Entry e[kWireEntries];
    unsigned next = 0;
    const unsigned n = b.Fill(0, e, kWireEntries, 0, &next);
    assert(n == 3 && next == 0);
    assert(e[0].key == 0 && e[0].kills == 2 && std::strncmp(e[0].name, "Host", 4) == 0);
    assert(e[2].key == 1 && e[2].revives == 1);
    std::printf("counting ok\n");
}

void Merging() {
    Board host, client;
    host.Count(0, 1, Stat::Revive);         // host counted the partner's revive of a bot
    client.Name(1, "Partner", true);
    client.Count(1, 1, Stat::Kill);
    client.Count(1, 1, Stat::Down);
    Entry e[kWireEntries];
    unsigned n = client.Fill(1, e, kWireEntries, 0, nullptr);
    for (unsigned i = 0; i < n; ++i) host.Merge(1, e[i], 1000);
    n = client.Fill(1, e, kWireEntries, 0, nullptr);
    for (unsigned i = 0; i < n; ++i) host.Merge(1, e[i], 3000);   // sent again: replaced, not added
    const Row* r = host.Find(1);
    assert(r && std::strcmp(r->name, "Partner") == 0 && r->lastSeen == 3000);
    const Counts t = Board::Total(*r);
    assert(t.kills == 1 && t.downs == 1 && t.revives == 1);
    n = host.Fill(0, e, kWireEntries, 0, nullptr);
    for (unsigned i = 0; i < n; ++i) client.Merge(0, e[i], 2000);
    const Counts c = Board::Total(*client.Find(1));
    assert(c.kills == 1 && c.revives == 1 && c.downs == 1);   // both machines see the same totals
    std::printf("merging ok\n");
}

void NamesAndOrder() {
    Board b;
    b.Name(2, "Third", true);
    b.Name(2, "Other", false);              // a name from elsewhere never replaces the owner's
    assert(std::strcmp(b.Find(2)->name, "Third") == 0);
    b.Name(3, "Late\x01", false);
    assert(std::strcmp(b.Find(3)->name, "Late") == 0);
    for (int i = 0; i < 5; ++i) b.Count(3, 3, Stat::Kill);
    b.Count(2, 2, Stat::Kill);
    b.Count(2, 2, Stat::Revive);
    const Row* rows[kMaxKeys];
    const unsigned n = b.Sorted(rows, kMaxKeys);
    assert(n == 2 && rows[0]->key == 3 && rows[1]->key == 2);
    char name[24];
    FallbackName(0xF1, name);
    assert(std::strcmp(name, "BOT 2") == 0);
    FallbackName(0, name);
    assert(std::strcmp(name, "PLAYER 1") == 0);
    const uint32_t before = b.epoch;
    b.Reset();
    assert(!b.Find(2) && b.epoch == before + 1);
    std::printf("names and order ok\n");
}

void Limits() {
    Board b;
    for (unsigned k = 0; k < kMaxKeys + 4; ++k) b.Count(0, static_cast<uint8_t>(k), Stat::Death);
    unsigned used = 0;
    for (const Row& r : b.rows) used += r.used ? 1u : 0u;
    assert(used == kMaxKeys);
    Entry e[kWireEntries];
    unsigned next = 0, total = 0, from = 0;
    do {
        total += b.Fill(0, e, kWireEntries, from, &next);
        from = next;
    } while (next);
    assert(total == kMaxKeys);
    Counts c;
    c.kills = 0xFFFF;
    Add(c, Stat::Kill);
    assert(c.kills == 0xFFFF);
    std::printf("limits ok\n");
}
}  // namespace

int main() {
    Counting();
    Merging();
    NamesAndOrder();
    Limits();
    std::printf("scoreboard tests passed\n");
    return 0;
}
