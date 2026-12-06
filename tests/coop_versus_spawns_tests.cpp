// Dead Space 2 United by Richard Hafer.
#include "../src/coop_versus_spawns.h"
#include <cassert>
#include <cstdio>
int main(){
    namespace s=coop_versus_spawns;namespace c=coop_versus_spawn_catalog;
    unsigned row=0;while(c::kRows[row].map!=5)++row;
    uint32_t tokens[8]={91,92,93};s::Book host,client;
    assert(host.Begin({77,1},5,7,tokens)&&client.Begin({77,1},5,7,tokens));
    s::Packet p;assert(host.HostCreated(row,100,p));
    assert(!host.Idle()&&!host.HostCreated(row,101,p));
    assert(client.Valid(p,91,0,true,false));
    assert(!client.Valid(p,91,0,false,false));
    assert(!client.Valid(p,92,0,true,false));
    assert(!client.Valid(p,91,1,true,false));
    auto tampered=p;tampered.target.words[3]^=1;assert(!client.Valid(tampered,91,0,true,false));
    tampered=p;tampered.map=6;assert(!client.Valid(tampered,91,0,true,false));
    assert(client.Receive(p,120)==s::Accept::New);
    assert(client.Receive(p,140)==s::Accept::Pending); // Lost datagram retry never repeats native creation.
    assert(!client.Idle());
    assert(!client.Expired(30119,30000)&&client.Expired(30120,30000));
    assert(client.AppliedHere(row)&&client.Idle());
    assert(client.Receive(p,200)==s::Accept::Duplicate);
    assert(!client.AppliedHere(row));
    auto ack=p;ack.kind=s::Applied;ack.machine=1;ack.token=92;
    assert(host.Valid(ack,92,1,false,true));
    tampered=ack;tampered.spawner.words[2]^=1;assert(!host.Confirm(tampered));
    assert(host.Confirm(ack)&&!host.Idle());
    assert(!host.Confirm(ack));
    ack.machine=2;ack.token=93;assert(host.Confirm(ack)&&host.Idle());
    assert(host.HostCreated(row,300,p)&&p.generation==2);
    auto old=p;old.generation=1;
    tampered=p;tampered.generation=3;assert(client.Receive(tampered,301)==s::Accept::Gap);
    assert(client.Receive(p,302)==s::Accept::New);
    assert(client.Receive(old,302)==s::Accept::Stale);
    tampered=p;tampered.request^=1;assert(client.Receive(tampered,303)==s::Accept::Conflict);
    assert(client.AppliedHere(row));
    assert(client.Receive(old,304)==s::Accept::Stale);
    tokens[1]=100;assert(!host.Begin({77,1},5,7,tokens)); // A slot cannot change admissions inside an epoch.
    assert(host.Begin({77,2},5,7,tokens)&&host.Idle());
    assert(!host.Valid(ack,93,2,false,true));
    assert(host.HostCreated(row,0xFFFFFF00u,p));
    assert(!host.Expired(0x00001000u)&&host.Expired(0x00003000u));
    for(size_t a=0;a<c::kCount;++a){
        assert(c::kRows[a].maximum==-1||c::kRows[a].maximum==1);
        assert(c::Find(c::kRows[a].map,c::kRows[a].spawner)==static_cast<int>(a));
        for(size_t b=a+1;b<c::kCount;++b)if(c::kRows[a].map==c::kRows[b].map)
            assert(!(c::kRows[a].target==c::kRows[b].target));
    }
    std::puts("Versus spawn tests: frozen source binding, canonical identity, native ACK, loss, gaps, epochs, timeouts and unique targets passed");
}
