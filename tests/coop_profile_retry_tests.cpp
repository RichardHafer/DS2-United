// Dead Space 2 United by Richard Hafer.
#include "../src/coop_profile_retry.h"
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>
int main() {
    using namespace coop_profile_retry;
    Queue<2> queue;
    auto fail = [](const char*, const char*, const char*) { return false; };
    std::vector<std::string> writes;
    auto save = [&](const char* section, const char* key, const char* value) {
        writes.push_back(std::string(section) + "/" + key + "=" + value); return true;
    };
    assert(queue.Store("Profile", "Suit", "old", fail) == Result::Queued);
    assert(queue.Store("profile", "suit", "new", fail) == Result::Queued && queue.Count() == 1);
    assert(queue.Store("WeaponKills", "plasma", "7", fail) == Result::Queued);
    assert(queue.Store("Coop", "HostId", "42", fail) == Result::Rejected);
    assert(queue.Drain(1, fail) == 0 && queue.Count() == 2);
    assert(queue.Drain(1, save) == 1 && queue.Count() == 1);
    assert(writes.back() == "WeaponKills/plasma=7");
    assert(queue.Drain(1, save) == 1 && writes.back() == "profile/suit=new");
    assert(!queue.Count());
    assert(queue.Store("Profile", "Suit", "stale", fail) == Result::Queued);
    assert(queue.Store("PROFILE", "SUIT", "latest", save) == Result::Saved);
    assert(!queue.Count() && !queue.Drain(2, save));
    assert(writes.back() == "PROFILE/SUIT=latest");
    assert(queue.Store("Coop", "JoinAs", "human", fail) == Result::Queued);
    assert(queue.Store("Coop", "HostId", "42", fail) == Result::Queued);
    assert(queue.Store("Other", "Key", "direct", save) == Result::Saved && queue.Count() == 2);
    const std::string tooLong(256, 'x');
    assert(queue.Store("Profile", "Suit", tooLong.c_str(), save) == Result::Rejected);
    assert(queue.Store("", "Suit", "", save) == Result::Rejected);
    assert(queue.Drain(0, save) == 0 && queue.Count() == 2);
    assert(queue.Drain(4, save) == 2);
    std::puts("profile metadata retry tests passed");
}
