// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_relay_protocol.h"

namespace coop_relay {
class Session {
public:
    using Emit=void(*)(void*,const uint8_t*,size_t);
private:
    Allocation allocation_{};
    Crypto crypto_;
    ReplayWindow replay_;
    Reassembly assembly_;
    Ring<Wire,128> outgoing_;
    Ring<Datagram,64> incoming_;
    Snapshot status_;
    uint64_t sequence_=0,message_=0,expires_=0,started_=0,lastRemote_=0,lastHello_=0,lastKeepalive_=0;
    std::array<uint8_t,16> nonce_{};
    bool helloSent_=false,challenged_=false;
    Bucket bytes_,packets_;
    Emit emit_=nullptr;void* context_=nullptr;
    bool Make(uint8_t kind,uint8_t channel,uint8_t target,const uint8_t* payload,size_t size,Wire& wire,
              uint64_t message=0,uint8_t index=0,uint8_t count=1) {
        if(sequence_==UINT64_MAX||size>FragmentBytes){status_.state=State::Failed;status_.failure=Failure::SequenceExhausted;return false;}
        Frame f;f.kind=kind;f.channel=channel;f.source=allocation_.peer;f.target=target;f.room=allocation_.room;
        f.sequence=++sequence_;f.message=message;f.index=index;f.count=count;f.size=static_cast<uint16_t>(size);
        if(size)std::memcpy(f.payload.data(),payload,size);
        if(!Encode(f,crypto_,false,wire)){status_.state=State::Failed;status_.failure=Failure::Crypto;return false;}return true;
    }
    void Output(const Wire& wire){if(emit_)emit_(context_,wire.data.data(),wire.size);++status_.sent;}
    void Control(uint8_t kind,const uint8_t* payload,size_t size){Wire wire;if(Make(kind,0,Relay,payload,size,wire))Output(wire);}
public:
    Session(Emit emit,void* context):emit_(emit),context_(context){}
    ~Session(){Withdraw();}
    const Allocation& Current()const{return allocation_;}
    Snapshot Status()const{return status_;}
    void SetLocalPort(uint16_t port){status_.localPort=port;}
    bool Install(const Allocation& allocation,uint64_t now) {
        if(!allocation.Valid())return false;
        if(allocation.expiresAt&&now>=allocation.expiresAt)return false;
        const uint64_t deadline=allocation.expiresAt?std::min(allocation.expiresAt,now+allocation.lifetimeMs):now+allocation.lifetimeMs;
        if(allocation_.serial&&allocation_.SameIdentity(allocation)){
            allocation_.channels=allocation.channels;allocation_.lifetimeMs=allocation.lifetimeMs;allocation_.expiresAt=deadline;expires_=deadline;
            outgoing_.Clear();incoming_.Clear();
            if(status_.state==State::Expired||status_.state==State::Failed){
                if(!crypto_.Initialize(allocation.secret.data())){status_.failure=Failure::Crypto;status_.state=State::Failed;return false;}
                return Rebind(now);
            }
            return true;
        }
        // A renewed room preserves its sequence space; migration requires new credentials.
        if(allocation_.serial&&allocation_.room==allocation.room)return false;
        Withdraw();allocation_=allocation;status_={};status_.serial=allocation.serial;
        replay_={};assembly_.Reset();sequence_=message_=0;allocation_.expiresAt=deadline;expires_=deadline;
        bytes_.Reset(262144,65536,now);packets_.Reset(500,128,now);
        if(!crypto_.Initialize(allocation.secret.data())){status_.state=State::Failed;status_.failure=Failure::Crypto;return false;}
        return Rebind(now);
    }
    bool Rebind(uint64_t now) {
        if(!allocation_.serial||now>=expires_)return false;
        status_.state=State::Waiting;status_.failure=Failure::None;started_=now;helloSent_=challenged_=false;
        outgoing_.Clear();incoming_.Clear();
        if(!Random(nonce_.data(),nonce_.size())){status_.state=State::Failed;status_.failure=Failure::Crypto;return false;}
        ++status_.rebindings;return true;
    }
    void Withdraw(){outgoing_.Clear();incoming_.Clear();assembly_.Reset();crypto_.Clear();SecureZeroMemory(&allocation_,sizeof(allocation_));SecureZeroMemory(nonce_.data(),nonce_.size());status_.state=State::Stopped;}
    bool Queue(uint8_t target,uint8_t channel,const void* bytes,size_t size,uint64_t now) {
        if(status_.state!=State::Ready||now>=expires_||target>=8||target==allocation_.peer||!(allocation_.members&(1u<<target))||
           channel<1||channel>3||!(allocation_.channels&(1u<<channel))||size>MaxDatagram||(!bytes&&size))return false;
        const unsigned count=std::max(1u,static_cast<unsigned>((size+FragmentBytes-1)/FragmentBytes));
        if(outgoing_.Size()+count>128||message_==UINT64_MAX||sequence_>UINT64_MAX-count)return false;
        ++message_;
        for(unsigned i=0;i<count;++i){
            Wire wire;const size_t length=std::min(FragmentBytes,size-i*FragmentBytes);
            const auto* payload=size?static_cast<const uint8_t*>(bytes)+i*FragmentBytes:nullptr;
            if(!Make(Data,channel,target,payload,length,wire,message_,static_cast<uint8_t>(i),static_cast<uint8_t>(count)))return false;
            wire.queued=now;outgoing_.Push(wire);
        }return true;
    }
    bool Poll(Datagram& datagram){auto* value=incoming_.Front();if(!value)return false;datagram=*value;incoming_.Pop();return true;}
    void Receive(const uint8_t* wire,size_t size,uint64_t now) {
        Frame f;
        if((status_.state!=State::Ready&&status_.state!=State::Waiting)||now>=expires_||
           !Decode(wire,size,crypto_,true,f)||f.room!=allocation_.room||f.target!=allocation_.peer){++status_.rejected;return;}
        if(f.kind==Forward){
            if(status_.state!=State::Ready||!(allocation_.members&(1u<<f.source))||!(allocation_.channels&(1u<<f.channel))){++status_.rejected;return;}
        }else if((f.kind!=Challenge&&f.kind!=Bound&&f.kind!=Alive)||f.source!=Relay){++status_.rejected;return;}
        if(!replay_.Accept(f.sequence)){++status_.rejected;return;}
        ++status_.received;
        if(f.kind==Challenge){
            if(status_.state!=State::Waiting||f.size!=48||!Equal(f.payload.data(),nonce_.data(),16)){++status_.rejected;return;}
            challenged_=true;Control(Prove,f.payload.data(),48);
        }else if(f.kind==Bound){
            if(!challenged_||f.size!=16||!Equal(f.payload.data(),nonce_.data(),16)){++status_.rejected;return;}
            status_.state=State::Ready;lastRemote_=lastKeepalive_=now;
        }else if(f.kind==Alive){
            if(status_.state!=State::Ready||f.size!=16||!Equal(f.payload.data(),nonce_.data(),16)){++status_.rejected;return;}
            lastRemote_=now;
        }else{
            lastRemote_=now;Datagram datagram;
            if(assembly_.Add(f,now,datagram)){datagram.serial=allocation_.serial;if(incoming_.Push(datagram))++status_.delivered;else ++status_.dropped;}
        }
    }
    void Step(uint64_t now) {
        if(!allocation_.serial||status_.state==State::Stopped||status_.state==State::Failed||status_.state==State::Expired)return;
        if(now>=expires_){status_.state=State::Expired;status_.failure=Failure::AllocationExpired;outgoing_.Clear();incoming_.Clear();return;}
        if(status_.state==State::Ready&&now-lastRemote_>=12000&&!Rebind(now))return;
        if(status_.state==State::Waiting){
            if(now-started_>=10000){status_.state=State::Failed;status_.failure=Failure::HandshakeTimeout;outgoing_.Clear();incoming_.Clear();return;}
            if(!helloSent_||now-lastHello_>=1000){helloSent_=true;lastHello_=now;uint8_t hello[48]{};std::memcpy(hello,nonce_.data(),16);Control(Hello,hello,48);}return;
        }
        if(now-lastKeepalive_>=5000){lastKeepalive_=now;Control(Keepalive,nonce_.data(),16);}
        for(unsigned budget=0;budget<64;++budget){
            auto* wire=outgoing_.Front();if(!wire)break;
            if(now-wire->queued>=250){outgoing_.Pop();++status_.dropped;continue;}
            if(!bytes_.Take(wire->size,now)||!packets_.Take(1,now))break;
            Output(*wire);outgoing_.Pop();
        }assembly_.Expire(now);
    }
};
}
