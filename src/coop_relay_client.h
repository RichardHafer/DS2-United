// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_relay_session.h"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <chrono>

namespace coop_relay {
// Start and destruction belong to plugin initialization/shutdown, never a game tick.
// Tick APIs use try_lock: false can mean contention, so retain pending control work.
// Serial identifies a frozen allocation. Renew its TTL/grants with the same identity;
// use a fresh serial and room for replacement. Rebind preserves packet counters.
// UDP loss remains loss; reliability belongs to the carried game/data/lobby protocol.
class Worker {
    struct Pending {uint64_t serial=0,queued=0;uint8_t target=0,channel=0;uint16_t size=0;std::array<uint8_t,MaxDatagram> data{};};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    bool started_=false,rebind_=false,withdraw_=true;
    uint64_t revision_=0;
    Allocation desired_{};
    Snapshot snapshot_;
    Ring<Pending,128> outgoing_;
    Ring<Datagram,64> incoming_;
    unsigned queuedFragments_=0;
    SOCKET socket_=INVALID_SOCKET;
    sockaddr_in remote_{};
    uint64_t transportDrops_=0,sourceRejected_=0;
    static void Emit(void* context,const uint8_t* bytes,size_t size){
        auto* self=static_cast<Worker*>(context);
        if(self->socket_==INVALID_SOCKET||::sendto(self->socket_,reinterpret_cast<const char*>(bytes),static_cast<int>(size),0,reinterpret_cast<const sockaddr*>(&self->remote_),sizeof(self->remote_))!=static_cast<int>(size))++self->transportDrops_;
    }
    bool Open(uint32_t bindIp){
        SOCKET replacement=::socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);if(replacement==INVALID_SOCKET)return false;
        sockaddr_in local{};local.sin_family=AF_INET;local.sin_addr.s_addr=bindIp;
        u_long nonblocking=1;
        if(::bind(replacement,reinterpret_cast<const sockaddr*>(&local),sizeof(local))||ioctlsocket(replacement,FIONBIO,&nonblocking)){
            closesocket(replacement);return false;
        }
        if(socket_!=INVALID_SOCKET)closesocket(socket_);socket_=replacement;return true;
    }
    void Run(){
        WSADATA data{};const bool sockets=WSAStartup(MAKEWORD(2,2),&data)==0;
        auto session=std::make_unique<Session>(Emit,this);uint64_t applied=0;
        while(!stop_.load()){
            Allocation allocation;bool changed=false,withdraw=false,rebind=false;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                if(applied!=revision_){applied=revision_;allocation=desired_;withdraw=withdraw_;rebind=rebind_;rebind_=false;changed=true;}
            }
            if(changed){
                if(withdraw){session->Withdraw();if(socket_!=INVALID_SOCKET){closesocket(socket_);socket_=INVALID_SOCKET;}}
                else{
                    const bool same=session->Current().SameIdentity(allocation);
                    if(!same)transportDrops_=sourceRejected_=0;
                    const bool needsSocket=!same||rebind||socket_==INVALID_SOCKET;
                    remote_=allocation.relay;
                    const bool opened=sockets&&(!needsSocket||Open(allocation.bindIp));
                    const bool installed=opened&&(same&&rebind?session->Rebind(GetTickCount64()):session->Install(allocation,GetTickCount64()));
                    if(!installed){
                        const auto failure=allocation.expiresAt&&GetTickCount64()>=allocation.expiresAt?Failure::AllocationExpired:
                            !opened?Failure::Socket:session->Status().failure==Failure::None?Failure::AllocationConflict:session->Status().failure;
                        session->Withdraw();std::lock_guard<std::mutex> guard(mutex_);if(applied==revision_){snapshot_.state=failure==Failure::AllocationExpired?State::Expired:State::Failed;snapshot_.failure=failure;}
                    }
                    else{sockaddr_in local{};int length=sizeof(local);getsockname(socket_,reinterpret_cast<sockaddr*>(&local),&length);session->SetLocalPort(ntohs(local.sin_port));}
                }
                SecureZeroMemory(&allocation,sizeof(allocation));
            }
            if(socket_!=INVALID_SOCKET){
                for(unsigned budget=0;budget<64;++budget){
                    uint8_t wire[MaxWire+1];sockaddr_in from{};int length=sizeof(from);
                    const int count=recvfrom(socket_,reinterpret_cast<char*>(wire),sizeof(wire),0,reinterpret_cast<sockaddr*>(&from),&length);
                    if(count==SOCKET_ERROR)break;
                    if(from.sin_family==AF_INET&&from.sin_addr.s_addr==remote_.sin_addr.s_addr&&from.sin_port==remote_.sin_port)
                        session->Receive(wire,static_cast<size_t>(count),GetTickCount64());
                    else ++sourceRejected_;
                }
            }
            for(unsigned budget=0;budget<32;++budget){
                Pending pending;bool found=false;
                {std::lock_guard<std::mutex> guard(mutex_);if(applied==revision_){auto* p=outgoing_.Front();if(p){pending=*p;outgoing_.Pop();queuedFragments_-=std::max(1u,(pending.size+1023u)/1024u);found=true;}}}
                if(!found)break;
                const auto now=GetTickCount64();if(pending.serial!=session->Current().serial||now-pending.queued>=250||
                    !session->Queue(pending.target,pending.channel,pending.data.data(),pending.size,pending.queued))++transportDrops_;
            }
            session->Step(GetTickCount64());
            {
                std::lock_guard<std::mutex> guard(mutex_);
                if(applied==revision_){
                    const auto status=session->Status();
                    if(withdraw_){snapshot_={};snapshot_.state=State::Stopped;}
                    if(status.state==State::Expired||status.state==State::Failed){incoming_.Clear();outgoing_.Clear();queuedFragments_=0;}
                    if(!withdraw_&&((snapshot_.state!=State::Failed&&snapshot_.state!=State::Expired)||status.state!=State::Stopped)){snapshot_=status;snapshot_.dropped+=transportDrops_;snapshot_.rejected+=sourceRejected_;}
                    Datagram datagram;while(session->Poll(datagram))if(datagram.serial==desired_.serial&&!incoming_.Push(datagram))++transportDrops_;
                }
            }
            std::unique_lock<std::mutex> guard(mutex_);
            const auto changedOrStopped=[&]{return stop_.load()||applied!=revision_;};
            if(withdraw_)wake_.wait(guard,changedOrStopped);
            else wake_.wait_for(guard,std::chrono::milliseconds(2),changedOrStopped);
        }
        session->Withdraw();if(socket_!=INVALID_SOCKET){closesocket(socket_);socket_=INVALID_SOCKET;}if(sockets)WSACleanup();
    }
