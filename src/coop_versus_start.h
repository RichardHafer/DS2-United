// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cstdint>
#include <cstring>

namespace coop_versus_start {
struct Context {
    uint64_t match = 0;
    uint8_t round = 0;
    unsigned map = 0;
    bool ready = false;
    bool Valid() const { return match && round >= 1 && round <= 2 && map < 7; }
    bool Same(const Context& other) const { return match == other.match && round == other.round && map == other.map; }
};
inline uint32_t Opening(unsigned map) {
    return map >= 7 ? 0 : map == 3 ? 0x50F2EF2Au : map == 4 ? 0xEBC0AFA6u : 0x31F99EF1u;
}
struct Message { unsigned char raw[12]{}; int flags = 0; };
enum class Capture { Pass, Held, Duplicate };
struct Hold {
    Context context{};
    Message message{};
    bool pending = false, released = false;
    void Reset() { *this = Hold{}; }
    void Sync(Context next) {
        if (!next.Valid()) { Reset(); return; }
        if (!context.Same(next)) { Reset(); context = next; }
        context.ready = next.ready;
    }
    Capture Offer(Context next, const Message& incoming) {
        Sync(next);
        uint32_t hash = 0;
        std::memcpy(&hash, incoming.raw, 4);
        if (!context.Valid() || hash != Opening(context.map)) return Capture::Pass;
        if (pending || released) return Capture::Duplicate;
        message = incoming;
        pending = true;
        return Capture::Held;
    }
    bool Take(Context next, Message& out) {
        Sync(next);
        if (!context.ready || !pending) return false;
        out = message;
        // TriggerAuto's event payload can expire while loading. Only verified
        // source-optional MultiManagers may receive this normalized message.
        out.raw[4] = 0;
        std::memset(out.raw + 8, 0, 4);
        pending = false;
        released = true;
        return true;
    }
};
} // namespace coop_versus_start
