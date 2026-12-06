// Dead Space 2 United by Richard Hafer.
#include "../src/coop_relay_client.h"
#include <cassert>
#include <cstdio>
#include <memory>
#include <vector>
using namespace coop_relay;
struct Sink {
    std::vector<Wire> wires;
    static void Emit(void* context,const uint8_t* bytes,size_t size){Wire wire;wire.size=static_cast<uint16_t>(size);std::memcpy(wire.data.data(),bytes,size);static_cast<Sink*>(context)->wires.push_back(wire);}
};
Allocation MakeAllocation(){Allocation a;a.serial=1;a.room.fill(7);a.secret.fill(3);a.peer=1;a.members=7;a.channels=14;a.relay.sin_family=AF_INET;a.relay.sin_addr.s_addr=htonl(INADDR_LOOPBACK);a.relay.sin_port=htons(1234);a.lifetimeMs=60000;return a;}
void Deliver(Session& s,Crypto& crypto,Frame f,uint64_t now){Wire wire;assert(Encode(f,crypto,true,wire));s.Receive(wire.data.data(),wire.size,now);}
void IdleWorkerWake(){
    WSADATA data{};assert(WSAStartup(MAKEWORD(2,2),&data)==0);
    const SOCKET listener=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);assert(listener!=INVALID_SOCKET);
    sockaddr_in local{};local.sin_family=AF_INET;local.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    assert(bind(listener,reinterpret_cast<sockaddr*>(&local),sizeof(local))==0);
    int bytes=sizeof(local);assert(getsockname(listener,reinterpret_cast<sockaddr*>(&local),&bytes)==0);
    u_long nonblocking=1;assert(ioctlsocket(listener,FIONBIO,&nonblocking)==0);
    auto worker=std::make_unique<Worker>();assert(worker->Start());Sleep(20);
    for(unsigned cycle=0;cycle<2;++cycle){
        auto allocation=MakeAllocation();allocation.serial+=cycle;allocation.room[0]+=static_cast<uint8_t>(cycle);allocation.relay=local;
        bool installed=false;for(unsigned attempt=0;attempt<100&&!installed;++attempt){installed=worker->InstallAllocation(allocation);if(!installed)Sleep(1);}assert(installed);
        bool hello=false;Crypto crypto;assert(crypto.Initialize(allocation.secret.data()));
        for(unsigned attempt=0;attempt<500&&!hello;++attempt){
            uint8_t bytesIn[MaxWire];const int count=recvfrom(listener,reinterpret_cast<char*>(bytesIn),sizeof(bytesIn),0,nullptr,nullptr);
            if(count>=0){Frame frame;hello=Decode(bytesIn,static_cast<size_t>(count),crypto,false,frame)&&frame.kind==Hello&&frame.room==allocation.room;}
            if(!hello)Sleep(1);
        }
        assert(hello);bool withdrawn=false;for(unsigned attempt=0;attempt<100&&!withdrawn;++attempt){withdrawn=worker->Withdraw();if(!withdrawn)Sleep(1);}assert(withdrawn);
        Sleep(20);Snapshot status;assert(worker->Status(status)&&status.state==State::Stopped&&!status.serial);
    }
    // Destruction must also wake an indefinitely sleeping withdrawn worker.
    worker.reset();closesocket(listener);WSACleanup();
}
int main(){
    IdleWorkerWake();
    Crypto crypto;auto allocation=MakeAllocation();assert(crypto.Initialize(allocation.secret.data()));
    Frame f;f.kind=Data;f.channel=1;f.source=0;f.target=1;f.room=allocation.room;f.sequence=1;f.message=2;f.size=1024;
    Wire wire;assert(Encode(f,crypto,false,wire)&&wire.size==MaxWire);Frame decoded;
    assert(Decode(wire.data.data(),wire.size,crypto,false,decoded));assert(!Decode(wire.data.data(),wire.size,crypto,true,decoded));
    wire.data[90]^=1;assert(!Decode(wire.data.data(),wire.size,crypto,false,decoded));
    ReplayWindow window;assert(window.Accept(5)&&window.Accept(3)&&!window.Accept(3)&&!window.Accept(0));
    assert(window.Accept(300)&&!window.Accept(5)&&window.Accept(299));
    auto assembly=std::make_unique<Reassembly>();Datagram datagram;
    f.kind=Forward;f.count=3;f.index=2;f.size=1;f.payload[0]=9;
    assert(!assembly->Add(f,0,datagram));f.index=0;f.size=1024;f.payload.fill(1);assert(!assembly->Add(f,1,datagram));
    assert(!assembly->Add(f,2,datagram));f.index=1;f.payload.fill(2);assert(assembly->Add(f,3,datagram));
    assert(datagram.size==2049&&datagram.data[0]==1&&datagram.data[1024]==2&&datagram.data[2048]==9);
    assert(!assembly->Add(f,4,datagram));++f.message;f.index=0;assert(!assembly->Add(f,5,datagram));assembly->Expire(1005);
    f.index=1;assert(!assembly->Add(f,1006,datagram)&&assembly->Bytes()==0);
    for(unsigned message=10;message<200;++message){f.message=message;f.count=8;for(unsigned i=0;i<3;++i){f.index=static_cast<uint8_t>(i);assembly->Add(f,1100,datagram);}}
    assert(assembly->Bytes()<=65536);assembly->Expire(2100);assert(!assembly->Bytes());
    Sink sink;auto session=std::make_unique<Session>(Sink::Emit,&sink);assert(session->Install(allocation,0));session->Step(0);
    assert(sink.wires.size()==1);Frame hello;assert(Decode(sink.wires[0].data.data(),sink.wires[0].size,crypto,false,hello)&&hello.kind==Hello&&hello.size==48);
    Frame challenge;challenge.kind=Challenge;challenge.source=Relay;challenge.target=1;challenge.room=allocation.room;challenge.sequence=1;challenge.size=48;challenge.payload=hello.payload;
    std::fill(challenge.payload.begin()+16,challenge.payload.begin()+48,uint8_t{11});Deliver(*session,crypto,challenge,1);
    Frame prove;assert(Decode(sink.wires.back().data.data(),sink.wires.back().size,crypto,false,prove)&&prove.kind==Prove);
    auto bound=challenge;bound.kind=Bound;bound.sequence=2;bound.size=16;Deliver(*session,crypto,bound,2);assert(session->Status().state==State::Ready);
    f={};f.kind=Forward;f.channel=2;f.source=0;f.target=1;f.room=allocation.room;f.sequence=3;f.message=1;f.size=3;
    f.payload[0]=8;Deliver(*session,crypto,f,3);Deliver(*session,crypto,f,4);
    assert(session->Poll(datagram)&&datagram.serial==1&&datagram.size==3&&datagram.data[0]==8&&!session->Poll(datagram));
    auto malformed=f;malformed.sequence=4;malformed.room[1]^=1;Deliver(*session,crypto,malformed,5);assert(!session->Poll(datagram));
    std::array<uint8_t,MaxDatagram> data{};for(unsigned i=0;i<16;++i)assert(session->Queue(0,1,data.data(),data.size(),5));
    assert(!session->Queue(0,1,data.data(),1,5));session->Step(255);assert(session->Status().dropped==64);session->Step(256);assert(session->Status().dropped==128);
    session->Step(5002);Frame keepalive;assert(Decode(sink.wires.back().data.data(),sink.wires.back().size,crypto,false,keepalive)&&keepalive.kind==Keepalive);
    session->Step(12003);assert(session->Status().state==State::Waiting);session->Step(22003);assert(session->Status().state==State::Failed);
    assert(session->Rebind(22004));session->Step(60000);assert(session->Status().state==State::Expired);
    auto deadline=MakeAllocation();deadline.expiresAt=1000;
    auto delayed=std::make_unique<Session>(Sink::Emit,&sink);
    assert(!delayed->Install(deadline,1000)); // The worker dequeues after the grant expired.
    assert(delayed->Install(deadline,900));delayed->Step(999);assert(delayed->Status().state==State::Waiting);
    delayed->Step(1000);assert(delayed->Status().state==State::Expired);
    deadline.expiresAt=2000;assert(delayed->Install(deadline,1100));assert(delayed->Status().state==State::Waiting);
    assert(delayed->Rebind(1900));delayed->Step(2000);assert(delayed->Status().state==State::Expired);
    auto worker=std::make_unique<Worker>();assert(worker->Start());deadline.expiresAt=GetTickCount64()-1;
    assert(!worker->InstallAllocation(deadline));
    deadline.expiresAt=GetTickCount64()+100;bool accepted=false;
    for(unsigned attempt=0;attempt<20&&!accepted;++attempt){accepted=worker->InstallAllocation(deadline);if(!accepted)Sleep(1);}assert(accepted);
    Sleep(101);Snapshot expired;bool sampled=false;
    for(unsigned attempt=0;attempt<20&&!sampled;++attempt){sampled=worker->Status(expired);if(!sampled)Sleep(1);}
    assert(sampled&&expired.state==State::Expired&&expired.failure==Failure::AllocationExpired);
    assert(!worker->QueueDatagram(deadline.serial,0,1,"x",1)&&!worker->PollDatagram(datagram));
    std::puts("Relay native protocol/session tests passed");
}
