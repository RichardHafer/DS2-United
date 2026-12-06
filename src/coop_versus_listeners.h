// Dead Space 2 United by Richard Hafer.
#pragma once
#include "generated_versus_listeners.h"
namespace coop_versus_listeners {
using Record = coop_versus_listener_catalog::Record;
struct Identity { uint32_t object=0, handle=0; };
enum class Result { Absent, Satisfied, Applied, Invalid, NativeFailed, Replaced, StateFailed };
// Resolve and Same validate the complete GUID, class, attributes and Base generation.
template<class Native> Result Restore(const Record& row, Native& native) {
    Identity id;
    const int found=native.Resolve(row,id);
    if(found==0)return Result::Absent;
    if(found<0)return Result::Invalid;
    uint8_t state=0;
    if(!native.State(row,id,state))return Result::Invalid;
    if(coop_versus_listener_catalog::Satisfied(row,state))return Result::Satisfied;
    if(!native.Send(row,id))return Result::NativeFailed;
    if(!native.Same(row,id))return Result::Replaced;
    if(!native.State(row,id,state)||!coop_versus_listener_catalog::Satisfied(row,state))return Result::StateFailed;
    return Result::Applied;
}
}
