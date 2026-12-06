// Dead Space 2 United by Richard Hafer.
// Included inside versus_spawns after the validated Base handle helper.
namespace listener_catalog=coop_versus_listener_catalog;
namespace listener_policy=coop_versus_listeners;
unsigned listenerApplied=0,listenerSatisfied=0,listenerAbsent=0,listenerRejected=0,listenerLines=0;
bool listenerContracts=false;
struct ListenerSignature { uint32_t address; unsigned size; unsigned char bytes[12]; };
constexpr ListenerSignature kListenerSignatures[]={
    {0xECF286,8,{0x8B,0x8D,0x94,0x00,0x00,0x00,0x3B,0x0F}},
    {0xECF2A6,6,{0x08,0x9E,0x50,0x02,0x00,0x00}},
    {0xEE1CFF,6,{0x3B,0x83,0x98,0x00,0x00,0x00}},
    {0xEBF5A3,6,{0x88,0x86,0x34,0x02,0x00,0x00}},
    {0xEE2087,3,{0x39,0x4D,0x14}},
    {0xEE20A2,6,{0x08,0x9E,0x50,0x01,0x00,0x00}},
    {0x130534E,6,{0x3B,0x81,0xD4,0x01,0x00,0x00}},
    {0x130535F,7,{0x80,0xA6,0xF0,0x02,0x00,0x00,0xBF}},
    {0x10DB39B,7,{0x3B,0x8C,0x03,0x8C,0x01,0x00,0x00}},
    {0x108AE93,4,{0xC6,0x47,0x79,0x01}},
    {0x10DB24B,6,{0x3B,0x87,0xB0,0x00,0x00,0x00}},
    {0x10DB466,7,{0xC6,0x86,0x50,0x04,0x00,0x00,0x01}},
    {0x10DB18C,6,{0x3B,0x87,0xEC,0x00,0x00,0x00}},
    {0x10DB19C,7,{0xC7,0x46,0x6C,0x03,0x00,0x00,0x00}},
    {0xED9972,6,{0x3B,0x81,0x0C,0x01,0x00,0x00}},
    {0xED9988,10,{0x81,0x8E,0xC0,0x02,0x00,0x00,0x00,0x00,0x04,0x00}},
};
bool CheckListenerContracts(FILE* log){
    listenerContracts=false;
    for(const auto& cls:coop_versus_native_classes::kClasses){
        unsigned char bytes[6]{};uint32_t vtable=0;
        if(!Read(base+(cls.constructorStore-0x400000),bytes,sizeof(bytes))){std::fprintf(log,"versus native class constructor unreadable %08X\n",cls.hash);return false;}
        std::memcpy(&vtable,bytes+2,4);
        if(bytes[0]!=0xC7||bytes[1]!=0x06||vtable!=base+(cls.vtable-0x400000)){std::fprintf(log,"versus native class constructor mismatch %08X\n",cls.hash);return false;}
    }
    for(const auto& signature:kListenerSignatures){
        unsigned char bytes[12]{};
        if(!Read(base+(signature.address-0x400000),bytes,signature.size)||std::memcmp(bytes,signature.bytes,signature.size)){
            std::fprintf(log,"versus listener signature mismatch at %08X\n",signature.address);return false;
        }
    }
    listenerContracts=true;return true;
}
bool ListenerEpoch(uint32_t hash,uint64_t& match,uint8_t& round){
    unsigned map=7;
    if(!installed||!listenerContracts||!Scope(match,round,map))return false;
    for(const auto& row:listener_catalog::kRows)if(row.map==map&&row.hash==hash)return true;
    return false;
}
struct ListenerNative {
    int ResolveIdentity(const listener_catalog::Record& row,listener_policy::Identity& id,const char*& reason){
        id.object=mirror::ObjectByGuid(row.guid.words);
        if(!id.object){reason="object absent";return 0;}
        uint32_t vt=0,attrs=0,hash=0;cat::Guid guid{};
        if(!Read(id.object,&vt,4)||!coop_versus_native_classes::Matches(row.classHash,vt,base)){reason="primary class mismatch";return -1;}
        if(!Read(id.object+0x24,&guid,16)||!(guid==row.guid)){reason="native GUID mismatch";return -1;}
        if(!Read(id.object+0xC,&attrs,4)||!attrs||!Read(attrs+row.attr,&hash,4)||hash!=row.hash){reason="authored attribute mismatch";return -1;}
        uint8_t state=0;
        if(!Read(id.object+row.state,&state,1)){reason="native state unreadable";return -1;}
        if(!HandleOf(id.object,id.handle)){reason="Base lifetime mismatch";return -1;}
        reason="resident";return 1;
    }
    int Resolve(const listener_catalog::Record& row,listener_policy::Identity& id){
        const char* reason=nullptr;
        const int resolved=ResolveIdentity(row,id,reason);
        if(resolved!=1)return resolved;
        // A registered descriptor can outlive its subscription in the current world.
        uint32_t objects[128]{},vtables[128]{};
        const unsigned n=gate::Listeners(row.hash,objects,vtables,128);
        if(n==128)return -1;
        for(unsigned i=0;i<n;++i)if(objects[i]==id.object)return 1;
        return 0;
    }
    bool State(const listener_catalog::Record& row,const listener_policy::Identity& id,uint8_t& state){return Read(id.object+row.state,&state,1);}
    bool Send(const listener_catalog::Record& row,const listener_policy::Identity& id){return mirror::DeliverObjectiveListener(row.hash,id.object);}
    bool Same(const listener_catalog::Record& row,const listener_policy::Identity& id){
        listener_policy::Identity current;
        return Resolve(row,current)==1&&current.object==id.object&&current.handle==id.handle;
    }
};
struct ListenerResidency {
    wire::Epoch epoch;
    unsigned map=7,checked=0,first=static_cast<unsigned>(listener_catalog::kCount),logs=0;
    DWORD at=0,loggedAt=0;
    bool sampled=false,ready=false;
    const char* reason="not checked";
};
ListenerResidency listenerResidency;
unsigned listenerResidencyScans=0,listenerResidencyWaits=0;
void ResetListenerResidency(){listenerResidency=ListenerResidency{};}
const char* ListenerClassName(listener_catalog::Kind kind){
    switch(kind){
    case listener_catalog::Kind::Switch:return "Switch";
    case listener_catalog::Kind::Proximity:return "ProximitySwitch";
    case listener_catalog::Kind::Hold:return "SimplePressAndHoldSwitch";
    case listener_catalog::Kind::Vent:return "VentMarker";
    case listener_catalog::Kind::Health:return "DamageableProp";
    default:return "ObjectiveEntry";
    }
}
bool ListenerResidencyKnownReady(){return listenerResidency.sampled&&listenerResidency.ready&&listenerResidency.epoch==book.Current()&&listenerResidency.map==book.Map();}
bool ListenerResidencyReady(){
    uint64_t match=0;uint8_t round=0;unsigned map=7;
    if(!installed||!listenerContracts||!Scope(match,round,map))return false;
    const wire::Epoch epoch{match,round};
    auto& cache=listenerResidency;
    if(!(cache.epoch==epoch)||cache.map!=map){ResetListenerResidency();cache.epoch=epoch;cache.map=map;}
    const DWORD now=GetTickCount();
    // Never return a cached positive to the loading barrier.
    if(cache.sampled&&!cache.ready&&now-cache.at<100)return false;
    const bool wasReady=cache.ready;const unsigned previous=cache.first;const char* priorReason=cache.reason;
    cache.at=now;cache.sampled=true;cache.ready=true;cache.checked=0;
    cache.first=static_cast<unsigned>(listener_catalog::kCount);cache.reason="resident";
    ++listenerResidencyScans;
    ListenerNative native;
    for(unsigned i=0;i<listener_catalog::kCount;++i){
        const auto& row=listener_catalog::kRows[i];if(row.map!=map)continue;
        listener_policy::Identity id;const char* reason=nullptr;
        if(native.ResolveIdentity(row,id,reason)!=1){cache.ready=false;cache.first=i;cache.reason=reason;++listenerResidencyWaits;break;}
        ++cache.checked;
    }
    if(cache.logs<32&&(wasReady!=cache.ready||previous!=cache.first||std::strcmp(priorReason,cache.reason)!=0||!cache.loggedAt||now-cache.loggedAt>=1000)){
        cache.loggedAt=now;++cache.logs;
        if(cache.ready)gate::Event("versus listener residency ready: match=%016llX round=%u map=%u checked=%u",match,round,map,cache.checked);
        else{
            const auto& row=listener_catalog::kRows[cache.first];
            gate::Event("versus listener residency waiting: match=%016llX round=%u map=%u checked=%u class=%s/%08X guid=%08X-%08X-%08X-%08X reason=%s",
                match,round,map,cache.checked,ListenerClassName(row.kind),row.classHash,row.guid.words[0],row.guid.words[1],row.guid.words[2],row.guid.words[3],cache.reason);
        }
    }
    return cache.ready;
}
unsigned RestoreListeners(uint32_t hash,uint64_t match,uint8_t round){
    uint64_t currentMatch=0;uint8_t currentRound=0;unsigned map=7;
    if(!match||!installed||!listenerContracts||failed||!Scope(currentMatch,currentRound,map)||currentMatch!=match||currentRound!=round)return 0;
    unsigned restored=0;
    for(const auto& row:listener_catalog::kRows){
        if(row.map!=map||row.hash!=hash)continue;
        ListenerNative native;
        const auto result=listener_policy::Restore(row,native);
        if(result==listener_policy::Result::Applied){++listenerApplied;++restored;}
        else if(result==listener_policy::Result::Satisfied)++listenerSatisfied;
        else if(result==listener_policy::Result::Absent)++listenerAbsent;
        else ++listenerRejected;
        if(listenerLines++<96)gate::Event("versus listener map=%u hash=%08X guid=%08X-%08X-%08X-%08X result=%u",
            map,hash,row.guid.words[0],row.guid.words[1],row.guid.words[2],row.guid.words[3],static_cast<unsigned>(result));
        if(result!=listener_policy::Result::Applied&&result!=listener_policy::Result::Satisfied&&result!=listener_policy::Result::Absent){
            Fail("authored mixed listener identity or native state validation failed");break;
        }
    }
    return restored;
}
