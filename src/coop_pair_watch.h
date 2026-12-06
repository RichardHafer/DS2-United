// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cstdint>

namespace coop_pair_watch {
struct Entry {
    uint32_t object = 0, snapshot[12]{};
    bool seen = false, captured = false, ghost = false;
};
struct Table {
    Entry entries[16]{};
    void Begin() { for (auto& entry : entries) entry.seen = false; }
    Entry* Observe(uint32_t object) {
        if (!object) return nullptr;
        for (auto& entry : entries)
            if (entry.object == object) { entry.seen = true; return &entry; }
        for (auto& entry : entries)
            if (!entry.object) { entry.object = object; entry.seen = true; return &entry; }
        return nullptr;
    }
    // A partial list walk cannot prove that an unseen object was destroyed.
    template<class Gone> void End(bool complete, Gone gone) {
        if (!complete) return;
        for (auto& entry : entries)
            if (entry.object && !entry.seen) { gone(entry); entry = Entry{}; }
    }
};
}
