// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_relay_protocol.h"

namespace coop_relay {
enum class RouteOutcome { Handled,WouldBlock,Rejected,Legacy };
struct RouteEndpoint {
    uint32_t ip=0; // Network order. This is the stable logical address, not the relay server.
    uint16_t gamePort=0; // Host order; data and lobby add 1000 and 2000.
    bool Valid()const{return ip&&gamePort>=1024&&gamePort<=63535;}
    bool operator==(const RouteEndpoint& other)const{return ip==other.ip&&gamePort==other.gamePort;}
};
template<class Transport> struct RouteConfig {
    Transport* worker=nullptr;
    uint64_t serial=0;
    uint8_t localPeer=0,members=0;
    std::array<RouteEndpoint,8> endpoints{};
};
struct Unresolved {
    unsigned slot=0;
    uint64_t ticket=0;
    Datagram packet;
};
struct RouteStats {
    uint64_t queued=0,delivered=0,rejected=0,overflow=0,oversized=0,unknown=0;
};

// Game-thread only. Transport has Worker-compatible Status/QueueDatagram/PollDatagram.
// Remove a route before destroying its Worker. This facade never owns its workers.
template<class Transport> class Routes {
    static constexpr unsigned Frozen=7,Count=8,PerChannel=32;
    struct Route {
        RouteConfig<Transport> config;
        uint64_t revision=0,unknownTicket=0;
        bool unknownOffered=false;
        Datagram unknownPacket;
        bool Exists()const{return config.worker&&config.serial;}
    };
    struct Queued {unsigned slot=0;uint64_t revision=0;Datagram packet;};
    enum class Ready { Yes,Waiting,Dead };
    std::array<Route,Count> routes_{};
    struct Retired {Transport* worker=nullptr;uint64_t serial=0;};
    std::array<Retired,Count> retired_{};
    std::array<Ring<Queued,PerChannel>,3> incoming_;
    uint64_t next_=0;
    unsigned cursor_=0,unknownCursor_=0;
    bool active_=false,frozenLobby_=false;
    RouteStats stats_;

    static unsigned Port(const RouteEndpoint& endpoint,unsigned channel){return endpoint.gamePort+(channel-1)*1000;}
    static bool Member(const RouteConfig<Transport>& c,unsigned peer){return peer<8&&peer!=c.localPeer&&(c.members&(1u<<peer));}
    bool Fresh(uint64_t& value){if(next_==UINT64_MAX)return false;value=++next_;return true;}
    static Ready Readiness(const Route& route){
        if(!route.Exists())return Ready::Dead;
        Snapshot state;if(!route.config.worker->Status(state))return Ready::Waiting;
        if(state.serial!=route.config.serial)return Ready::Dead;
        if(state.state==State::Ready)return Ready::Yes;
        return state.state==State::Waiting?Ready::Waiting:Ready::Dead;
    }
    void Purge(unsigned slot){
        for(auto& queue:incoming_){
            const size_t count=queue.Size();
            for(size_t i=0;i<count;++i){const Queued item=*queue.Front();queue.Pop();if(item.slot!=slot)queue.Push(item);}
        }
    }
    static bool ConfigValid(const RouteConfig<Transport>& c,bool bootstrap){
        if(!c.worker||!c.serial||c.localPeer>=8||!(c.members&(1u<<c.localPeer)))return false;
        if(bootstrap&&(c.members!=3||c.localPeer>1))return false;
        unsigned members=0;
        for(unsigned i=0;i<8;++i)if(c.members&(1u<<i)){
            ++members;if(i==c.localPeer)continue;
            if(!c.endpoints[i].ip||(!bootstrap&&!c.endpoints[i].Valid())||(c.endpoints[i].gamePort&&!c.endpoints[i].Valid()))return false;
            for(unsigned j=0;j<i;++j)if(Member(c,j)&&c.endpoints[i].Valid()&&c.endpoints[i]==c.endpoints[j])return false;
        }
        return members>=2;
    }
    bool Same(const Route& route,const RouteConfig<Transport>& c,bool bootstrap)const{
        const auto& old=route.config;
        if(old.worker!=c.worker||old.serial!=c.serial||old.localPeer!=c.localPeer||old.members!=c.members)return false;
        for(unsigned peer=0;peer<8;++peer)if(Member(c,peer)){
            if(old.endpoints[peer].ip!=c.endpoints[peer].ip)return false;
            // Renewal may still carry an unknown port; it cannot erase an established pin.
            if((!bootstrap||c.endpoints[peer].gamePort)&&!(old.endpoints[peer]==c.endpoints[peer]))return false;
        }
        return true;
    }
    bool Install(unsigned slot,const RouteConfig<Transport>& config){
        const bool bootstrap=slot!=Frozen;
        if(!ConfigValid(config,bootstrap))return false;
        auto& route=routes_[slot];
        if(route.Exists()&&route.config.serial==config.serial)return Same(route,config,bootstrap);
        if(!route.Exists()&&retired_[slot].worker==config.worker&&retired_[slot].serial==config.serial)return false;
        // A Worker belongs to one route; otherwise one consumer could steal another's packets.
        for(unsigned i=0;i<Count;++i)if(i!=slot&&routes_[i].Exists()&&routes_[i].config.worker==config.worker)return false;
        // Distinct bootstrap reservations must not claim the same logical source.
        if(bootstrap)for(unsigned i=0;i<Frozen;++i)if(i!=slot&&routes_[i].Exists()){
            const auto& other=routes_[i].config;
            if(config.endpoints[1-config.localPeer].ip==other.endpoints[1-other.localPeer].ip)return false;
        }
        if(!bootstrap)for(unsigned i=0;i<Frozen;++i)if(routes_[i].Exists()){
            const auto& boot=routes_[i].config;const auto& pinned=boot.endpoints[1-boot.localPeer];
            for(unsigned peer=0;peer<8;++peer)if(Member(config,peer)&&config.endpoints[peer].ip==pinned.ip&&
                (!pinned.Valid()||!(config.endpoints[peer]==pinned)))return false;
        }
        uint64_t revision;if(!Fresh(revision))return false;
        Purge(slot);route=Route{};route.config=config;route.revision=revision;
        if(slot==Frozen)frozenLobby_=false;
        return true;
    }
    bool Queue(unsigned slot,const Datagram& packet){
        Queued value;value.slot=slot;value.revision=routes_[slot].revision;value.packet=packet;
        if(!incoming_[packet.channel-1].Push(value)){++stats_.overflow;return false;}
        ++stats_.queued;return true;
    }
    int PeerFor(const Route& route,unsigned channel,uint32_t ip,unsigned port)const{
        if(!route.Exists())return -1;
        for(unsigned peer=0;peer<8;++peer)if(Member(route.config,peer)){
            const auto& endpoint=route.config.endpoints[peer];
            if(endpoint.Valid()&&endpoint.ip==ip&&Port(endpoint,channel)==port)return static_cast<int>(peer);
        }
        return -1;
    }
public:
    bool Active()const{return active_;}
    size_t Pending(unsigned channel)const{return channel>=1&&channel<=3?incoming_[channel-1].Size():0;}
    bool FrozenLobbyCommitted()const{return frozenLobby_;}
    RouteStats Stats()const{return stats_;}
    void SetActive(bool active){
        active_=active;
        if(!active){for(unsigned i=0;i<Count;++i)Remove(i);frozenLobby_=false;}
    }
    bool InstallBootstrap(unsigned slot,const RouteConfig<Transport>& config){return slot<Frozen&&Install(slot,config);}
    bool InstallFrozen(const RouteConfig<Transport>& config){return Install(Frozen,config);}
    void Remove(unsigned slot){
        if(slot>=Count)return;
        if(routes_[slot].Exists())retired_[slot]={routes_[slot].config.worker,routes_[slot].config.serial};
        Purge(slot);routes_[slot]=Route{};
    }
    void RemoveBootstrap(unsigned slot){if(slot<Frozen)Remove(slot);}
    void RemoveFrozen(){Remove(Frozen);}
    // The host commits only after the control service confirms all frozen paths.
    // Until then Launch still travels through the matching bootstrap room.
    bool CommitFrozenLobby(){if(!routes_[Frozen].Exists())return false;frozenLobby_=true;return true;}
    RouteOutcome Send(unsigned channel,uint32_t ip,unsigned channelPort,const void* bytes,size_t size){
        if(!active_)return RouteOutcome::Legacy;
        if(channel<1||channel>3||!ip||!channelPort||channelPort>65535||size>MaxDatagram||(!bytes&&size)){++stats_.rejected;return RouteOutcome::Rejected;}
        unsigned selected=Frozen;int peer=-1;
        if(channel==3&&!frozenLobby_){
            for(unsigned slot=0;slot<Frozen;++slot){const int found=PeerFor(routes_[slot],channel,ip,channelPort);if(found>=0){selected=slot;peer=found;break;}}
        }
        if(peer<0)peer=PeerFor(routes_[Frozen],channel,ip,channelPort);
        if(peer<0){++stats_.rejected;return RouteOutcome::Rejected;}
        auto& route=routes_[selected];
        const auto ready=Readiness(route);
        if(ready==Ready::Dead){++stats_.rejected;return RouteOutcome::Rejected;}
        if(ready!=Ready::Yes)return RouteOutcome::WouldBlock;
        return route.config.worker->QueueDatagram(route.config.serial,static_cast<uint8_t>(peer),static_cast<uint8_t>(channel),bytes,size)?RouteOutcome::Handled:RouteOutcome::WouldBlock;
    }
    unsigned Pump(unsigned budget=64){
        if(!active_)return 0;
        budget=std::min(budget,64u);unsigned consumed=0,empty=0;Datagram packet;
        while(consumed<budget&&empty<Count){
            const unsigned slot=cursor_;cursor_=(cursor_+1)%Count;auto& route=routes_[slot];
            if(Readiness(route)!=Ready::Yes||!route.config.worker->PollDatagram(packet)){++empty;continue;}
            empty=0;++consumed;
            if(packet.serial!=route.config.serial||!Member(route.config,packet.source)||packet.channel<1||packet.channel>3||
               packet.size>MaxDatagram||(slot!=Frozen&&packet.channel!=3)){++stats_.rejected;continue;}
            if(!route.config.endpoints[packet.source].Valid()){
                if(slot==Frozen||route.unknownTicket){++stats_.rejected;continue;}
                if(!Fresh(route.unknownTicket)){++stats_.rejected;continue;}
                route.unknownPacket=packet;route.unknownOffered=false;++stats_.unknown;continue;
            }
            Queue(slot,packet);
        }
        return consumed;
    }
    RouteOutcome Receive(unsigned channel,uint32_t& ip,unsigned& channelPort,void* bytes,size_t capacity,size_t& received){
        received=0;
        if(!active_)return RouteOutcome::Legacy;
        if(channel<1||channel>3||(!bytes&&capacity)){++stats_.rejected;return RouteOutcome::Rejected;}
        auto& queue=incoming_[channel-1];
        const size_t count=queue.Size();
        for(size_t budget=0;budget<count;++budget){
            const Queued* entry=queue.Front();if(!entry)return RouteOutcome::WouldBlock;
            const auto& route=routes_[entry->slot];const auto& packet=entry->packet;
            if(!route.Exists()||entry->revision!=route.revision||packet.serial!=route.config.serial||!Member(route.config,packet.source)){
                queue.Pop();++stats_.rejected;continue;
            }
            const auto ready=Readiness(route);if(ready==Ready::Waiting){const Queued waiting=*entry;queue.Pop();queue.Push(waiting);continue;}
            if(ready!=Ready::Yes){queue.Pop();++stats_.rejected;continue;}
            const auto& endpoint=route.config.endpoints[packet.source];
            if(!endpoint.Valid()){queue.Pop();++stats_.rejected;continue;}
            if(packet.size>capacity){queue.Pop();++stats_.oversized;return RouteOutcome::Rejected;}
            if(packet.size)std::memcpy(bytes,packet.data.data(),packet.size);
            received=packet.size;ip=endpoint.ip;channelPort=Port(endpoint,channel);queue.Pop();++stats_.delivered;
            return RouteOutcome::Handled;
        }
        return RouteOutcome::WouldBlock;
    }
    bool PollUnresolved(Unresolved& out){
        if(!active_)return false;
        for(unsigned i=0;i<Frozen;++i){const unsigned slot=unknownCursor_;unknownCursor_=(unknownCursor_+1)%Frozen;auto& route=routes_[slot];
            if(route.unknownTicket){const auto ready=Readiness(route);if(ready==Ready::Dead){route.unknownTicket=0;++stats_.rejected;continue;}if(ready!=Ready::Yes)continue;}
            if(route.unknownTicket&&!route.unknownOffered){route.unknownOffered=true;out.slot=slot;out.ticket=route.unknownTicket;out.packet=route.unknownPacket;return true;}
        }return false;
    }
    bool AcceptUnresolved(unsigned slot,uint64_t ticket,RouteEndpoint endpoint){
        if(!active_||slot>=Frozen||!ticket||!endpoint.Valid())return false;
        auto& route=routes_[slot];
        if(!route.Exists()||route.unknownTicket!=ticket||!route.unknownOffered||Readiness(route)!=Ready::Yes)return false;
        const auto source=route.unknownPacket.source;
        if(route.config.endpoints[source].ip!=endpoint.ip||route.config.endpoints[source].gamePort)return false;
        if(!Queue(slot,route.unknownPacket))return false;
        route.config.endpoints[source]=endpoint;route.unknownTicket=0;route.unknownOffered=false;return true;
    }
    bool RejectUnresolved(unsigned slot,uint64_t ticket){
        if(slot>=Frozen||!ticket||routes_[slot].unknownTicket!=ticket)return false;
        routes_[slot].unknownTicket=0;routes_[slot].unknownOffered=false;return true;
    }
};
}
