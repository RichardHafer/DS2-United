// Dead Space 2 United by Richard Hafer.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include "coop_zoneobj.h"
namespace gate {
constexpr uint32_t NameHash(const char* s) {
    uint32_t h=0;
    for(;*s;++s){const char c=(*s>='A'&&*s<='Z')?static_cast<char>(*s+32):*s;h=h*0x1003Fu+static_cast<unsigned char>(c);}
    return h;
}
}
unsigned selectedMap=4;
bool experimental=true,zone=false;
namespace gamemode {volatile LONG mode=0;}
namespace mpmap {
struct {unsigned epochs=1;} visit;
bool Arrived(){return true;}
bool Budget(volatile LONG&,int){return false;}
void Event(const char*,...){}
}
namespace zoneobj {
volatile LONG catchUpPlan=-1;
bool OpensMap(LONG){return zone;}
int CurrentMapIndex(char* text,size_t size){std::snprintf(text,size,"%s",coop_zoneobj::kPlans[selectedMap].map);return static_cast<int>(selectedMap);}
}
namespace versus {
bool NativeStartContext(uint64_t& match,uint8_t& round,unsigned& map,bool& ready){match=123;round=1;map=selectedMap;ready=true;return experimental;}
}
struct {unsigned Count()const{return 2;}} peerTable;
#include "objonce_core.inc"
int main(){
    const uint32_t hash=gate::NameHash("spawn_coordinates");
    static_assert(gate::NameHash("spawn_coordinates")==0xA5B355F7u);
    objonce::Refresh();assert(objonce::Is(hash));
    unsigned mutations=0,transmissions=0;
    auto dispatch=[&]{if(objonce::OnLocal(hash))return;if(objonce::Is(hash))++transmissions;++mutations;};
    dispatch();dispatch();assert(mutations==1&&transmissions==1&&!objonce::AllowReplay(hash));
    objonce::Refresh();assert(objonce::Done(hash));
    ++mpmap::visit.epochs;objonce::Refresh();assert(!objonce::Done(hash)&&objonce::AllowReplay(hash));
    assert(objonce::Mark(hash));dispatch();assert(mutations==1&&transmissions==1);
    ++mpmap::visit.epochs;objonce::Refresh();dispatch();assert(mutations==2&&transmissions==2);
    experimental=false;++mpmap::visit.epochs;objonce::Refresh();assert(!objonce::Is(hash));
    assert(objonce::Is(gate::NameHash("obj_1_new")));
    experimental=true;zone=true;++mpmap::visit.epochs;objonce::Refresh();assert(!objonce::Is(hash));
    zone=false;selectedMap=6;++mpmap::visit.epochs;objonce::Refresh();assert(!objonce::Is(hash));
    assert(objonce::Is(gate::NameHash("key_lock_obj1_cables_complete")));
    std::puts("Versus objective production core: Solar dispatch, duplicate, round and mode boundaries passed");
}
