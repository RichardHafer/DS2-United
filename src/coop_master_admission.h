// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_master_protocol.h"
#include <cstring>

namespace coop_master_admission {
constexpr uint32_t kMagic = 0x414D3255; // U2MA
constexpr uint8_t kVersion = 1;
constexpr size_t kPayload = 1000;
struct HostContract {
    int map = -1;
    unsigned capacity = 0, bots = 0;
    bool Valid(unsigned actualBots) const { return map >= 0 && capacity >= 2 && capacity <= 8 && bots <= 7 && bots == actualBots && 1 + bots <= capacity; }
    bool Matches(int actualMap, unsigned mode, unsigned actualBots, unsigned members) const {
        return Valid(actualBots) && actualMap == map && mode == 4 && members <= 7 && 1 + bots + members <= capacity;
    }
};
enum Kind : uint8_t { Ticket = 1, Challenge = 2, Proof = 3 };
#pragma pack(push, 1)
struct Header { uint32_t magic = kMagic; uint8_t version = kVersion, kind = 0; uint16_t length = 0; };
#pragma pack(pop)
static_assert(sizeof(Header) == 8, "master admission header size");
inline bool IsPacket(const void* data, int length) { uint32_t magic = 0; if (!data || length < 4) return false; std::memcpy(&magic, data, 4); return magic == kMagic; }
inline bool Parse(const void* data, int length, uint8_t& kind, coop_master::Json& value) {
    if (!data || length < static_cast<int>(sizeof(Header))) return false;
    Header header; std::memcpy(&header, data, sizeof(header));
    if (header.magic != kMagic || header.version != kVersion || header.kind < Ticket || header.kind > Proof || header.length > kPayload || length != static_cast<int>(sizeof(header) + header.length)) return false;
    if (!coop_master::Parser(std::string(static_cast<const char*>(data) + sizeof(header), header.length)).Parse(value) || value.type != coop_master::Json::Object) return false;
    kind = header.kind; return true;
}
inline std::string Encode(uint8_t kind, const coop_master::Json& value) {
    const auto body = coop_master::Serialize(value);
    if (kind < Ticket || kind > Proof || body.size() > kPayload) return {};
    Header header; header.kind = kind; header.length = static_cast<uint16_t>(body.size());
    std::string wire(reinterpret_cast<const char*>(&header), sizeof(header)); wire += body; return wire;
}
inline bool Live(uint32_t now, uint32_t began, uint32_t lifetime = 20000) { return now - began < lifetime; }
inline uint8_t FreeMachine(uint32_t used, unsigned slotsAvailable) {
    if (!slotsAvailable) return 0;
    for (uint8_t machine = 1; machine <= 7; ++machine) if (!(used & (1u << machine))) return machine;
    return 0;
}
} // namespace coop_master_admission
