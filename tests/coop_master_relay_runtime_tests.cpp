// Dead Space 2 United by Richard Hafer.
// Compile the production coordinator against deterministic HTTP and UDP boundaries.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/coop_master_relay.h"
#include "../src/coop_relay_routes.h"
#include "../src/coop_lobby.h"
#include <cassert>
#include <cstdio>
#include <deque>
#pragma comment(lib,"ws2_32.lib")
uint64_t clockNow = 100000;
uint64_t TestNow() { return clockNow; }
UINT TestSetting(LPCSTR,LPCSTR,INT,LPCSTR) { return 1; }
namespace fake_relay {
using namespace coop_relay;
class Worker {
public:
    Allocation allocation;
    Snapshot snapshot;
    bool busy = false, statusBusy = false, ready = true;
    unsigned installs = 0;
    std::deque<Datagram> received;
    bool Start() { return true; }
    bool InstallAllocation(const Allocation& a) {
        if (busy) return false;
        allocation = a; snapshot.serial = a.serial; snapshot.state = ready ? State::Ready : State::Waiting; ++installs; return true;
    }
    bool Withdraw() { if (busy) return false; snapshot = {}; received.clear(); return true; }
    bool Status(Snapshot& out) { if (statusBusy) return false; out = snapshot; return true; }
    bool QueueDatagram(uint64_t,uint8_t,uint8_t,const void*,size_t) { return true; }
    bool PollDatagram(Datagram& out) { if (received.empty()) return false; out = received.front(); received.pop_front(); return true; }
};
}
namespace relay_io {
using Routes = coop_relay::Routes<fake_relay::Worker>;
Routes* routes = nullptr;
}
unsigned machineIndex = 0, localPort = 27015;
namespace gate { void Event(const char*,...) {} }
namespace versus { unsigned aborts = 0; void AbortMatch(DWORD,const char*) { ++aborts; } }
namespace lobby { uint32_t build = 1, randomizer = 2; }
namespace master_admission {
struct Pending { bool used=false, admitted=false, abandoned=false; unsigned machine=0; sockaddr_in endpoint{}; std::string clientId; };
Pending pending[7];
}
namespace master {
using namespace coop_master;
struct Control {
    uint32_t next=0; Operation last{}; Json args;
    uint32_t Add(Operation op,const Json& value=Json{}) { last=op; args=value; return ++next; }
    uint32_t RelayBootstrapList(const std::string&) { return Add(Operation::RelayBootstrapList); }
    uint32_t RelayBootstrap(const std::string&,const std::string&) { return Add(Operation::RelayBootstrap); }
    uint32_t RelayProvision(const Json& value) { return Add(Operation::RelayProvision,value); }
    uint32_t RelayCredential(const std::string&,const std::string&) { return Add(Operation::RelayCredential); }
    uint32_t RelayBootstrapClose(const std::string&,const std::string&,const std::string&,const std::string&) { return Add(Operation::RelayBootstrapClose); }
} control;
Control* worker = &control;
std::string hosted, desiredPhase;
bool Available() { return true; }
uint32_t Count(uint32_t id) { return id; }
void AbandonHosting(const char*) { hosted.clear(); }
}
#define coop_relay fake_relay
#define GetTickCount64 TestNow
#define GetPrivateProfileIntA TestSetting
#include "../src/runtime_coop_master_relay.inc"
#undef GetPrivateProfileIntA
#undef GetTickCount64
#undef coop_relay

