// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_relay_client.h"
#include "coop_master_client.h"

namespace coop_master {
struct RelayGrant {
    coop_relay::Allocation allocation;
    std::array<uint8_t, 8> machineByPeer{{255,255,255,255,255,255,255,255}};
};
inline bool DecodeRelayGrant(const Result& response, uint64_t serial, uint32_t bindIp, uint64_t now, RelayGrant& out) {
    const auto& value = response.value;
    if (!serial || !response.ok || !response.requestStartedAt || now < response.requestStartedAt ||
        (!ValidRelayResponse(value, true) && !ValidRelayResponse(value, false))) return false;
    // The service rounds up seconds; queue and HTTP time consume the original lease.
    const uint64_t budget = static_cast<uint64_t>(value.Find("expires_in")->number - 1) * 1000;
    const uint64_t elapsed = now - response.requestStartedAt;
    if (elapsed >= budget || response.requestStartedAt > UINT64_MAX - budget) return false;
    RelayGrant grant;
    auto& a = grant.allocation;
    a.serial = serial; a.bindIp = bindIp;
    const auto& room = value.Find("room")->string;
    for (size_t i = 0; i < a.room.size(); ++i) {
        const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        a.room[i] = static_cast<uint8_t>(digit(room[i * 2]) * 16 + digit(room[i * 2 + 1]));
    }
    std::vector<unsigned char> secret;
    if (!Unbase64(value.Find("secret")->string, secret) || secret.size() != a.secret.size()) return false;
    std::copy(secret.begin(), secret.end(), a.secret.begin());
    SecureZeroMemory(secret.data(), secret.size());
    a.peer = static_cast<uint8_t>(value.Find("peer")->number);
    for (const auto& member : value.Find("members")->array) a.members |= static_cast<uint8_t>(1u << member.number);
    for (const auto& channel : value.Find("channels")->array) a.channels |= static_cast<uint8_t>(1u << channel.number);
    uint32_t ip = 0; IPv4(value.Find("endpoint")->Find("ip")->string, ip);
    a.relay.sin_family = AF_INET; a.relay.sin_addr.s_addr = htonl(ip);
    a.relay.sin_port = htons(static_cast<uint16_t>(value.Find("endpoint")->Find("port")->number));
    a.lifetimeMs = static_cast<uint32_t>(budget - elapsed);
    a.expiresAt = response.requestStartedAt + budget;
    if (const auto* roster = value.Find("roster"))
        for (const auto& row : roster->array) grant.machineByPeer[static_cast<size_t>(row.Find("peer")->number)] = static_cast<uint8_t>(row.Find("machine")->number);
    out = grant;
    SecureZeroMemory(a.secret.data(), a.secret.size());
    return true;
}
inline bool BootstrapGrant(const Result& response, const std::string& lobby, const std::string& reservation,
                           unsigned peer, const std::string& stage, uint64_t serial, uint32_t bindIp, RelayGrant& out,
                           uint64_t now = GetTickCount64()) {
    return response.operation == Operation::RelayBootstrap && BoundBootstrapResponse(response.value, lobby, reservation, peer) &&
        response.value.Find("stage")->string == stage && DecodeRelayGrant(response, serial, bindIp, now, out);
}
inline bool MatchGrant(const Result& response, const std::string& lobby, const std::string& match, unsigned machine,
                       uint8_t expectedMachines, const std::string& phase, uint64_t serial, uint32_t bindIp, RelayGrant& out,
                       uint64_t now = GetTickCount64()) {
    if ((response.operation != Operation::RelayProvision && response.operation != Operation::RelayCredential) ||
        !BoundRelayResponse(response.value, lobby, match, machine) || response.value.Find("phase")->string != phase) return false;
    unsigned machines = 0;
    for (const auto& row : response.value.Find("roster")->array) machines |= 1u << row.Find("machine")->number;
    return machines == expectedMachines && DecodeRelayGrant(response, serial, bindIp, now, out);
}
} // namespace coop_master