public:
    Worker()=default;Worker(const Worker&)=delete;Worker& operator=(const Worker&)=delete;
    ~Worker(){stop_=true;wake_.notify_one();if(thread_.joinable())thread_.join();SecureZeroMemory(&desired_,sizeof(desired_));}
    bool Start(){if(started_)return true;try{thread_=std::thread([this]{Run();});started_=true;return true;}catch(...){return false;}}
    bool InstallAllocation(const Allocation& allocation){
        if(!started_||!allocation.Valid())return false;
        std::unique_lock<std::mutex> guard(mutex_,std::try_to_lock);if(!guard.owns_lock())return false;
        const uint64_t now=GetTickCount64();if(allocation.expiresAt&&now>=allocation.expiresAt)return false;
        if(desired_.serial&&allocation.serial==desired_.serial&&!desired_.SameIdentity(allocation))return false;
        desired_=allocation;desired_.expiresAt=allocation.expiresAt?std::min(allocation.expiresAt,now+allocation.lifetimeMs):now+allocation.lifetimeMs;
        withdraw_=false;rebind_=false;++revision_;outgoing_.Clear();incoming_.Clear();queuedFragments_=0;
        snapshot_.serial=allocation.serial;snapshot_.state=State::Waiting;snapshot_.failure=Failure::None;wake_.notify_one();return true;
    }
    bool QueueDatagram(uint64_t serial,uint8_t target,uint8_t channel,const void* bytes,size_t size){
        if(size>MaxDatagram||(!bytes&&size)||target>=8||channel<1||channel>3)return false;
        std::unique_lock<std::mutex> guard(mutex_,std::try_to_lock);if(!guard.owns_lock())return false;
        const unsigned fragments=std::max(1u,static_cast<unsigned>((size+1023)/1024));
        if(snapshot_.state!=State::Ready||GetTickCount64()>=desired_.expiresAt||serial!=desired_.serial||target==desired_.peer||!(desired_.members&(1u<<target))||
           !(desired_.channels&(1u<<channel))||queuedFragments_+fragments>128)return false;
        Pending pending;pending.serial=serial;pending.target=target;pending.channel=channel;pending.size=static_cast<uint16_t>(size);pending.queued=GetTickCount64();
        if(size)std::memcpy(pending.data.data(),bytes,size);if(!outgoing_.Push(pending))return false;queuedFragments_+=fragments;wake_.notify_one();return true;
    }
    bool PollDatagram(Datagram& out){
        std::unique_lock<std::mutex> guard(mutex_,std::try_to_lock);if(!guard.owns_lock())return false;
        if(desired_.expiresAt&&GetTickCount64()>=desired_.expiresAt){incoming_.Clear();return false;}
        auto* value=incoming_.Front();if(!value)return false;out=*value;incoming_.Pop();return true;
    }
    bool Status(Snapshot& out){
        std::unique_lock<std::mutex> guard(mutex_,std::try_to_lock);if(!guard.owns_lock())return false;
        if(desired_.serial&&desired_.expiresAt&&GetTickCount64()>=desired_.expiresAt){
            snapshot_.state=State::Expired;snapshot_.failure=Failure::AllocationExpired;
            incoming_.Clear();outgoing_.Clear();queuedFragments_=0;
        }
        out=snapshot_;return true;
    }
    bool Rebind(){std::unique_lock<std::mutex> guard(mutex_,std::try_to_lock);if(!guard.owns_lock()||withdraw_)return false;rebind_=true;++revision_;outgoing_.Clear();incoming_.Clear();queuedFragments_=0;snapshot_.state=State::Waiting;wake_.notify_one();return true;}
    bool Withdraw(){std::unique_lock<std::mutex> guard(mutex_,std::try_to_lock);if(!guard.owns_lock())return false;withdraw_=true;rebind_=false;++revision_;SecureZeroMemory(&desired_,sizeof(desired_));outgoing_.Clear();incoming_.Clear();queuedFragments_=0;snapshot_={};snapshot_.state=State::Stopped;wake_.notify_one();return true;}
};
}
