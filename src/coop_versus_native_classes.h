// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cstdint>
namespace coop_versus_native_classes {
constexpr uint32_t Hash(const char* s){uint32_t h=0;for(;*s;++s)h=h*0x1003Fu+static_cast<unsigned char>((*s>='A'&&*s<='Z')?*s+32:*s);return h;}
struct Class { uint32_t hash,vtable,constructorStore; };
// Retail constructors store these primary Base vtables with C7 06 <vtable>.
constexpr Class kClasses[]={
    {Hash("KeyItem"),0x1B4EAC0,0xDD77D0},
    {Hash("KeyLock"),0x1B43488,0xB9ACD9},
    {Hash("DamageableProp"),0x1B5E678,0xED945B},
    {Hash("UIMPObjectiveIndicator"),0x1B770B8,0x10AFDF9},
    {Hash("ScriptableProp"),0x1B5B268,0xEB63DD},
    {Hash("SimpleOneTimeDoor"),0x1B4C6B0,0xDB7E6D},
    {Hash("Switch"),0x1B5C508,0xEBEDB5},
    {Hash("SimplePressAndHoldSwitch"),0x1B5AC30,0xEACC06},
    {Hash("ProximitySwitch"),0x1B5AE58,0xEAD6C7},
    {Hash("VentMarker"),0x1B8C5F0,0x12F5868},
    {Hash("ObjectiveEntry"),0x1B76CF8,0x10A419C},
};
constexpr uint32_t Vtable(uint32_t hash,uint32_t moduleBase=0x400000){for(const auto& cls:kClasses)if(cls.hash==hash)return moduleBase+(cls.vtable-0x400000);return 0;}
constexpr bool Matches(uint32_t hash,uint32_t vtable,uint32_t moduleBase=0x400000){return vtable&&Vtable(hash,moduleBase)==vtable;}
}
