// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cstddef>
#include <cstring>

namespace coop_profile_retry {
enum class Result { Saved, Queued, Rejected };
inline bool Same(const char* a, const char* b) {
    for (;; ++a, ++b) {
        const char x = *a >= 'A' && *a <= 'Z' ? *a + ('a' - 'A') : *a;
        const char y = *b >= 'A' && *b <= 'Z' ? *b + ('a' - 'A') : *b;
        if (x != y) return false;
        if (!x) return true;
    }
}
template<size_t Capacity = 64> struct Queue {
    static_assert(Capacity > 0, "profile retry queue needs storage");
    struct Entry { bool used = false; char section[64]{}, key[96]{}, value[256]{}; };
    Entry entries[Capacity]{};
    size_t cursor = 0;
    size_t Count() const { size_t n = 0; for (const auto& entry : entries) n += entry.used; return n; }
    template<class Write> Result Store(const char* section, const char* key, const char* value, Write write) {
        if (!section || !*section || !key || !*key || !value || std::strlen(section) >= 64 || std::strlen(key) >= 96 || std::strlen(value) >= 256)
            return Result::Rejected;
        Entry* slot = nullptr;
        for (auto& entry : entries) if (entry.used && Same(entry.section, section) && Same(entry.key, key)) { slot = &entry; break; }
        if (write(section, key, value)) { if (slot) *slot = Entry{}; return Result::Saved; }
        if (!slot) for (auto& entry : entries) if (!entry.used) { slot = &entry; break; }
        if (!slot) return Result::Rejected;
        slot->used = true;
        std::memcpy(slot->section, section, std::strlen(section) + 1);
        std::memcpy(slot->key, key, std::strlen(key) + 1);
        std::memcpy(slot->value, value, std::strlen(value) + 1);
        return Result::Queued;
    }
    template<class Write> size_t Drain(size_t limit, Write write) {
        size_t saved = 0, attempted = 0;
        for (size_t visited = 0; visited < Capacity && attempted < limit; ++visited) {
            Entry& entry = entries[cursor];
            cursor = (cursor + 1) % Capacity;
            if (!entry.used) continue;
            ++attempted;
            if (write(entry.section, entry.key, entry.value)) { entry = Entry{}; ++saved; }
        }
        return saved;
    }
};
} // namespace coop_profile_retry
