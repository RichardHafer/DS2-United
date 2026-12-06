// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_relay_routes.h"

namespace coop_relay_socket {
inline bool Synthetic(uint32_t networkIp) { return (ntohl(networkIp) & 0xFFFFFF00u) == 0xF0000000u; }
inline int Error(int code) { WSASetLastError(code); return SOCKET_ERROR; }

// Pump routes once per game tick; receive calls only drain the bounded channel queue.
template<class Router> int Send(Router* routes, unsigned channel, SOCKET socket, const char* data, int length,
                               int flags, const sockaddr* address, int addressBytes) {
    const bool ipv4 = address && addressBytes >= static_cast<int>(sizeof(sockaddr_in)) && address->sa_family == AF_INET;
    const auto* to = ipv4 ? reinterpret_cast<const sockaddr_in*>(address) : nullptr;
    if (!routes || !routes->Active()) {
        if (to && Synthetic(to->sin_addr.s_addr)) return Error(WSAEHOSTUNREACH);
        return ::sendto(socket, data, length, flags, address, addressBytes);
    }
    if (!to || (!data && length) || length < 0) return Error(WSAEFAULT);
    if (flags || channel < 1 || channel > 3) return Error(WSAEINVAL);
    const auto result = routes->Send(channel, to->sin_addr.s_addr, ntohs(to->sin_port), data, static_cast<size_t>(length));
    if (result == coop_relay::RouteOutcome::Handled) return length;
    return Error(result == coop_relay::RouteOutcome::WouldBlock ? WSAEWOULDBLOCK : WSAEHOSTUNREACH);
}
template<class Router> int Receive(Router* routes, unsigned channel, SOCKET socket, char* data, int capacity,
                                  int flags, sockaddr* address, int* addressBytes) {
    if (!routes || !routes->Active()) return ::recvfrom(socket, data, capacity, flags, address, addressBytes);
    if (!data || capacity < 0 || (address && (!addressBytes || *addressBytes < static_cast<int>(sizeof(sockaddr_in))))) return Error(WSAEFAULT);
    if (flags || channel < 1 || channel > 3) return Error(WSAEINVAL);
    uint32_t ip = 0; unsigned port = 0; size_t received = 0;
    const auto result = routes->Receive(channel, ip, port, data, static_cast<size_t>(capacity), received);
    if (result != coop_relay::RouteOutcome::Handled)
        return Error(result == coop_relay::RouteOutcome::WouldBlock ? WSAEWOULDBLOCK : WSAEMSGSIZE);
    if (received > static_cast<size_t>(capacity) || !ip || !port || port > 65535) return Error(WSAEMSGSIZE);
    if (address) {
        sockaddr_in from{}; from.sin_family = AF_INET; from.sin_addr.s_addr = ip; from.sin_port = htons(static_cast<uint16_t>(port));
        std::memcpy(address, &from, sizeof(from)); *addressBytes = sizeof(from);
    }
    return static_cast<int>(received);
}
} // namespace coop_relay_socket
