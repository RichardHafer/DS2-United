// Dead Space 2 United by Richard Hafer.
#pragma once
#include "generated_versus_spawns.h"
#include "coop_versus_listeners.h"
#include "coop_versus_native_classes.h"
#include "coop_versus_delivery.h"
#include <cstring>
#include <cstdio>
namespace coop_versus_spawns {
namespace cat = coop_versus_spawn_catalog;
using Epoch = coop_versus_delivery::Epoch;
constexpr uint32_t kMagic = 0x4E505356; // VSPN
enum Kind : uint8_t { Created=1, Applied=2, Failed=3 };
#pragma pack(push,1)
struct Packet {
    uint32_t magic=kMagic, version=1, token=0;
    uint64_t match=0;
    uint32_t generation=0, request=0;
    cat::Guid spawner{}, target{};
    uint16_t row=0;
    uint8_t kind=0, machine=0, round=0, map=0, status=0, reserved=0;
};
#pragma pack(pop)
static_assert(sizeof(Packet)==68,"spawn packet size");
inline bool Same(const Packet& a,const Packet& b) {
    return a.match==b.match && a.round==b.round && a.map==b.map && a.row==b.row && a.generation==b.generation &&
        a.request==b.request && a.spawner==b.spawner && a.target==b.target;
}
enum class Accept { New, Pending, Duplicate, Stale, Invalid, Gap, Conflict };
struct Entry {
    uint32_t generation=0, began=0, sent=0, attempts=0;
    uint8_t pending=0;
    bool waiting=false;
    Packet packet{};
};
class Book {
    Epoch epoch_{};
    unsigned map_=7;
    uint8_t members_=0;
    uint32_t tokens_[8]{};
    Entry entries_[cat::kCount]{};
public:
    bool Begin(Epoch epoch,unsigned map,uint8_t members,const uint32_t* tokens) {
        if (!epoch.Valid() || map>=7 || !(members&1u) || !tokens) return false;
        for(unsigned m=0;m<8;++m) if((members&(1u<<m)) && !tokens[m]) return false;
        if(epoch==epoch_) {
            if(map!=map_ || members!=members_) return false;
            for(unsigned m=0;m<8;++m) if((members&(1u<<m)) && tokens[m]!=tokens_[m]) return false;
            return true;
        }
        *this=Book{}; epoch_=epoch; map_=map; members_=members;
        std::memcpy(tokens_,tokens,sizeof(tokens_)); return true;
    }
    Epoch Current() const { return epoch_; }
    unsigned Map() const { return map_; }
    uint8_t Members() const { return members_; }
    uint32_t Token(unsigned machine) const { return machine<8?tokens_[machine]:0; }
    Entry* At(unsigned row) { return row<cat::kCount?&entries_[row]:nullptr; }
    const Entry* At(unsigned row) const { return row<cat::kCount?&entries_[row]:nullptr; }
    bool Valid(const Packet& p,uint32_t sourceToken,unsigned sourceMachine,bool hostEndpoint,bool hosting) const {
        if(p.magic!=kMagic || p.version!=1 || !epoch_.Valid() || p.match!=epoch_.match || p.round!=epoch_.round || p.map!=map_ ||
           sourceMachine>=8 || p.machine!=sourceMachine || p.token!=sourceToken || p.token!=tokens_[sourceMachine] ||
           !(members_&(1u<<sourceMachine)) || p.reserved || p.status>1) return false;
        if(p.kind==Failed) return p.status==1 && (hosting?sourceMachine!=0:sourceMachine==0&&hostEndpoint);
        if(p.row>=cat::kCount || !p.generation || p.kind<Created || p.kind>Applied ||
           (p.kind==Created ? hosting || sourceMachine!=0 || !hostEndpoint || p.status : !hosting || sourceMachine==0)) return false;
        const auto& row=cat::kRows[p.row];
        return row.map==map_ && row.spawner==p.spawner && row.target==p.target && row.request==p.request;
    }
    bool HostCreated(unsigned row,uint32_t now,Packet& out) {
        if(row>=cat::kCount || cat::kRows[row].map!=map_ || !epoch_.Valid()) return false;
        auto& e=entries_[row];
        if(e.waiting || e.pending || e.generation==0xFFFFFFFFu) return false;
        const auto& r=cat::kRows[row];
        Packet p; p.kind=Created; p.token=tokens_[0]; p.match=epoch_.match; p.round=epoch_.round; p.map=static_cast<uint8_t>(map_);
        p.row=static_cast<uint16_t>(row); p.generation=++e.generation; p.request=r.request; p.spawner=r.spawner; p.target=r.target;
        e.packet=p; e.began=now; e.sent=0; e.attempts=0; e.pending=static_cast<uint8_t>(members_&~1u); out=p; return true;
    }
    Accept Receive(const Packet& p,uint32_t now) {
        if(p.row>=cat::kCount) return Accept::Invalid;
        auto& e=entries_[p.row];
        if(p.generation<e.generation || (e.waiting && p.generation<=e.generation)) return Accept::Stale;
        if(e.waiting) return Same(e.packet,p)?Accept::Pending:Accept::Conflict;
        if(p.generation==e.generation && e.generation) return Same(e.packet,p)?Accept::Duplicate:Accept::Conflict;
        if(p.generation!=e.generation+1 || !p.generation) return Accept::Gap;
        e.packet=p; e.began=now; e.waiting=true; return Accept::New;
    }
    bool AppliedHere(unsigned row) {
        auto* e=At(row); if(!e || !e->waiting) return false;
        e->generation=e->packet.generation; e->waiting=false; return true;
    }
    bool Confirm(const Packet& p) {
        auto* e=At(p.row);
        if(!e || p.machine>=8 || !Same(e->packet,p) || !(e->pending&(1u<<p.machine))) return false;
        e->pending=static_cast<uint8_t>(e->pending&~(1u<<p.machine)); return true;
    }
    bool Idle() const { for(const auto& e:entries_) if(e.waiting||e.pending) return false; return true; }
    bool Expired(uint32_t now,uint32_t lifetime=10000) const { for(const auto& e:entries_) if((e.waiting||e.pending)&&now-e.began>=lifetime) return true; return false; }
};
}
namespace coop_peers { struct Peer; }
namespace coop { namespace versus_spawns {
bool Installed(); bool ReadyForRound(); bool Idle();
bool SupportedMap(unsigned map);
bool Install(FILE* log); void Tick(unsigned long now); void WriteDiagnostics(FILE* log);
bool OnBytes(const void* data,int size,const coop_peers::Peer& source,bool hostEndpoint);
bool OwnsScenePropHash(uint32_t hash);
bool LocalCompletion(uint32_t hash);
bool ListenerEpoch(uint32_t hash,uint64_t& match,uint8_t& round);
unsigned RestoreListeners(uint32_t hash,uint64_t match,uint8_t round);
} }