namespace cm = coop_master;
namespace mr = master_relay;
cm::Json Parse(const char* text) { cm::Json value; assert(cm::Parser(text).Parse(value)); return value; }
cm::Result Response(uint32_t id,cm::Operation operation,cm::Json value) {
    cm::Result r; r.id=id; r.operation=operation; r.ok=true; r.status=200; r.value=value; r.requestStartedAt=clockNow; return r;
}
cm::Json Bootstrap(unsigned peer,const char* stage="pending") {
    auto v=Parse(R"({"protocol":"united-relay-bootstrap-1","lobby":"lobby","reservation":"rid","room":"11111111111111111111111111111111","peer":0,"remote_peer":1,"secret":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA","members":[0,1],"channels":[3],"stage":"pending","expires_in":20,"endpoint":{"ip":"127.0.0.1","port":41000},"route":{"kind":"relay","room":"11111111111111111111111111111111","peer":1,"endpoint":"relay/11111111111111111111111111111111/1"}})");
    v.object["peer"]=cm::Json::Int(peer); v.object["remote_peer"]=cm::Json::Int(1-peer);
    v.object["stage"]=cm::Json::Text(stage); v.object["expires_in"]=cm::Json::Int(std::strcmp(stage,"pending")?45:20); return v;
}
cm::Json Frozen(unsigned peer,const char* phase="loading") {
    auto v=Parse(R"({"protocol":"united-relay-1","lobby":"lobby","match_id":"0000000000000123","room":"22222222222222222222222222222222","peer":0,"secret":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA","members":[0,1],"channels":[1,2,3],"roster":[{"peer":0,"machine":0},{"peer":1,"machine":5}],"endpoint":{"ip":"127.0.0.1","port":41000},"phase":"loading","expires_in":45})");
    v.object["peer"]=cm::Json::Int(peer); v.object["phase"]=cm::Json::Text(phase);
    if (!std::strcmp(phase,"results")) v.object["channels"]=Parse("[2,3]"); return v;
}
void Tick() { mr::Tick(static_cast<DWORD>(clockNow)); }
void ReplyBootstrap(unsigned peer,const char* stage="pending") {
    auto r=Response(mr::pairs[0].request,cm::Operation::RelayBootstrap,Bootstrap(peer,stage));
    assert(r.id); assert(mr::OnResult(r)); Tick();
}
int main() {
    mr::Install(stdout,""); assert(mr::initialized && mr::HostEnabled());
    mr::initialized=false; assert(mr::HostEnabled() && !mr::BeginHost()); mr::initialized=true;
    assert(mr::BeginHost()); master::hosted="lobby"; Tick();
    auto list=Parse(R"({"bootstraps":[{"reservation":"rid","room":"11111111111111111111111111111111","stage":"pending","expires_in":20}]})");
    assert(mr::OnResult(Response(mr::listRequest,cm::Operation::RelayBootstrapList,list))); Tick(); ReplyBootstrap(0);
    assert(mr::pairs[0].installed && !mr::pairs[0].endpoint.gamePort);
    auto hello=coop_lobby::Make(coop_lobby::Type::Hello,0,1,27016,lobby::build,lobby::randomizer);
    coop_relay::Datagram d; d.serial=mr::pairs[0].serial; d.source=1; d.channel=3; d.size=sizeof(hello);
    std::memcpy(d.data.data(),&hello,sizeof(hello)); mr::workers[0]->received.push_back(d);
    relay_io::routes->Pump(); Tick(); assert(mr::pairs[0].endpoint.gamePort==27016);
    sockaddr_in endpoint{}; endpoint.sin_addr.s_addr=htonl(0xF0000002u); endpoint.sin_port=htons(29016);
    std::string room,rid; assert(mr::Binding(endpoint,room,rid) && rid=="rid");
    ++endpoint.sin_port; assert(!mr::Binding(endpoint,room,rid)); --endpoint.sin_port;
    auto& p=master_admission::pending[0]; p.used=p.admitted=true; p.machine=5; p.endpoint=endpoint; p.clientId="client";
    mr::Admitted("rid"); Tick();
    auto delayed=Response(mr::pairs[0].request,cm::Operation::RelayBootstrap,Bootstrap(0));
    mr::OnResult(delayed); Tick(); assert(!mr::pairs[0].haveGrant); ReplyBootstrap(0,"admitted_lobby");
    coop_lobby::RosterEntry roster[7]{}; roster[0]={endpoint.sin_addr.s_addr,27016,5,0};
    mr::OnLaunch(0x123,0x21,roster,7); assert(mr::HoldHeartbeat()); Tick();
    assert(master::control.last==cm::Operation::RelayProvision);
    assert(master::control.args.Find("members")->array[0].string=="client");
    mr::workers[7]->ready=false;
    auto match=Response(mr::matchRequest,cm::Operation::RelayProvision,Frozen(0)); mr::OnResult(match); Tick();
    assert(mr::frozenInstalled && !mr::HoldHeartbeat());
    assert(!mr::pairs[0].closeRequest);
    mr::workers[7]->ready=true; mr::workers[7]->snapshot.state=coop_relay::State::Ready; Tick();
    assert(mr::pairs[0].closeRequest && !relay_io::routes->FrozenLobbyCommitted());
    auto refused=Response(mr::pairs[0].closeRequest,cm::Operation::RelayBootstrapClose,cm::Json::Obj()); refused.ok=false; refused.status=409;
    mr::OnResult(refused); Tick(); assert(!mr::pairs[0].closeRequest && !mr::failed);
    clockNow+=1001; Tick();
    mr::OnResult(Response(mr::pairs[0].closeRequest,cm::Operation::RelayBootstrapClose,Parse("{\"closed\":true}")));
    assert(mr::pairs[0].closed && relay_io::routes->FrozenLobbyCommitted());
    clockNow+=8000; Tick(); mr::OnResult(Response(mr::matchRequest,cm::Operation::RelayCredential,Frozen(0,"results"))); Tick();
    assert(mr::resultsSeen && mr::workers[7]->allocation.channels==12);
    clockNow+=8000; Tick(); mr::OnResult(Response(mr::matchRequest,cm::Operation::RelayCredential,Frozen(0,"playing"))); Tick();
    assert(!mr::failed && mr::workers[7]->allocation.channels==12);
    const auto stale=match; mr::Reset(); assert(!mr::Active()); mr::OnResult(stale); assert(!mr::frozenInstalled);
    // Guest commits only its ready frozen path, stops pair renewal, and tolerates a late pair reply.
    machineIndex=5; assert(mr::BeginJoin("lobby","rid",htonl(INADDR_LOOPBACK),27015)); Tick(); ReplyBootstrap(1);
    mr::Admitted("rid"); Tick(); const auto oldRequest=mr::pairs[0].request;
    mr::OnLaunch(0x123,0x21,roster,7); Tick();
    mr::OnResult(Response(mr::matchRequest,cm::Operation::RelayCredential,Frozen(1))); Tick();
    assert(mr::pairs[0].closed && relay_io::routes->FrozenLobbyCommitted());
    auto ended=Response(oldRequest,cm::Operation::RelayBootstrap,cm::Json::Obj()); ended.ok=false; ended.status=409;
    mr::OnResult(ended); assert(!mr::failed);
    clockNow+=46000; Tick(); assert(mr::failed && mr::Active() && relay_io::routes->Active());
    assert(versus::aborts); mr::Reset();
    // An uninstalled grant cannot gain lifetime while a contended worker delays it.
    machineIndex=5; assert(mr::BeginJoin("lobby","rid",htonl(INADDR_LOOPBACK),27015)); Tick();
    mr::workers[0]->busy=true; ReplyBootstrap(1); assert(mr::pairs[0].haveGrant);
    clockNow+=20000; Tick(); assert(mr::failed && mr::Active()); mr::workers[0]->busy=false; mr::Reset();
    // Queuing the frozen allocation does not satisfy its path-readiness deadline.
    assert(mr::BeginJoin("lobby","rid",htonl(INADDR_LOOPBACK),27015)); Tick(); ReplyBootstrap(1,"admitted_lobby");
    mr::OnLaunch(0x123,0x21,roster,7); Tick(); mr::workers[7]->ready=false;
    mr::OnResult(Response(mr::matchRequest,cm::Operation::RelayCredential,Frozen(1))); Tick();
    assert(mr::frozenInstalled && !relay_io::routes->FrozenLobbyCommitted());
    mr::workers[7]->statusBusy=true; Tick(); assert(!mr::failed); mr::workers[7]->statusBusy=false;
    clockNow+=25001; Tick(); assert(mr::failed); mr::Reset(); mr::workers[7]->ready=true;
    assert(mr::BeginJoin("lobby","rid",htonl(INADDR_LOOPBACK),27015)); Tick(); ReplyBootstrap(1,"admitted_lobby");
    mr::workers[0]->snapshot.state=coop_relay::State::Failed;
    mr::workers[0]->snapshot.failure=coop_relay::Failure::HandshakeTimeout;
    Tick(); assert(mr::failed && mr::Active()); mr::Reset();
    std::puts("production relay coordinator: source pinning, sparse roster, leases, migration and stale results passed");
}
