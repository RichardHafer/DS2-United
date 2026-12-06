// Dead Space 2 United by Richard Hafer.
#include "../src/coop_relay_routes.h"
#include "../src/coop_relay_client.h"
#include <cassert>
#include <cstdio>
#include <deque>
#include <memory>
#include <vector>
using namespace coop_relay;

struct FakeTransport {
    struct Sent {uint64_t serial;uint8_t target,channel;std::vector<uint8_t> bytes;};
    Snapshot status;
    bool busy=false,sendFull=false;
    unsigned polls=0;
    std::deque<Datagram> received;
    std::vector<Sent> sent;
    bool Status(Snapshot& out){if(busy)return false;out=status;return true;}
    bool QueueDatagram(uint64_t serial,uint8_t target,uint8_t channel,const void* bytes,size_t size){
        if(sendFull)return false;
        Sent record{serial,target,channel,{}};
        if(size)record.bytes.assign(static_cast<const uint8_t*>(bytes),static_cast<const uint8_t*>(bytes)+size);
        sent.push_back(std::move(record));return true;
    }
    bool PollDatagram(Datagram& out){++polls;if(received.empty())return false;out=received.front();received.pop_front();return true;}
};
using TestRoutes=Routes<FakeTransport>;
using Config=RouteConfig<FakeTransport>;
RouteEndpoint Endpoint(unsigned id,unsigned port=27015){return {htonl(0x0A000000u+id),static_cast<uint16_t>(port)};}
Config Configure(FakeTransport& worker,uint64_t serial,uint8_t local=0,uint8_t members=3){
    Config c;c.worker=&worker;c.serial=serial;c.localPeer=local;c.members=members;
    for(unsigned peer=0;peer<8;++peer)c.endpoints[peer]=Endpoint(peer+1,27015+peer*10);
    worker.status.serial=serial;worker.status.state=State::Ready;return c;
}
Datagram Packet(uint64_t serial,uint8_t source,uint8_t channel,const char* text){
    Datagram p;p.serial=serial;p.source=source;p.channel=channel;p.size=static_cast<uint16_t>(std::strlen(text));std::memcpy(p.data.data(),text,p.size);return p;
}
RouteOutcome Receive(TestRoutes& routes,unsigned channel,const char* expected,RouteEndpoint endpoint,size_t capacity=8192){
    uint8_t buffer[8192]{};uint32_t ip=0;unsigned port=0;size_t received=0;
    const auto result=routes.Receive(channel,ip,port,buffer,capacity,received);
    if(result==RouteOutcome::Handled){assert(received==std::strlen(expected)&&!std::memcmp(buffer,expected,received));assert(ip==endpoint.ip&&port==endpoint.gamePort+(channel-1)*1000);}
    else assert(received==0);
    return result;
}
void LegacyAndBootstrap(){
    auto routes=std::make_unique<TestRoutes>();FakeTransport worker;auto config=Configure(worker,1);
    assert(routes->Send(3,config.endpoints[1].ip,29025,"x",1)==RouteOutcome::Legacy);
    assert(Receive(*routes,3,"",{})==RouteOutcome::Legacy);
    routes->SetActive(true);
    assert(routes->Send(3,config.endpoints[1].ip,29025,"x",1)==RouteOutcome::Rejected);
    assert(Receive(*routes,3,"",{})==RouteOutcome::WouldBlock);
    assert(routes->InstallBootstrap(0,config));
    assert(routes->Send(1,config.endpoints[1].ip,27025,"x",1)==RouteOutcome::Rejected);
    assert(routes->Send(2,config.endpoints[1].ip,28025,"x",1)==RouteOutcome::Rejected);
    assert(routes->Send(3,config.endpoints[1].ip,28025,"x",1)==RouteOutcome::Rejected);
    assert(routes->Send(3,config.endpoints[1].ip,29025,"hello",5)==RouteOutcome::Handled);
    assert(worker.sent.size()==1&&worker.sent[0].serial==1&&worker.sent[0].target==1&&worker.sent[0].channel==3);
    worker.received.push_back(Packet(2,1,3,"wrong serial"));
    worker.received.push_back(Packet(1,0,3,"own source"));
    worker.received.push_back(Packet(1,7,3,"unallocated source"));
    worker.received.push_back(Packet(1,1,1,"unauthorized game"));
    auto oversized=Packet(1,1,3,"");oversized.size=8193;worker.received.push_back(oversized);
    worker.received.push_back(Packet(1,1,3,"valid"));
    assert(routes->Pump()==6&&routes->Stats().rejected>=5);
    assert(Receive(*routes,3,"valid",config.endpoints[1])==RouteOutcome::Handled);
    assert(Receive(*routes,3,"",{})==RouteOutcome::WouldBlock);
    worker.status.state=State::Waiting;
    assert(routes->Send(3,config.endpoints[1].ip,29025,"x",1)==RouteOutcome::WouldBlock);
    worker.status.state=State::Expired;
    assert(routes->Send(3,config.endpoints[1].ip,29025,"x",1)==RouteOutcome::Rejected);
}
void UnknownPinning(){
    auto routes=std::make_unique<TestRoutes>();routes->SetActive(true);FakeTransport worker,frozen;
    auto config=Configure(worker,1);config.endpoints[1].gamePort=0;
    assert(routes->InstallBootstrap(2,config));
    worker.received.push_back(Packet(1,0,3,"wrong authenticated peer"));
    worker.received.push_back(Packet(1,1,3,"not a LOBY Hello"));routes->Pump();
    Unresolved unknown;assert(routes->PollUnresolved(unknown)&&unknown.slot==2&&unknown.packet.source==1&&unknown.packet.serial==1);
    assert(!routes->PollUnresolved(unknown));
    assert(routes->RejectUnresolved(2,unknown.ticket));
    worker.received.push_back(Packet(1,1,3,"validated LOBY Hello"));routes->Pump();assert(routes->PollUnresolved(unknown));
    const auto pinned=Endpoint(2,28001);
    assert(!routes->AcceptUnresolved(2,unknown.ticket,Endpoint(3,28001)));
    assert(!routes->AcceptUnresolved(2,unknown.ticket,Endpoint(2,0)));
    assert(!routes->AcceptUnresolved(2,unknown.ticket,Endpoint(2,1023)));
    assert(!routes->AcceptUnresolved(2,unknown.ticket,Endpoint(2,65000)));
    assert(Receive(*routes,3,"",{})==RouteOutcome::WouldBlock);
    assert(routes->AcceptUnresolved(2,unknown.ticket,pinned));
    assert(!routes->AcceptUnresolved(2,unknown.ticket,pinned));
    assert(Receive(*routes,3,"validated LOBY Hello",pinned)==RouteOutcome::Handled);
    assert(routes->InstallBootstrap(2,config)); // Renewal cannot erase the discovered port.
    assert(routes->Send(3,pinned.ip,pinned.gamePort+2000,"reply",5)==RouteOutcome::Handled);
    auto match=Configure(frozen,2);match.endpoints[1]=Endpoint(2,28002);
    assert(!routes->InstallFrozen(match));match.endpoints[1]=pinned;assert(routes->InstallFrozen(match));

    routes->RemoveBootstrap(2);auto replacement=Configure(worker,3);replacement.endpoints[1].gamePort=0;
    assert(routes->InstallBootstrap(2,replacement));
    assert(!routes->AcceptUnresolved(2,unknown.ticket,pinned));
    worker.received.push_back(Packet(1,1,3,"old allocation"));routes->Pump();assert(!routes->PollUnresolved(unknown));
}
void Migration(){
    auto routes=std::make_unique<TestRoutes>();routes->SetActive(true);FakeTransport boot,match;
    auto bc=Configure(boot,1),mc=Configure(match,2);
    assert(routes->InstallBootstrap(0,bc)&&routes->InstallFrozen(mc));
    // Frozen readiness must not divert Launch before the guest knows its match room.
    assert(routes->Send(3,bc.endpoints[1].ip,29025,"launch",6)==RouteOutcome::Handled);
    assert(boot.sent.size()==1&&match.sent.empty());
    assert(routes->Send(1,mc.endpoints[1].ip,27025,"game",4)==RouteOutcome::Handled);
    assert(routes->Send(2,mc.endpoints[1].ip,28025,"data",4)==RouteOutcome::Handled);
    assert(match.sent.size()==2);
    match.received.push_back(Packet(2,1,1,"game in"));boot.received.push_back(Packet(1,1,3,"boot in"));routes->Pump();
    assert(Receive(*routes,1,"game in",mc.endpoints[1])==RouteOutcome::Handled);
    assert(Receive(*routes,3,"boot in",bc.endpoints[1])==RouteOutcome::Handled);
    assert(routes->CommitFrozenLobby()&&routes->InstallFrozen(mc)&&routes->FrozenLobbyCommitted());
    assert(routes->Send(3,mc.endpoints[1].ip,29025,"frozen",6)==RouteOutcome::Handled);
    assert(match.sent.size()==3&&boot.sent.size()==1);
    match.status.state=State::Failed;
    assert(routes->Send(3,mc.endpoints[1].ip,29025,"never fallback",14)==RouteOutcome::Rejected);
    routes->RemoveFrozen();
    assert(routes->Send(3,bc.endpoints[1].ip,29025,"still no fallback",17)==RouteOutcome::Rejected);
    mc=Configure(match,3);assert(routes->InstallFrozen(mc)&&!routes->FrozenLobbyCommitted());
    assert(routes->Send(3,bc.endpoints[1].ip,29025,"new launch",10)==RouteOutcome::Handled);
    routes->RemoveBootstrap(0);
    assert(routes->Send(3,mc.endpoints[1].ip,29025,"explicit removal",16)==RouteOutcome::Handled);
}
void QueuesAndBounds(){
    auto routes=std::make_unique<TestRoutes>();routes->SetActive(true);FakeTransport worker;auto config=Configure(worker,1);
    assert(routes->InstallFrozen(config));
    for(unsigned channel=1;channel<=3;++channel)worker.received.push_back(Packet(1,1,static_cast<uint8_t>(channel),"packet"));
    assert(routes->Pump(1)==1&&worker.received.size()==2);
    routes->Pump();
    uint8_t guard[4]={1,2,3,4};uint32_t ip=0xABC;unsigned port=123;size_t received=99;
    assert(routes->Receive(1,ip,port,guard,3,received)==RouteOutcome::Rejected&&received==0);
    assert(guard[0]==1&&guard[1]==2&&guard[2]==3&&guard[3]==4&&ip==0xABC&&port==123);
    assert(Receive(*routes,2,"packet",config.endpoints[1])==RouteOutcome::Handled);
    assert(Receive(*routes,3,"packet",config.endpoints[1])==RouteOutcome::Handled);
    for(unsigned i=0;i<100;++i)worker.received.push_back(Packet(1,1,2,"bounded"));
    assert(routes->Pump(10000)==64&&worker.received.size()==36&&routes->Stats().overflow==32);
    routes->RemoveFrozen();assert(Receive(*routes,2,"",{})==RouteOutcome::WouldBlock);
    assert(!routes->InstallFrozen(config)); // Reattaching the removed epoch cannot expose its worker backlog.
    auto next=Configure(worker,2);assert(routes->InstallFrozen(next));routes->Pump();
    assert(Receive(*routes,2,"",{})==RouteOutcome::WouldBlock); // Old worker queue also fenced.
    worker.received.push_back(Packet(2,1,2,"expiry"));routes->Pump();worker.status.state=State::Expired;
    assert(Receive(*routes,2,"",{})==RouteOutcome::WouldBlock);
    routes->SetActive(false);assert(!routes->FrozenLobbyCommitted());assert(routes->Send(1,1,1,nullptr,0)==RouteOutcome::Legacy);
}
void MultipleRoutes(){
    auto routes=std::make_unique<TestRoutes>();routes->SetActive(true);FakeTransport a,b;
    auto ca=Configure(a,1),cb=Configure(b,2);cb.endpoints[1]=Endpoint(3,27035);
    assert(routes->InstallBootstrap(0,ca)&&routes->InstallBootstrap(1,cb));
    assert(!routes->InstallBootstrap(2,cb)); // A worker cannot be shared by two consumers.
    a.received.push_back(Packet(1,1,3,"a"));b.received.push_back(Packet(2,1,3,"b"));routes->Pump();
    a.busy=true;
    assert(Receive(*routes,3,"b",cb.endpoints[1])==RouteOutcome::Handled);
    a.busy=false;assert(Receive(*routes,3,"a",ca.endpoints[1])==RouteOutcome::Handled);
    a.sendFull=true;assert(routes->Send(3,ca.endpoints[1].ip,29025,"x",1)==RouteOutcome::WouldBlock);
    cb.endpoints[1]=ca.endpoints[1];assert(!routes->InstallBootstrap(1,cb));
}
void SevenGuestsAndReplacement(){
    auto routes=std::make_unique<TestRoutes>();routes->SetActive(true);
    std::array<FakeTransport,7> boots;FakeTransport frozen;
    auto match=Configure(frozen,100,0,255);
    for(unsigned slot=0;slot<7;++slot){
        auto config=Configure(boots[slot],slot+1);config.endpoints[1]={htonl(0xF0000001u+slot),static_cast<uint16_t>(28000+slot)};
        match.endpoints[slot+1]=config.endpoints[1];assert(routes->InstallBootstrap(slot,config));
        boots[slot].received.push_back(Packet(slot+1,1,3,"guest"));
    }
    assert(!routes->InstallBootstrap(7,Configure(boots[0],1)));
    assert(routes->InstallFrozen(match)&&routes->Pump()==7);
    for(unsigned peer=1;peer<8;++peer)assert(Receive(*routes,3,"guest",match.endpoints[peer])==RouteOutcome::Handled);
    assert(routes->CommitFrozenLobby());
    for(unsigned peer=1;peer<8;++peer){
        const auto& endpoint=match.endpoints[peer];
        assert(routes->Send(3,endpoint.ip,endpoint.gamePort+2000,"frozen",6)==RouteOutcome::Handled);
        assert(frozen.sent.back().target==peer);
        frozen.received.push_back(Packet(100,static_cast<uint8_t>(peer),2,"mapped"));
    }
    routes->Pump();
    for(unsigned peer=1;peer<8;++peer)assert(Receive(*routes,2,"mapped",match.endpoints[peer])==RouteOutcome::Handled);
    frozen.received.push_back(Packet(100,1,2,"stale facade queue"));routes->Pump();
    match.serial=101;frozen.status.serial=101;assert(routes->InstallFrozen(match));
    assert(Receive(*routes,2,"",{})==RouteOutcome::WouldBlock);
}
int main(){
    LegacyAndBootstrap();UnknownPinning();Migration();QueuesAndBounds();MultipleRoutes();SevenGuestsAndReplacement();
    // Instantiate against the real worker too; no socket or worker thread is started here.
    auto native=std::make_unique<Routes<Worker>>();assert(!native->Active());
    std::puts("Relay route facade: admission pins, explicit migration, no fallback, bounded queues and serial fences passed");
}
