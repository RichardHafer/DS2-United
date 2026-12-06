// Dead Space 2 United by Richard Hafer.
// Exact object replay; mixed-listener broadcast hashes never become globally safe.
namespace versus_spawns {
namespace wire=coop_versus_spawns;
namespace cat=coop_versus_spawn_catalog;
wire::Book book;
wire::Epoch captureEpoch;
bool teardownSeen=false,bindingWaiting=false;
DWORD bindingSince=0;
bool deferred[cat::kCount]{};
DWORD deferredSince[cat::kCount]{};
safetyhook::InlineHook handlerHook, doneHook;
bool installed=false, failed=false;
DWORD failedAt=0, failedSent=0;
int replayRow=-1;
unsigned completionDepth=0;
uint32_t completionHash=0;
bool nativePending[cat::kCount]{}, retrying[cat::kCount]{};
uint32_t nativeHandle[cat::kCount]{};
DWORD nativeSince[cat::kCount]{};
using GetHandleFn=uint32_t*(__thiscall*)(void*,uint32_t*);
GetHandleFn baseHandleFn=nullptr;
unsigned captured=0, blocked=0, applied=0, duplicate=0, faults=0, refused=0, lines=0;
constexpr uint32_t kSpawnerVtable=0x1759C58, kHandle=0xACB1D0, kDone=0xABA610;
constexpr unsigned char kHandlerBytes[]={0x8B,0x44,0x24,0x04,0x8B,0x00,0x83,0xEC,0x44,0x53,0x55,0x56,0x57,0x8B,0xF9};
constexpr unsigned char kDoneBytes[]={0x83,0xEC,0x18,0x56,0x8B,0xF1,0x57,0x8B,0x7E,0x0C,0x83,0x7F,0x20,0x00};
constexpr unsigned char kLookupBytes[]={0x8B,0x44,0x24,0x0C,0x8B,0x54,0x24,0x08,0x56,0x50,0x52};
constexpr unsigned char kBaseHandleBytes[]={0x8B,0x41,0x20,0x56,0x8D,0x71,0x20,0x8B,0xD0,0x57,0x8B,0x3D,0x8C,0x16,0x02,0x02};
void* P(uint32_t value){return reinterpret_cast<void*>(static_cast<uintptr_t>(value));}
bool HandleOf(uint32_t object,uint32_t& handle){
    if(!baseHandleFn)return false;
    __try{baseHandleFn(P(object),&handle);}
    __except(EXCEPTION_EXECUTE_HANDLER){++faults;return false;}
    uint32_t table=0,target=0,generation=0;
    return Read(base+0x1C2168C,&table,4)&&table&&Read(table+(handle>>19)*8,&target,4)&&target==object&&
        Read(table+(handle>>19)*8+4,&generation,4)&&generation==handle;
}
bool Scope(uint64_t& match,uint8_t& round,unsigned& map){bool ready=false;return versus::NativeStartContext(match,round,map,ready);}
bool Current(){uint64_t id=0;uint8_t round=0;unsigned map=7;return Scope(id,round,map)&&book.Current()==wire::Epoch{id,round}&&book.Map()==map;}
void Fail(const char* reason){
    if(failed)return;
    failed=true;failedAt=GetTickCount();failedSent=0;
    gate::Event("versus spawn ABORT: match=%016llX round=%u reason=%s",book.Current().match,book.Current().round,reason);
    versus::AbortMatch(GetTickCount(),reason);
}
#include "runtime_coop_versus_listeners.inc"
bool Sync(){
    uint64_t id=0;uint8_t round=0;unsigned map=7;
    if(!Scope(id,round,map)){
        if(mpmap::visit.phase==coop_mpmap::Phase::Idle||mpmap::visit.phase==coop_mpmap::Phase::Returning){teardownSeen=true;ResetListenerResidency();}
        return false;
    }
    if(!SupportedMap(map)){Fail("Versus map has no verified native spawn catalog");return false;}
    const wire::Epoch next{id,round};
    const bool changed=!(captureEpoch==next);
    if(changed){
        bool pending=!book.Idle();
        for(unsigned i=0;i<cat::kCount;++i)pending=pending||nativePending[i]||deferred[i];
        if(captureEpoch.Valid()&&(pending||failed)&&!(teardownSeen&&captureEpoch.match!=id)){
            Fail("spawn epoch changed without completed teardown or pending delivery acknowledgement");return false;
        }
        for(unsigned i=0;i<cat::kCount;++i){nativePending[i]=retrying[i]=deferred[i]=false;nativeSince[i]=deferredSince[i]=nativeHandle[i]=0;}
        completionDepth=0;completionHash=0;
        ResetListenerResidency();
        book=wire::Book{};captureEpoch=next;teardownSeen=false;bindingWaiting=true;bindingSince=GetTickCount();failed=false;
    }
    if(failed)return false;
    uint32_t tokens[8]{};if(machineIndex>=8)return false;tokens[machineIndex]=peerReadiness.token;
    for(const auto& peer:peerTable.peers)if(peer.Addressable()&&peer.machine<8&&peer.machine==peer.expectedMachine)tokens[peer.machine]=peer.token;
    bool complete=(lobby::versusMembers&1u)!=0;
    for(unsigned m=0;m<8;++m)if((lobby::versusMembers&(1u<<m))&&!tokens[m])complete=false;
    if(!complete){
        if(!bindingWaiting){bindingWaiting=true;bindingSince=GetTickCount();}
        if(GetTickCount()-bindingSince>=30000)Fail("spawn initial participant binding timed out");
        return false;
    }
    const bool first=!book.Current().Valid();
    if(!book.Begin(next,map,lobby::versusMembers,tokens)){Fail("spawn frozen participant binding changed");return false;}
    bindingWaiting=false;
    if(first)gate::Event("versus spawn epoch: match=%016llX round=%u map=%u members=%02X",id,round,map,book.Members());
    return true;
}
bool Installed(){return installed;}
bool SupportedMap(unsigned map){return map<7;}
bool Idle(){
    uint64_t id=0;uint8_t round=0;unsigned map=7;if(!Scope(id,round,map))return !failed;
    if(!installed||failed||bindingWaiting||!Current()||!book.Idle())return false;
    for(bool pending:nativePending)if(pending)return false;
    for(bool pending:deferred)if(pending)return false;
    return true;
}
bool ReadyForRound(){return installed&&SupportedMap(book.Map())&&(syncOnlyPlayers||hostNPCs)&&Current()&&Idle()&&ListenerResidencyReady();}
void Send(wire::Packet packet,uint8_t recipients){
    if(dataSock==INVALID_SOCKET)return;
    packet.token=peerReadiness.token;packet.machine=static_cast<uint8_t>(machineIndex);
    for(const auto& peer:peerTable.peers){
        if(!peer.Addressable()||peer.machine>=8||peer.expectedMachine!=peer.machine||peer.token!=book.Token(peer.machine)||!(recipients&(1u<<peer.machine)))continue;
        sockaddr_in to{};to.sin_family=AF_INET;to.sin_addr.s_addr=peer.ip;to.sin_port=peer.port;
        relay_io::Send(2, dataSock,reinterpret_cast<const char*>(&packet),sizeof(packet),0,reinterpret_cast<const sockaddr*>(&to),sizeof(to));
    }
}
void Ack(unsigned row){auto* e=book.At(row);if(!e)return;auto p=e->packet;p.kind=wire::Applied;p.status=0;Send(p,1);}
bool OnBytes(const void* data,int size,const coop_peers::Peer& source,bool hostEndpoint){
    if(size!=sizeof(wire::Packet))return false;
    wire::Packet p;std::memcpy(&p,data,sizeof(p));if(p.magic!=wire::kMagic)return false;
    if(!installed||!Sync()||source.machine!=source.expectedMachine||!book.Valid(p,source.token,source.machine,hostEndpoint,IsHost())){++refused;return true;}
    if(p.kind==wire::Failed||p.status){Fail("participant reported native spawn failure");return true;}
    if(p.kind==wire::Applied){book.Confirm(p);return true;}
    const auto result=book.Receive(p,GetTickCount());
    if(result==wire::Accept::Duplicate){++duplicate;Ack(p.row);}
    else if(result!=wire::Accept::New&&result!=wire::Accept::Pending&&result!=wire::Accept::Stale)Fail("spawn generation gap or conflicting replay");
    return true;
}
bool Attrs(const cat::Record& row,uint32_t attrs){
    cat::Guid target{};uint32_t request=0,completion=0;int32_t maximum=0;
    return attrs&&Read(attrs,&request,4)&&request==row.request&&Read(attrs+0x0C,&target,sizeof(target))&&target==row.target&&
        Read(attrs+0x1C,&maximum,4)&&maximum==row.maximum&&Read(attrs+0x20,&completion,4)&&completion==row.completion;
}
// 0 means absent; -1 means present but incompatible. Missing future spawners may wait.
int ResolveSpawner(unsigned row,uint32_t& object){
    const auto& r=cat::kRows[row];object=mirror::ObjectByGuid(r.spawner.words);
    if(!object)return 0;
    uint32_t vt=0,attrs=0;cat::Guid guid{};
    return Read(object,&vt,4)&&vt==base+kSpawnerVtable&&Read(object+0x24,&guid,sizeof(guid))&&guid==r.spawner&&
        Read(object+0x0C,&attrs,4)&&Attrs(r,attrs)?1:-1;
}
bool Target(unsigned row,uint32_t object){
    uint32_t vt=0;cat::Guid guid{};
    return object&&Read(object,&vt,4)&&vt>=base+gate::kRdataLo&&vt<base+gate::kRdataHi&&
        Read(object+0x24,&guid,sizeof(guid))&&guid==cat::kRows[row].target&&coop_versus_native_classes::Matches(cat::kRows[row].classHash,vt,base);
}
int RowOf(uint32_t object){
    cat::Guid guid{};return Read(object+0x24,&guid,sizeof(guid))?cat::Find(book.Map(),guid):-1;
}
bool OwnsScenePropHash(uint32_t hash){
    uint64_t id=0;uint8_t round=0;unsigned map=7;
    if(!installed||!Scope(id,round,map))return false;
    for(const auto& row:cat::kRows)if(row.map==map&&row.request==hash)return true;
    return false;
}
bool LocalCompletion(uint32_t hash){uint64_t id=0;uint8_t round=0;unsigned map=7;return installed&&completionDepth&&hash==completionHash&&Scope(id,round,map);}
void __fastcall OnDone(void* self,void*,void* spawned){
    uint64_t id=0;uint8_t round=0;unsigned map=7;
    if(!installed||!Scope(id,round,map)){doneHook.thiscall<void>(self,spawned);return;}
    if(!Sync()){doneHook.thiscall<void>(self,spawned);return;}
    const uint32_t object=static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self));
    const int row=RowOf(object);
    if(row<0){doneHook.thiscall<void>(self,spawned);return;}
    uint32_t resolved=0,handle=0;
    const uint32_t target=static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spawned));
    if(!nativePending[row]||ResolveSpawner(row,resolved)!=1||resolved!=object||!HandleOf(object,handle)||handle!=nativeHandle[row]||!Target(row,target)||
        mirror::ObjectByGuid(cat::kRows[row].target.words)!=target){
        Fail("tracked FuncSpawn completion has no matching native target or request");doneHook.thiscall<void>(self,spawned);return;
    }
    if(IsHost()){
        wire::Packet p;
        if(!book.HostCreated(static_cast<unsigned>(row),GetTickCount(),p)){Fail("spawn completed before previous generation acknowledgement");doneHook.thiscall<void>(self,spawned);return;}
        ++captured;
    }else{
        if(!book.AppliedHere(static_cast<unsigned>(row))){Fail("unsolicited client spawn completion");doneHook.thiscall<void>(self,spawned);return;}
        ++applied;
    }
    nativePending[row]=false;nativeHandle[row]=0;
    const uint32_t previous=completionHash;completionHash=cat::kRows[row].completion;++completionDepth;
    // SpawnDone can delete the spawner. All identity reads are complete before this call.
    doneHook.thiscall<void>(self,spawned);
    --completionDepth;completionHash=previous;
    if(!IsHost())Ack(static_cast<unsigned>(row));
    if(lines++<160)gate::Event("versus spawn complete: row=%d generation=%u target=%08X guid=%08X-%08X-%08X-%08X host=%d",
        row,book.At(row)->generation,target,cat::kRows[row].target.words[0],cat::kRows[row].target.words[1],
        cat::kRows[row].target.words[2],cat::kRows[row].target.words[3],IsHost()?1:0);
}
void Invoke(void* self,const void* message,bool mirrored){
    if(mirrored)++gate::mirroring;
    __try{handlerHook.thiscall<void>(self,message);}
    __except(EXCEPTION_EXECUTE_HANDLER){++faults;completionDepth=0;completionHash=0;Fail("native FuncSpawn handler exception");}
    if(mirrored)--gate::mirroring;
}
void __fastcall OnHandle(void* self,void*,const void* message){
    uint64_t id=0;uint8_t round=0;unsigned map=7;
    if(!installed||!Scope(id,round,map)){handlerHook.thiscall<void>(self,message);return;}
    const uint32_t object=static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self));cat::Guid guid{};
    if(!Read(object+0x24,&guid,sizeof(guid))){handlerHook.thiscall<void>(self,message);return;}
    const int row=cat::Find(map,guid);
    if(row<0){handlerHook.thiscall<void>(self,message);return;}
    uint32_t hash=0;if(!Read(reinterpret_cast<uintptr_t>(message),&hash,4)){Fail("tracked FuncSpawn message unreadable");return;}
    if(hash!=cat::kRows[row].request&&!nativePending[row]){handlerHook.thiscall<void>(self,message);return;}
    if(!Sync()){
        if(!failed&&IsHost()&&hash==cat::kRows[row].request){
            if(!deferred[row]){deferred[row]=true;deferredSince[row]=GetTickCount();}
        }
        return;
    }
    uint32_t resolved=0;
    if(ResolveSpawner(row,resolved)!=1||resolved!=object){Fail("tracked FuncSpawn native layout disagrees with catalog");return;}
    uint32_t handle=0;
    if(!HandleOf(object,handle)||(nativePending[row]&&handle!=nativeHandle[row])){Fail("FuncSpawn lifetime handle changed or could not be validated");return;}
    if(hash!=cat::kRows[row].request){
        uint32_t queued=0;
        if(nativePending[row]&&Read(object+0xD0,&queued,4)&&hash==queued){
            retrying[row]=true;const int old=replayRow;replayRow=row;Invoke(self,message,!IsHost());replayRow=old;retrying[row]=false;
        }else Invoke(self,message,false);
        return;
    }
    if(!IsHost()&&replayRow!=row){++blocked;return;}
    if(!(syncOnlyPlayers||hostNPCs)){Fail("spawn replication requires non-NPC ghost exclusion");return;}
    if(nativePending[row]&&!retrying[row]){++duplicate;return;}
    const uint32_t existing=mirror::ObjectByGuid(cat::kRows[row].target.words);
    if(existing){
        if(!Target(row,existing)||!book.At(row)->generation)Fail("authored spawn target already exists outside this epoch's spawn history");
        else ++duplicate;
        return;
    }
    int32_t count=0;if(!Read(object+0xC0,&count,4)||count<0){Fail("FuncSpawn count unreadable or invalid");return;}
    if(cat::kRows[row].maximum!=-1&&count>=cat::kRows[row].maximum)return;
    if(!nativePending[row]){nativePending[row]=true;nativeSince[row]=GetTickCount();nativeHandle[row]=handle;}
    Invoke(self,message,!IsHost());
}
void Flush(DWORD now){
    if(failed){
        if(now-failedAt<3000&&(!failedSent||now-failedSent>=150)){
            wire::Packet p;p.kind=wire::Failed;p.status=1;p.match=book.Current().match;p.round=book.Current().round;p.map=static_cast<uint8_t>(book.Map());
            Send(p,IsHost()?static_cast<uint8_t>(book.Members()&~1u):1u);failedSent=now;
        }
        return;
    }
    if(!IsHost())return;
    for(unsigned row=0,budget=0;row<cat::kCount&&budget<8;++row){
        auto* e=book.At(row);
        if(!e->pending||(e->attempts&&now-e->sent<150))continue;
        Send(e->packet,e->pending);e->sent=now;++e->attempts;++budget;
    }
}
void Tick(DWORD now){
    if(failed){Flush(now);if(Current())return;}
    if(!installed||!Sync()){Flush(now);return;}
    const DWORD lifetime=versus::GameplayReady()?10000u:30000u;
    if(book.Expired(now,lifetime)){Fail("native spawn acknowledgement or future spawner timed out");Flush(now);return;}
    for(unsigned row=0,budget=0;row<cat::kCount;++row){
        if(IsHost()&&deferred[row]){
            if(now-deferredSince[row]>=30000){Fail("deferred initial spawn could not resolve after admission");break;}
            uint32_t object=0;const int resolved=ResolveSpawner(row,object);
            if(resolved<0){Fail("deferred spawn resolves to incompatible authored spawner");break;}
            if(!resolved||budget>=8)continue;
            deferred[row]=false;unsigned char raw[12]{};std::memcpy(raw,&cat::kRows[row].request,4);
            OnHandle(P(object),nullptr,raw);++budget;if(failed)break;
        }
        if(nativePending[row]&&now-nativeSince[row]>=lifetime){Fail("native FuncSpawn retry did not complete");break;}
        auto* e=book.At(row);
        if(IsHost()||!e->waiting||nativePending[row]||budget>=8)continue;
        uint32_t object=0;const int resolved=ResolveSpawner(row,object);
        if(resolved<0){Fail("received spawn resolves to incompatible authored spawner");break;}
        if(!resolved)continue;
        unsigned char raw[12]{};std::memcpy(raw,&cat::kRows[row].request,4);
        const int old=replayRow;replayRow=static_cast<int>(row);
        OnHandle(P(object),nullptr,raw);replayRow=old;++budget;
        if(failed)break;
    }
    Flush(now);
}
bool Install(FILE* log){
    if(installed)return true;
    if(base!=0x00400000u)return false;
    if(!CheckListenerContracts(log))return false;
    unsigned char lookup[sizeof(kLookupBytes)]{};
    if(!Read(base+0x376440,lookup,sizeof(lookup))||std::memcmp(lookup,kLookupBytes,sizeof(lookup))){std::fprintf(log,"versus spawn lookup signature mismatch\n");return false;}
    unsigned char handle[sizeof(kBaseHandleBytes)]{};
    if(!Read(base+0x3CF6C0,handle,sizeof(handle))||std::memcmp(handle,kBaseHandleBytes,sizeof(handle))){std::fprintf(log,"versus spawn Base::GetHandle signature mismatch\n");return false;}
    baseHandleFn=reinterpret_cast<GetHandleFn>(base+0x3CF6C0);
    bool ok=hook_site::Install(log,"versus FuncSpawn::HandleEvents",base+kHandle,kHandlerBytes,sizeof(kHandlerBytes),reinterpret_cast<void*>(OnHandle),handlerHook);
    ok=hook_site::Install(log,"versus FuncSpawn::SpawnDone",base+kDone,kDoneBytes,sizeof(kDoneBytes),reinterpret_cast<void*>(OnDone),doneHook)&&ok;
    installed=ok;std::fprintf(log,"versus spawn installed=%d catalog=%u exact object replay; unsupported native layout aborts\n",ok?1:0,static_cast<unsigned>(cat::kCount));
    return ok;
}
void WriteDiagnostics(FILE* log){std::fprintf(log,"versus spawn installed=%d match=%016llX round=%u map=%u ready=%d idle=%d failed=%d capture=%u applied=%u blocked=%u duplicate=%u refused=%u faults=%u\n",
    installed?1:0,book.Current().match,book.Current().round,book.Map(),(installed&&Current()&&Idle()&&ListenerResidencyKnownReady())?1:0,Idle()?1:0,failed?1:0,captured,applied,blocked,duplicate,refused,faults);
    std::fprintf(log,"versus listener contracts=%d catalog=%u applied=%u satisfied=%u absent=%u rejected=%u\n",
        listenerContracts?1:0,static_cast<unsigned>(listener_catalog::kCount),listenerApplied,listenerSatisfied,listenerAbsent,listenerRejected);
    std::fprintf(log,"versus listener residency: match=%016llX round=%u map=%u ready=%d checked=%u first=%u reason=%s scans=%u waits=%u\n",
        listenerResidency.epoch.match,listenerResidency.epoch.round,listenerResidency.map,listenerResidency.ready?1:0,
        listenerResidency.checked,listenerResidency.first,listenerResidency.reason,listenerResidencyScans,listenerResidencyWaits);
}
}
