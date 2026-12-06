// Dead Space 2 United by Richard Hafer.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include "../src/coop_peers.h"
#include "../src/coop_versus_spawns.h"

namespace wire = coop_versus_spawns;
namespace cat = coop_versus_spawn_catalog;
namespace listener_cat = coop_versus_listener_catalog;
namespace coop_mpmap { enum class Phase { Idle, Leaving, Loading, Arrived, Returning }; }
namespace coop {
namespace mpmap { struct { coop_mpmap::Phase phase=coop_mpmap::Phase::Loading; } visit; }
unsigned machineIndex = 0;
DWORD simulatedNow = 1;
uint32_t base = 0x00400000u;
bool syncOnlyPlayers = true, hostNPCs = false;
SOCKET dataSock = 1;
struct { uint32_t token = 100; } peerReadiness;
struct { coop_peers::Peer peers[coop_peers::kMaxPeers]; } peerTable;
namespace lobby { uint8_t versusMembers = 3; }
struct Boundary {
    bool scope = true, ready = false, bound = true;
    uint64_t match = 0x123400000001ull;
    uint8_t round = 1;
    unsigned map = 5, aborts = 0;
    std::string reason;
} boundary[2];
struct Object {
    std::array<unsigned char, 256> spawner{};
    std::array<unsigned char, 64> attrs{}, target{};
    bool present = true, targetPresent = false, automatic = true, wrongClass = false, deleteOnDone = false;
    unsigned calls = 0, completions = 0;
};
std::array<Object, cat::kCount> worlds[2];
struct HandleEntry { uint32_t object=0, generation=0; };
std::array<HandleEntry, cat::kCount+listener_cat::kCount+2> handleTables[2];
struct ListenerObject {
    std::array<unsigned char,2048> object{};
    std::array<unsigned char,512> attrs{};
    unsigned row=0,calls=0;
    bool present=false,linked=true,wrongClass=false,replace=false,apply=true;
} listener;
std::array<ListenerObject,listener_cat::kCount> residents;
bool residentFixture=false;
uint32_t Address(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }
template<class T> void Put(void* memory, unsigned offset, const T& value) {
    std::memcpy(static_cast<unsigned char*>(memory) + offset, &value, sizeof(value));
}
bool Read(uintptr_t address, void* output, size_t count) {
    if (!address) return false;
    if(address==base+0x1C2168C&&count==4) {
        const uint32_t table=Address(handleTables[machineIndex].data());
        std::memcpy(output,&table,4); return true;
    }
    __try { std::memcpy(output, reinterpret_cast<const void*>(address), count); return true; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
DWORD TestTickCount() { return simulatedNow; }
uint32_t* __fastcall TestBaseHandle(void* self,void*,uint32_t* out) {
    std::memcpy(out,static_cast<unsigned char*>(self)+0x20,4); return out;
}
bool IsHost() { return machineIndex == 0; }
namespace versus {
bool NativeStartContext(uint64_t& match, uint8_t& round, unsigned& map, bool& ready) {
    const auto& b = boundary[machineIndex];
    match = b.match; round = b.round; map = b.map; ready = b.ready;
    return b.scope;
}
bool GameplayReady() { return boundary[machineIndex].ready; }
void AbortMatch(DWORD, const char* reason) { ++boundary[machineIndex].aborts; boundary[machineIndex].reason = reason; }
}
namespace gate {
constexpr uint32_t kRdataLo = 0x16A0000, kRdataHi = 0x1C00000;
unsigned mirroring = 0;
void Event(const char*, ...) {}
bool IsA(uint32_t object, uint32_t, uint32_t hash) {
    if(listener.present&&Address(listener.object.data())==object)
        return !listener.wrongClass&&hash==listener_cat::kRows[listener.row].classHash;
    for (unsigned row = 0; row < cat::kCount; ++row)
        if (Address(worlds[machineIndex][row].target.data()) == object)
            return !worlds[machineIndex][row].wrongClass && hash == cat::kRows[row].classHash;
    return false;
}
unsigned Listeners(uint32_t hash,uint32_t* objects,uint32_t* vtables,unsigned max) {
    if(!max||!listener.present||!listener.linked||listener_cat::kRows[listener.row].hash!=hash)return 0;
    objects[0]=Address(listener.object.data());vtables[0]=base+kRdataLo;return 1;
}
}
namespace mirror {
uint32_t ObjectByGuid(const uint32_t* words) {
    if(residentFixture)for(const auto& resident:residents)
        if(resident.present&&std::memcmp(words,listener_cat::kRows[resident.row].guid.words,16)==0)return Address(resident.object.data());
    if(listener.present&&std::memcmp(words,listener_cat::kRows[listener.row].guid.words,16)==0)return Address(listener.object.data());
    for (unsigned row = 0; row < cat::kCount; ++row) {
        const auto& r = cat::kRows[row]; const auto& o = worlds[machineIndex][row];
        if (r.map != boundary[machineIndex].map) continue;
        if (o.present && std::memcmp(words, r.spawner.words, 16) == 0) return Address(o.spawner.data());
        if (o.targetPresent && std::memcmp(words, r.target.words, 16) == 0) return Address(o.target.data());
    }
    return 0;
}
bool DeliverObjectiveListener(uint32_t hash,uint32_t object) {
    assert(listener.present&&object==Address(listener.object.data()));
    const auto& row=listener_cat::kRows[listener.row];assert(hash==row.hash);++listener.calls;
    if(listener.apply)listener.object[row.state]=row.wanted;
    if(listener.replace){
        uint32_t handle=0;std::memcpy(&handle,listener.object.data()+0x20,4);++handle;
        Put(listener.object.data(),0x20,handle);handleTables[machineIndex][cat::kCount+1].generation=handle;
    }
    return true;
}
}
void NativeCall(unsigned tag, void* self, const void* argument);
namespace safetyhook {
struct InlineHook {
    unsigned tag = 0;
    explicit operator bool() const { return tag != 0; }
    template<class T, class A> T thiscall(void* self, A argument) { NativeCall(tag, self, argument); }
};
}
namespace hook_site {
bool Install(FILE*, const char*, uintptr_t, const unsigned char*, size_t, void*, safetyhook::InlineHook&) { return false; }
}
struct Datagram { unsigned from, to; wire::Packet packet; };
std::deque<Datagram> packets;
bool dropCreated = false, dropApplied = false, duplicateCreated = false;
unsigned appliedPackets = 0;
int TestSendto(SOCKET, const char* data, int length, int, const sockaddr* address, int) {
    assert(length == sizeof(wire::Packet));
    const unsigned recipient = reinterpret_cast<const sockaddr_in*>(address)->sin_addr.s_addr - 1;
    assert(recipient < 2 && recipient != machineIndex);
    wire::Packet packet; std::memcpy(&packet, data, sizeof(packet));
    if (packet.kind == wire::Applied) {
        // An ACK must follow real SpawnDone, not merely handler invocation.
        assert(worlds[machineIndex][packet.row].completions != 0);
        ++appliedPackets;
        if (dropApplied) { dropApplied = false; return length; }
    }
    if (packet.kind == wire::Created && dropCreated) { dropCreated = false; return length; }
    packets.push_back({machineIndex, recipient, packet});
    if (packet.kind == wire::Created && duplicateCreated) packets.push_back(packets.back());
    return length;
}
}
namespace coop {
namespace relay_io {
int Send(unsigned channel, SOCKET s, const char* b, int n, int f, const sockaddr* a, int l) {
    assert(channel == 2); return coop::TestSendto(s,b,n,f,a,l);
}
}
#define GetTickCount TestTickCount
#include "../src/runtime_coop_versus_spawns.inc"
#undef GetTickCount

int ObjectRow(void* self) {
    for (unsigned row = 0; row < cat::kCount; ++row)
        if (self == worlds[machineIndex][row].spawner.data()) return static_cast<int>(row);
    assert(false); return -1;
}
void Complete(unsigned row) {
    auto& o = worlds[machineIndex][row];
    if(o.wrongClass)Put(o.target.data(),0,uint32_t{base+gate::kRdataLo});
    o.targetPresent = true;
    versus_spawns::OnDone(o.spawner.data(), nullptr, o.target.data());
}
void NativeCall(unsigned tag, void* self, const void*) {
    const unsigned row = static_cast<unsigned>(ObjectRow(self));
    auto& o = worlds[machineIndex][row];
    if (tag == 1) {
        ++o.calls;
        assert(IsHost() || gate::mirroring != 0);
        if (o.automatic) Complete(row);
    } else {
        assert(tag == 2);
        ++o.completions;
        if (!versus_spawns::failed && boundary[machineIndex].scope) {
            assert(!versus_spawns::nativePending[row]);
            assert(versus_spawns::book.At(row)->generation != 0);
        }
        if (o.deleteOnDone) o.present = false;
    }
}
struct Runtime {
    wire::Book book;
    versus_spawns::ListenerResidency residency;
    wire::Epoch captureEpoch;
    bool teardownSeen = false, bindingWaiting = false;
    DWORD bindingSince = 0;
    std::array<bool, cat::kCount> deferred{};
    std::array<DWORD, cat::kCount> deferredSince{};
    bool failed = false;
    DWORD failedAt = 0, failedSent = 0;
    int replayRow = -1;
    unsigned completionDepth = 0;
    uint32_t completionHash = 0;
    std::array<bool, cat::kCount> nativePending{}, retrying{};
    std::array<DWORD, cat::kCount> nativeSince{};
    std::array<uint32_t, cat::kCount> nativeHandle{};
} runtime[2];
void Save(unsigned index) {
    auto& r = runtime[index];
    r.book = versus_spawns::book; r.failed = versus_spawns::failed;
    r.residency=versus_spawns::listenerResidency;
    r.captureEpoch = versus_spawns::captureEpoch; r.teardownSeen = versus_spawns::teardownSeen;
    r.bindingWaiting = versus_spawns::bindingWaiting; r.bindingSince = versus_spawns::bindingSince;
    std::copy(std::begin(versus_spawns::deferred), std::end(versus_spawns::deferred), r.deferred.begin());
    std::copy(std::begin(versus_spawns::deferredSince), std::end(versus_spawns::deferredSince), r.deferredSince.begin());
    r.failedAt = versus_spawns::failedAt; r.failedSent = versus_spawns::failedSent;
    r.replayRow = versus_spawns::replayRow; r.completionDepth = versus_spawns::completionDepth; r.completionHash = versus_spawns::completionHash;
    std::copy(std::begin(versus_spawns::nativePending), std::end(versus_spawns::nativePending), r.nativePending.begin());
    std::copy(std::begin(versus_spawns::retrying), std::end(versus_spawns::retrying), r.retrying.begin());
    std::copy(std::begin(versus_spawns::nativeSince), std::end(versus_spawns::nativeSince), r.nativeSince.begin());
    std::copy(std::begin(versus_spawns::nativeHandle), std::end(versus_spawns::nativeHandle), r.nativeHandle.begin());
}
void Load(unsigned index) {
    machineIndex = index; peerReadiness.token = 100 + index; peerTable = {};
    mpmap::visit.phase = !boundary[index].scope ? coop_mpmap::Phase::Returning : boundary[index].ready ? coop_mpmap::Phase::Arrived : coop_mpmap::Phase::Loading;
    auto& peer = peerTable.peers[0]; peer.used = boundary[index].bound;
    peer.machine = peer.expectedMachine = 1 - index; peer.token = 101 - index;
    peer.ip = 2 - index; peer.port = 1234;
    const auto& r = runtime[index];
    versus_spawns::book = r.book; versus_spawns::failed = r.failed;
    versus_spawns::listenerResidency=r.residency;
    versus_spawns::captureEpoch = r.captureEpoch; versus_spawns::teardownSeen = r.teardownSeen;
    versus_spawns::bindingWaiting = r.bindingWaiting; versus_spawns::bindingSince = r.bindingSince;
    std::copy(r.deferred.begin(), r.deferred.end(), versus_spawns::deferred);
    std::copy(r.deferredSince.begin(), r.deferredSince.end(), versus_spawns::deferredSince);
    versus_spawns::failedAt = r.failedAt; versus_spawns::failedSent = r.failedSent;
    versus_spawns::replayRow = r.replayRow; versus_spawns::completionDepth = r.completionDepth; versus_spawns::completionHash = r.completionHash;
    std::copy(r.nativePending.begin(), r.nativePending.end(), versus_spawns::nativePending);
    std::copy(r.retrying.begin(), r.retrying.end(), versus_spawns::retrying);
    std::copy(r.nativeSince.begin(), r.nativeSince.end(), versus_spawns::nativeSince);
    std::copy(r.nativeHandle.begin(), r.nativeHandle.end(), versus_spawns::nativeHandle);
}
unsigned Row(unsigned ordinal = 0) {
    for (unsigned row = 0; row < cat::kCount; ++row)
        if (cat::kRows[row].map == 5 && !ordinal--) return row;
    assert(false); return 0;
}
unsigned RequestRow(uint32_t hash) {
    for(unsigned row=0;row<cat::kCount;++row) if(cat::kRows[row].map==5&&cat::kRows[row].request==hash) return row;
    assert(false); return 0;
}
void Seed(unsigned index) {
    worlds[index] = {};
    handleTables[index] = {};
    for (unsigned row = 0; row < cat::kCount; ++row) {
        auto& o = worlds[index][row]; const auto& r = cat::kRows[row];
        Put(o.spawner.data(),0,base+versus_spawns::kSpawnerVtable);
        Put(o.spawner.data(),0x24,r.spawner); Put(o.spawner.data(),0x0C,Address(o.attrs.data()));
        const uint32_t handle=((row+1)<<19)|1;
        Put(o.spawner.data(),0x20,handle);
        handleTables[index][row+1]={Address(o.spawner.data()),handle};
        Put(o.attrs.data(),0,r.request); Put(o.attrs.data(),0x0C,r.target);
        Put(o.attrs.data(),0x1C,r.maximum); Put(o.attrs.data(),0x20,r.completion);
        Put(o.target.data(),0,coop_versus_native_classes::Vtable(r.classHash)); Put(o.target.data(),0x24,r.target);
    }
}
void Setup() {
    listener={};
    residents={};residentFixture=false;
    runtime[0] = {}; runtime[1] = {}; boundary[0] = {}; boundary[1] = {};
    Seed(0); Seed(1); packets.clear(); simulatedNow = 1;
    dropCreated = dropApplied = duplicateCreated = false; appliedPackets = 0;
    syncOnlyPlayers = true; hostNPCs = false;
    versus_spawns::installed = true; versus_spawns::handlerHook.tag = 1; versus_spawns::doneHook.tag = 2;
    versus_spawns::baseHandleFn=reinterpret_cast<versus_spawns::GetHandleFn>(TestBaseHandle);
    versus_spawns::listenerContracts=true;
    Load(0);
}
void Request(unsigned index, unsigned row) {
    Load(index); const uint32_t message[3] = {cat::kRows[row].request,0,0};
    versus_spawns::OnHandle(worlds[index][row].spawner.data(), nullptr, message); Save(index);
}
void Deliver(Datagram datagram) {
    Load(datagram.to); const auto source = peerTable.peers[0];
    assert(versus_spawns::OnBytes(&datagram.packet,sizeof(datagram.packet),source,datagram.from==0)); Save(datagram.to);
}
void Run(unsigned duration) {
    const DWORD until = simulatedNow + duration;
    for (; simulatedNow < until; simulatedNow += 25) {
        for (unsigned i=0;i<2;++i) { Load(i); versus_spawns::Tick(simulatedNow); Save(i); }
        for (unsigned budget=0;budget<64&&!packets.empty();++budget) {
            auto p = packets.back(); packets.pop_back(); Deliver(p);
        }
    }
}
void Healthy() {
    for(unsigned i=0;i<2;++i) if(runtime[i].failed || boundary[i].aborts)
        std::fprintf(stderr,"endpoint %u failed: %s\n",i,boundary[i].reason.c_str());
    assert(!runtime[0].failed && !runtime[1].failed && !boundary[0].aborts && !boundary[1].aborts);
}
void TestInitialAndLate() {
    Setup(); const unsigned initial=RequestRow(0xFEC28BE1), late=RequestRow(0xFEC28BE3);
    Request(1,initial); assert(worlds[1][initial].calls==0);
    Request(0,initial); assert(worlds[0][initial].completions==1);
    Run(500); Healthy();
    assert(worlds[1][initial].completions==1 && runtime[0].book.Idle());
    boundary[0].ready=boundary[1].ready=true;
    Request(0,late); Run(500); Healthy(); assert(worlds[1][late].completions==1);
    Load(0); assert(versus_spawns::ReadyForRound());
}
void TestNativeCompletionAndLoss() {
    Setup(); const unsigned row=Row(); worlds[1][row].automatic=false;
    dropCreated=dropApplied=duplicateCreated=true;
    Request(0,row); Run(500);
    assert(worlds[1][row].calls==1 && worlds[1][row].completions==0 && appliedPackets==0);
    assert(!runtime[0].book.Idle() && !runtime[1].book.Idle());
    Load(1); Complete(row); Save(1); Run(600); Healthy();
    assert(worlds[1][row].calls==1 && worlds[1][row].completions==1 && runtime[0].book.Idle());
}
void TestMissingSpawner() {
    Setup(); const unsigned row=Row(); worlds[1][row].present=false;
    Request(0,row); Run(15000); Healthy(); assert(!runtime[0].book.Idle() && !worlds[1][row].calls);
    worlds[1][row].present=true; Run(500); Healthy(); assert(worlds[1][row].completions==1);
    Setup(); worlds[1][row].present=false; Request(0,row); Run(30100);
    assert(runtime[0].failed || runtime[1].failed);
}
void TestIncompatibleNativeObjects() {
    Setup(); const unsigned row=Row(); uint32_t invalid=0;
    Put(worlds[1][row].spawner.data(),0,invalid); Request(0,row); Run(300);
    assert(runtime[1].failed && !worlds[1][row].calls);
    Setup(); auto wrong=cat::kRows[row].target; ++wrong.words[3];
    Put(worlds[1][row].attrs.data(),0x0C,wrong); Request(0,row); Run(300);
    assert(runtime[1].failed && !worlds[1][row].calls);
    Setup(); worlds[1][row].wrongClass=true; Request(0,row); Run(300);
    assert(runtime[1].failed && appliedPackets==0);
    Setup(); Put(worlds[1][row].target.data(),0x24,wrong); Request(0,row); Run(300);
    assert(runtime[1].failed && appliedPackets==0);
}
void TestNativeLifetime() {
    Setup(); const unsigned row=Row(); worlds[1][row].deleteOnDone=true;
    dropApplied=true; duplicateCreated=true;
    Request(0,row); Run(600); Healthy();
    assert(!worlds[1][row].present&&worlds[1][row].calls==1&&runtime[0].book.Idle());
    Setup(); boundary[0].ready=boundary[1].ready=true; worlds[0][row].automatic=false;
    Request(0,row); Run(10100);
    assert(runtime[0].failed&&worlds[0][row].calls==1&&worlds[0][row].completions==0&&appliedPackets==0);
}
void TestRoundAndMatchReset() {
    Setup(); const unsigned row=Row(); Request(0,row); Run(500); Healthy();
    ++boundary[0].round; ++boundary[1].round; Seed(0); Seed(1);
    Request(0,row); Run(500); Healthy(); assert(runtime[1].book.Current().round==2 && worlds[1][row].completions==1);
    // Aborted old delivery must not poison a later authorized match after teardown.
    Setup(); worlds[1][row].present=false; Request(0,row); Run(30100);
    assert(runtime[0].failed || runtime[1].failed);
    boundary[0].scope=boundary[1].scope=false; Run(100);
    for(unsigned i=0;i<2;++i) { boundary[i].scope=true; ++boundary[i].match; boundary[i].aborts=0; Seed(i); }
    Run(100); Request(0,row); Run(500); Healthy();
    assert(runtime[1].book.Current().match==boundary[1].match && worlds[1][row].completions==1);
}
void TestDelayedBinding() {
    Setup(); boundary[0].bound=boundary[1].bound=false;
    Request(0,Row()); Request(0,Row()); Request(1,Row());
    Run(2000); Healthy();
    assert(worlds[0][Row()].calls==0&&worlds[1][Row()].calls==0);
    Load(0); assert(!versus_spawns::ReadyForRound());
    boundary[0].bound=boundary[1].bound=true;
    Run(500); Healthy();
    assert(worlds[0][Row()].calls==1&&worlds[1][Row()].completions==1);
    Setup(); boundary[0].bound=boundary[1].bound=false;
    Request(0,Row()); Run(30100); assert(runtime[0].failed&&runtime[1].failed);
}
void TestPendingEpochRefusal() {
    Setup(); const unsigned row=Row(); worlds[0][row].automatic=false;
    Request(0,row); assert(runtime[0].nativePending[row]&&runtime[0].book.Idle());
    ++boundary[0].round; Run(25); assert(runtime[0].failed);
    Setup(); boundary[0].bound=false; Request(0,row);
    assert(runtime[0].deferred[row]);
    ++boundary[0].round; Run(25); assert(runtime[0].failed);
}
void TestWireIdentityAndOldGeneration() {
    Setup(); const unsigned row=Row(); Request(0,row);
    Load(0); versus_spawns::Flush(simulatedNow); Save(0);
    assert(!packets.empty()); auto first=packets.front(); packets.clear();
    auto invalid=first; ++invalid.packet.token; Deliver(invalid);
    invalid=first; ++invalid.packet.target.words[3]; Deliver(invalid);
    invalid=first; ++invalid.packet.match; Deliver(invalid);
    assert(!runtime[1].book.At(row)->waiting&&!worlds[1][row].calls);
    Deliver(first); Run(400); Healthy();
    // Target removal permits a later generation; an old datagram cannot replay it.
    worlds[0][row].targetPresent=worlds[1][row].targetPresent=false;
    Request(0,row); Run(400); Healthy(); assert(runtime[1].book.At(row)->generation==2);
    const unsigned before=appliedPackets; Deliver(first); Run(25); Healthy();
    assert(appliedPackets==before&&worlds[1][row].calls==2);
}
void ReplaceHandle(unsigned index,unsigned row) {
    auto& entry=handleTables[index][row+1]; ++entry.generation;
    Put(worlds[index][row].spawner.data(),0x20,entry.generation);
}
void TestSameGuidHandleReplacement() {
    const unsigned row=Row();
    // Same allocation, same GUID and attributes, but a new Base lifetime.
    Setup(); worlds[1][row].automatic=false; Request(0,row); Run(100);
    assert(worlds[1][row].calls==1&&runtime[1].nativePending[row]);
    ReplaceHandle(1,row); Load(1); Complete(row); Save(1);
    assert(runtime[1].failed&&appliedPackets==0&&runtime[1].book.At(row)->generation==0);

    Setup(); worlds[0][row].automatic=false; Request(0,row);
    const uint32_t retryHash=0x1234ABCD;
    Put(worlds[0][row].spawner.data(),0xD0,retryHash);
    ReplaceHandle(0,row); Load(0);
    const uint32_t message[3]={retryHash,0,0};
    versus_spawns::OnHandle(worlds[0][row].spawner.data(),nullptr,message); Save(0);
    assert(runtime[0].failed&&worlds[0][row].calls==1&&runtime[0].book.At(row)->generation==0);

    // A forged table entry must fail even when object+20 itself is unchanged.
    Setup(); handleTables[0][row+1].generation^=1; Request(0,row);
    assert(runtime[0].failed&&worlds[0][row].calls==0);

    // The pinned lifetime survives a legitimate native queued retry.
    Setup(); worlds[0][row].automatic=false; Request(0,row);
    Put(worlds[0][row].spawner.data(),0xD0,retryHash);
    worlds[0][row].automatic=true; Load(0);
    versus_spawns::OnHandle(worlds[0][row].spawner.data(),nullptr,message); Save(0); Run(400); Healthy();
    assert(worlds[0][row].calls==2&&worlds[0][row].completions==1&&worlds[1][row].completions==1);
}
void SeedListener(unsigned row) {
    Setup();listener.present=true;listener.row=row;
    const auto& r=listener_cat::kRows[row];boundary[0].map=r.map;
    const uint32_t handleIndex=static_cast<uint32_t>(cat::kCount)+1u;
    const uint32_t handle=(handleIndex<<19u)|1u;
    Put(listener.object.data(),0,coop_versus_native_classes::Vtable(r.classHash));Put(listener.object.data(),0x24,r.guid);
    Put(listener.object.data(),0xC,Address(listener.attrs.data()));Put(listener.object.data(),0x20,handle);
    Put(listener.attrs.data(),r.attr,r.hash);listener.object[r.state]=static_cast<unsigned char>(r.wanted^r.mask);
    handleTables[0][cat::kCount+1]={Address(listener.object.data()),handle};
}
void TestExactMixedListeners() {
    for(unsigned row=0;row<listener_cat::kCount;++row){
        SeedListener(row);const auto& r=listener_cat::kRows[row];uint64_t match=0;uint8_t round=0;
        assert(versus_spawns::ListenerEpoch(r.hash,match,round));
        assert(versus_spawns::RestoreListeners(r.hash,match,round)==1&&listener.calls==1);
        assert(versus_spawns::RestoreListeners(r.hash,match,round)==0&&listener.calls==1);
        listener.object[r.state]=static_cast<unsigned char>(r.wanted^r.mask);
        assert(versus_spawns::RestoreListeners(r.hash,match+1,round)==0&&listener.calls==1);
        assert(versus_spawns::RestoreListeners(r.hash,match,round+1)==0&&listener.calls==1);
        assert(versus_spawns::RestoreListeners(r.hash,match,round)==1&&listener.calls==2);
        assert(!versus_spawns::failed);
    }
    SeedListener(0);const auto& r=listener_cat::kRows[0];const auto b=boundary[0];
    listener.linked=false;
    assert(versus_spawns::RestoreListeners(r.hash,b.match,b.round)==0&&!listener.calls&&!versus_spawns::failed);
    listener.linked=true;Put(listener.object.data(),0,uint32_t{base+gate::kRdataLo});
    assert(versus_spawns::RestoreListeners(r.hash,b.match,b.round)==0&&!listener.calls&&versus_spawns::failed);
    SeedListener(0);listener.replace=true;
    assert(versus_spawns::RestoreListeners(r.hash,b.match,b.round)==0&&listener.calls==1&&versus_spawns::failed);
    SeedListener(0);listener.apply=false;
    assert(versus_spawns::RestoreListeners(r.hash,b.match,b.round)==0&&listener.calls==1&&versus_spawns::failed);
    SeedListener(0);handleTables[0][cat::kCount+1].generation^=1;
    assert(versus_spawns::RestoreListeners(r.hash,b.match,b.round)==0&&!listener.calls&&versus_spawns::failed);
    SeedListener(0);Put(listener.attrs.data(),r.attr,r.hash^1);
    assert(versus_spawns::RestoreListeners(r.hash,b.match,b.round)==0&&!listener.calls&&versus_spawns::failed);
}
void TestTargetPrimaryVtables(){
    Setup();
    for(const auto& cls:coop_versus_native_classes::kClasses){
        const uint32_t relocated=cls.vtable+0x100000;
        assert(coop_versus_native_classes::Matches(cls.hash,relocated,0x500000));
        assert(!coop_versus_native_classes::Matches(cls.hash,relocated));
    }
    for(unsigned row=0;row<cat::kCount;++row){
        auto& target=worlds[0][row].target;
        assert(versus_spawns::Target(row,Address(target.data())));
        Put(target.data(),0,uint32_t{base+gate::kRdataLo});
        assert(!versus_spawns::Target(row,Address(target.data())));
    }
}
void TestEveryAuthoredSpawn(){
    for(unsigned row=0;row<cat::kCount;++row){
        Setup();boundary[0].map=boundary[1].map=cat::kRows[row].map;
        Request(0,row);Run(500);Healthy();
        assert(worlds[0][row].completions==1&&worlds[1][row].completions==1);
        assert(runtime[0].book.Idle()&&runtime[1].book.Idle());
    }
}
void SeedResidents(unsigned map){
    residentFixture=true;
    for(unsigned row=0;row<listener_cat::kCount;++row){
        const auto& r=listener_cat::kRows[row];if(r.map!=map)continue;
        auto& object=residents[row];object.row=row;object.present=true;
        const uint32_t index=static_cast<uint32_t>(cat::kCount)+row+1u;
        const uint32_t handle=(index<<19u)|1u;
        Put(object.object.data(),0,coop_versus_native_classes::Vtable(r.classHash));
        Put(object.object.data(),0x24,r.guid);Put(object.object.data(),0xC,Address(object.attrs.data()));
        Put(object.object.data(),0x20,handle);Put(object.attrs.data(),r.attr,r.hash);
        handleTables[0][index]={Address(object.object.data()),handle};
    }
}
void TestListenerResidencyBarrier(){
    for(unsigned map=0;map<7;++map){
        Setup();boundary[0].map=map;Load(0);assert(versus_spawns::Sync());
        assert(versus_spawns::ReadyForRound()==(map>=5));
        SeedResidents(map);simulatedNow+=100;
        assert(versus_spawns::ReadyForRound());
    }
    Setup();boundary[0].map=0;Load(0);assert(versus_spawns::Sync());SeedResidents(0);
    assert(versus_spawns::ReadyForRound());
    auto& object=residents[0];const auto& row=listener_cat::kRows[0];
    const unsigned scans=versus_spawns::listenerResidencyScans;
    FILE* diagnostics=nullptr;assert(tmpfile_s(&diagnostics)==0&&diagnostics);
    versus_spawns::WriteDiagnostics(diagnostics);std::fclose(diagnostics);
    assert(versus_spawns::listenerResidencyScans==scans);
    object.present=false;
    assert(!versus_spawns::ReadyForRound()); // A positive result is never cached.
    object.present=true;assert(!versus_spawns::ReadyForRound());
    simulatedNow+=100;assert(versus_spawns::ReadyForRound());
    Put(object.object.data(),0,uint32_t{base+gate::kRdataLo});
    assert(!versus_spawns::ReadyForRound());
    Put(object.object.data(),0,coop_versus_native_classes::Vtable(row.classHash));simulatedNow+=100;
    assert(versus_spawns::ReadyForRound());
    Put(object.attrs.data(),row.attr,row.hash^1);
    assert(!versus_spawns::ReadyForRound());
    Put(object.attrs.data(),row.attr,row.hash);simulatedNow+=100;assert(versus_spawns::ReadyForRound());
    handleTables[0][cat::kCount+1].generation^=1;assert(!versus_spawns::ReadyForRound());
    handleTables[0][cat::kCount+1].generation^=1;simulatedNow+=100;assert(versus_spawns::ReadyForRound());
    // A round reset must discard the previous scan and accept a new native generation only after it exists.
    boundary[0].round=2;object.present=false;assert(versus_spawns::Sync());
    assert(!versus_spawns::ReadyForRound());
    object.present=true;uint32_t handle=0;Read(Address(object.object.data())+0x20,&handle,4);++handle;
    Put(object.object.data(),0x20,handle);handleTables[0][cat::kCount+1].generation=handle;
    simulatedNow+=100;assert(versus_spawns::ReadyForRound());
    boundary[0].scope=false;mpmap::visit.phase=coop_mpmap::Phase::Returning;
    assert(!versus_spawns::Sync()&&!versus_spawns::listenerResidency.sampled);
    boundary[0].scope=true;++boundary[0].match;boundary[0].round=1;object.present=false;
    assert(versus_spawns::Sync()&&!versus_spawns::ReadyForRound());
    object.present=true;simulatedNow+=100;assert(versus_spawns::ReadyForRound());
    assert(!versus_spawns::failed&&!boundary[0].aborts);
}
}
int main() {
    coop::TestInitialAndLate(); coop::TestNativeCompletionAndLoss(); coop::TestMissingSpawner();
    coop::TestIncompatibleNativeObjects(); coop::TestRoundAndMatchReset(); coop::TestDelayedBinding();
    coop::TestWireIdentityAndOldGeneration(); coop::TestPendingEpochRefusal(); coop::TestNativeLifetime();
    coop::TestSameGuidHandleReplacement();
    coop::TestExactMixedListeners();
    coop::TestTargetPrimaryVtables();
    coop::TestEveryAuthoredSpawn();
    coop::TestListenerResidencyBarrier();
    std::puts("Versus spawn production runtime: native completion, delivery, loading and epoch cases passed");
}
