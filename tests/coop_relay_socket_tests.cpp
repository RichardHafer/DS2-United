// Dead Space 2 United by Richard Hafer.
#include "../src/coop_relay_socket.h"
#include <cassert>
#include <cstdio>
#include <vector>

struct Routes {
    bool active = false;
    unsigned sends = 0, receives = 0;
    coop_relay::RouteOutcome send = coop_relay::RouteOutcome::WouldBlock;
    std::vector<char> pending;
    bool Active() const { return active; }
    coop_relay::RouteOutcome Send(unsigned channel, uint32_t, unsigned port, const void*, size_t) {
        assert(channel >= 1 && channel <= 3 && port); ++sends; return send;
    }
    coop_relay::RouteOutcome Receive(unsigned channel, uint32_t& ip, unsigned& port, void* data, size_t capacity, size_t& count) {
        assert(channel >= 1 && channel <= 3); ++receives;
        if (pending.empty()) return coop_relay::RouteOutcome::WouldBlock;
        auto packet = std::move(pending); pending.clear();
        if (packet.size() > capacity) return coop_relay::RouteOutcome::Rejected;
        ip = htonl(0xF0000003); port = 27015 + (channel - 1) * 1000;
        std::memcpy(data, packet.data(), packet.size()); count = packet.size();
        return coop_relay::RouteOutcome::Handled;
    }
};
int main() {
    WSADATA data{}; assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const SOCKET sender = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), receiver = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    assert(sender != INVALID_SOCKET && receiver != INVALID_SOCKET);
    sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(receiver, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0);
    int bytes = sizeof(local); assert(getsockname(receiver, reinterpret_cast<sockaddr*>(&local), &bytes) == 0);
    u_long nonblocking = 1; assert(ioctlsocket(receiver, FIONBIO, &nonblocking) == 0);
    Routes routes; char buffer[1024]{}; sockaddr_in from{};
    const auto send = [&](const sockaddr_in& destination) {
        return coop_relay_socket::Send(&routes, 1, sender, "abc", 3, 0, reinterpret_cast<const sockaddr*>(&destination), sizeof(destination));
    };
    const auto receive = [&] {
        bytes = sizeof(from);
        return coop_relay_socket::Receive(&routes, 1, receiver, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &bytes);
    };
    assert(send(local) == 3 && routes.sends == 0);
    routes.active = true;
    // A real direct datagram must remain unread while the relay owns the channel.
    assert(receive() == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK);
    routes.active = false;
    assert(receive() == 3 && !std::memcmp(buffer, "abc", 3) && from.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    routes.active = true;
    assert(send(local) == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK && routes.sends == 1);
    routes.send = coop_relay::RouteOutcome::Legacy;
    assert(send(local) == SOCKET_ERROR && WSAGetLastError() == WSAEHOSTUNREACH);
    routes.send = coop_relay::RouteOutcome::Handled;
    assert(send(local) == 3);
    routes.active = false;
    assert(receive() == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK);
    auto synthetic = local; synthetic.sin_addr.s_addr = htonl(0xF0000003);
    assert(send(synthetic) == SOCKET_ERROR && WSAGetLastError() == WSAEHOSTUNREACH);
    routes.active = true; routes.pending.assign(1025, 'x'); std::memset(buffer, 'z', sizeof(buffer));
    assert(receive() == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE);
    for (char c : buffer) assert(c == 'z');
    routes.pending.assign({'o', 'k'});
    assert(receive() == 2 && from.sin_family == AF_INET && from.sin_addr.s_addr == synthetic.sin_addr.s_addr && ntohs(from.sin_port) == 27015);
    assert(bytes == sizeof(sockaddr_in) && buffer[0] == 'o' && buffer[1] == 'k');
    const auto before = routes.receives; bytes = sizeof(from) - 1;
    assert(coop_relay_socket::Receive(&routes, 1, receiver, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &bytes) == SOCKET_ERROR);
    assert(WSAGetLastError() == WSAEFAULT && routes.receives == before);
    assert(coop_relay_socket::Send(&routes, 1, sender, "abc", 3, MSG_DONTROUTE, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR);
    assert(WSAGetLastError() == WSAEINVAL);
    closesocket(sender); closesocket(receiver); WSACleanup();
    std::puts("relay socket boundary: direct isolation, no fallback, endpoint conversion and native receive limits passed");
}
