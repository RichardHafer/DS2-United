// Dead Space 2 United by Richard Hafer.
namespace master_admission { void Leave(); }
namespace master_relay {
void Install(FILE*, const std::string&);
bool HostEnabled();
void Reset();
bool BeginHost();
bool BeginJoin(const std::string&, const std::string&, uint32_t, unsigned);
bool Active();
bool Binding(const sockaddr_in&, std::string&, std::string&);
bool JoinRoom(std::string&);
void Admitted(const std::string&);
void OnLaunch(uint64_t, uint8_t, const coop_lobby::RosterEntry*, unsigned);
bool OnResult(const coop_master::Result&);
void Tick(DWORD);
bool HoldHeartbeat();
void WriteDiagnostics(FILE*);
}
namespace relay_io {
using Routes = coop_relay::Routes<coop_relay::Worker>;
Routes* routes = nullptr;
int Send(unsigned channel, SOCKET socket, const char* data, int length, int flags, const sockaddr* address, int addressBytes) {
    return coop_relay_socket::Send(routes, channel, socket, data, length, flags, address, addressBytes);
}
int Receive(unsigned channel, SOCKET socket, char* data, int capacity, int flags, sockaddr* address, int* addressBytes) {
    return coop_relay_socket::Receive(routes, channel, socket, data, capacity, flags, address, addressBytes);
}
void Pump() { if (routes && routes->Active()) routes->Pump(64); }
bool DataBacklog(SOCKET socket) {
    if (routes && routes->Active()) return routes->Pending(2) != 0;
    u_long pending = 0;
    return ::ioctlsocket(socket, FIONREAD, &pending) == 0 && pending;
}
} // namespace relay_io
