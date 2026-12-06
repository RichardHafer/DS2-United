// Dead Space 2 United by Richard Hafer.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstring>
#pragma comment(lib,"bcrypt.lib")
#pragma comment(lib,"ws2_32.lib")

namespace coop_relay {
constexpr size_t HeaderBytes=45,TagBytes=32,FragmentBytes=1024,MaxDatagram=8192,MaxWire=1101;
constexpr uint8_t Relay=255;
enum Kind : uint8_t { Hello=1,Challenge=2,Prove=3,Bound=4,Keepalive=5,Data=6,Forward=7,Alive=8 };
enum class State : uint8_t { Idle,Waiting,Ready,Failed,Expired,Stopped };
enum class Failure : uint8_t { None,Crypto,SequenceExhausted,HandshakeTimeout,AllocationExpired,Socket,AllocationConflict };
struct Allocation {
    uint64_t serial=0;
    uint64_t expiresAt=0; // Absolute GetTickCount64 deadline; zero uses lifetimeMs at acceptance.
    std::array<uint8_t,16> room{};
    std::array<uint8_t,32> secret{};
    uint8_t peer=0,members=0,channels=0;
    sockaddr_in relay{};
    uint32_t bindIp=0,lifetimeMs=0;
    bool Valid() const {
        unsigned count=0;for(unsigned i=0;i<8;++i)if(members&(1u<<i))++count;
        return serial&&peer<8&&(members&(1u<<peer))&&count>=2&&channels&&!(channels&~14u)&&
            relay.sin_family==AF_INET&&relay.sin_port&&relay.sin_addr.s_addr&&lifetimeMs&&lifetimeMs<=600000;
    }
    bool SameIdentity(const Allocation& a) const {
        return serial==a.serial&&room==a.room&&secret==a.secret&&peer==a.peer&&members==a.members&&
            relay.sin_addr.s_addr==a.relay.sin_addr.s_addr&&relay.sin_port==a.relay.sin_port&&bindIp==a.bindIp;
    }
};
struct Datagram {
    uint64_t serial=0;
    uint8_t source=0,channel=0;
    uint16_t size=0;
    std::array<uint8_t,MaxDatagram> data{};
};
struct Snapshot {
    uint64_t serial=0;
    State state=State::Idle;
    Failure failure=Failure::None;
    uint16_t localPort=0;
    uint64_t sent=0,received=0,rejected=0,dropped=0,delivered=0,rebindings=0;
};
inline bool Equal(const uint8_t* a,const uint8_t* b,size_t n) {
    unsigned difference=0;for(size_t i=0;i<n;++i)difference|=a[i]^b[i];return difference==0;
}
inline bool Random(void* bytes,size_t size) {
    return BCryptGenRandom(nullptr,static_cast<PUCHAR>(bytes),static_cast<ULONG>(size),BCRYPT_USE_SYSTEM_PREFERRED_RNG)>=0;
}
class Crypto {
    BCRYPT_ALG_HANDLE algorithm_=nullptr;
    uint8_t keys_[2][4][32]{};
public:
    Crypto()=default; Crypto(const Crypto&)=delete;Crypto& operator=(const Crypto&)=delete;
    ~Crypto(){Clear();if(algorithm_)BCryptCloseAlgorithmProvider(algorithm_,0);}
    void Clear(){SecureZeroMemory(keys_,sizeof(keys_));}
    bool Hash(const uint8_t* key,size_t keySize,const uint8_t* bytes,size_t size,uint8_t* out) {
        if(!algorithm_&&BCryptOpenAlgorithmProvider(&algorithm_,BCRYPT_SHA256_ALGORITHM,nullptr,BCRYPT_ALG_HANDLE_HMAC_FLAG)<0)return false;
        BCRYPT_HASH_HANDLE hash=nullptr;
        bool ok=BCryptCreateHash(algorithm_,&hash,nullptr,0,const_cast<PUCHAR>(key),static_cast<ULONG>(keySize),0)>=0;
        if(ok)ok=BCryptHashData(hash,const_cast<PUCHAR>(bytes),static_cast<ULONG>(size),0)>=0;
        if(ok)ok=BCryptFinishHash(hash,out,32,0)>=0;
        if(hash)BCryptDestroyHash(hash);return ok;
    }
    bool Initialize(const uint8_t* secret) {
        for(unsigned direction=0;direction<2;++direction)for(unsigned channel=0;channel<4;++channel){
            const char* text=direction?"United relay v1/down":"United relay v1/up";
            uint8_t context[32]{};const size_t length=std::strlen(text);std::memcpy(context,text,length);context[length]=static_cast<uint8_t>(channel);
            if(!Hash(secret,32,context,length+1,keys_[direction][channel])){Clear();return false;}
        }return true;
    }
    bool Tag(bool down,unsigned channel,const uint8_t* data,size_t size,uint8_t* out) {
        return channel<4&&Hash(keys_[down?1:0][channel],32,data,size,out);
    }
};
inline void Put64(uint8_t* out,uint64_t value){for(int i=7;i>=0;--i){out[i]=static_cast<uint8_t>(value);value>>=8;}}
inline uint64_t Get64(const uint8_t* in){uint64_t value=0;for(unsigned i=0;i<8;++i)value=(value<<8)|in[i];return value;}
struct Frame {
    uint8_t kind=0,channel=0,source=0,target=0,index=0,count=1;
    std::array<uint8_t,16> room{};
    uint64_t sequence=0,message=0;
    uint16_t size=0;
    std::array<uint8_t,FragmentBytes> payload{};
    bool Valid() const {
        if(kind<Hello||kind>Alive||channel>3||(source>=8&&source!=Relay)||(target>=8&&target!=Relay)||
           !sequence||!count||count>8||index>=count||size>FragmentBytes)return false;
        if(kind==Data||kind==Forward)return channel&&message&&source!=Relay&&target!=Relay&&source!=target&&
            (index+1==count||size==FragmentBytes)&&(count==1||size);
        return !channel&&!message&&!index&&count==1;
    }
};
struct Wire { uint16_t size=0;std::array<uint8_t,MaxWire> data{};uint64_t queued=0; };
inline bool Encode(const Frame& f,Crypto& crypto,bool down,Wire& wire) {
    if(!f.Valid())return false;
    auto* p=wire.data.data();std::memcpy(p,"U2RL",4);p[4]=1;p[5]=f.kind;p[6]=f.channel;p[7]=f.source;p[8]=f.target;
    std::memcpy(p+9,f.room.data(),16);Put64(p+25,f.sequence);Put64(p+33,f.message);p[41]=f.index;p[42]=f.count;
    p[43]=static_cast<uint8_t>(f.size>>8);p[44]=static_cast<uint8_t>(f.size);std::memcpy(p+45,f.payload.data(),f.size);
    wire.size=static_cast<uint16_t>(HeaderBytes+f.size+TagBytes);
    return crypto.Tag(down,f.channel,p,HeaderBytes+f.size,p+HeaderBytes+f.size);
}
inline bool Decode(const uint8_t* p,size_t size,Crypto& crypto,bool down,Frame& f) {
    if(size<HeaderBytes+TagBytes||size>MaxWire||std::memcmp(p,"U2RL",4)||p[4]!=1)return false;
    f.kind=p[5];f.channel=p[6];f.source=p[7];f.target=p[8];std::memcpy(f.room.data(),p+9,16);
    f.sequence=Get64(p+25);f.message=Get64(p+33);f.index=p[41];f.count=p[42];f.size=static_cast<uint16_t>((p[43]<<8)|p[44]);
    if(!f.Valid()||size!=HeaderBytes+f.size+TagBytes)return false;
    uint8_t tag[32]{};if(!crypto.Tag(down,f.channel,p,size-32,tag)||!Equal(tag,p+size-32,32))return false;
    std::memcpy(f.payload.data(),p+HeaderBytes,f.size);return true;
}
struct ReplayWindow {
    uint64_t highest=0;
    std::array<uint64_t,4> bits{};
    bool Accept(uint64_t sequence) {
        if(!sequence)return false;
        if(sequence>highest){
            const uint64_t shift=sequence-highest;
            if(shift>=256)bits={};
            else for(int bit=255;bit>=0;--bit){
                const bool set=static_cast<uint64_t>(bit)>=shift&&(bits[(bit-static_cast<unsigned>(shift))/64]&(uint64_t{1}<<((bit-static_cast<unsigned>(shift))%64)));
                const uint64_t mask=uint64_t{1}<<(bit%64);if(set)bits[bit/64]|=mask;else bits[bit/64]&=~mask;
            }
            highest=sequence;bits[0]|=1;return true;
        }
        const uint64_t distance=highest-sequence;if(distance>=256)return false;
        const uint64_t mask=uint64_t{1}<<(distance%64);const size_t slot=static_cast<size_t>(distance/64);if(bits[slot]&mask)return false;
        bits[slot]|=mask;return true;
    }
};
template<class T,size_t N> class Ring {
    std::array<T,N> values_{};size_t head_=0,size_=0;
public:
    size_t Size()const{return size_;}void Clear(){head_=size_=0;}
    T* Front(){return size_?&values_[head_]:nullptr;}
    bool Push(const T& value){if(size_==N)return false;values_[(head_+size_)%N]=value;++size_;return true;}
    void Pop(){if(size_){head_=(head_+1)%N;--size_;}}
};
class Reassembly {
    struct Entry {uint64_t message=0,began=0;uint8_t source=0,channel=0,count=0,mask=0;uint16_t size[8]{};std::array<uint8_t,MaxDatagram> data{};};
    std::array<Entry,32> entries_{};
    ReplayWindow seen_[8][4]{};
    size_t bytes_=0;
    void Erase(Entry& e){for(auto n:e.size)bytes_-=n;e=Entry{};}
public:
    size_t Bytes()const{return bytes_;}
    void Reset(){for(auto& e:entries_)e=Entry{};for(auto& peer:seen_)for(auto& w:peer)w={};bytes_=0;}
    void Expire(uint64_t now){for(auto& e:entries_)if(e.count&&now-e.began>=1000)Erase(e);}
    bool Add(const Frame& f,uint64_t now,Datagram& out) {
        if(f.source>=8||!f.channel||f.channel>3||!f.Valid())return false;
        Expire(now);Entry* entry=nullptr;Entry* empty=nullptr;
        for(auto& e:entries_){if(!e.count){if(!empty)empty=&e;}else if(e.source==f.source&&e.channel==f.channel&&e.message==f.message)entry=&e;}
        if(!entry){
            if(!empty||bytes_+f.size>65536||!seen_[f.source][f.channel].Accept(f.message))return false;
            entry=empty;entry->message=f.message;entry->source=f.source;entry->channel=f.channel;entry->count=f.count;entry->began=now;
        }
        if(entry->count!=f.count||(entry->mask&(1u<<f.index))||bytes_+f.size>65536)return false;
        entry->mask|=static_cast<uint8_t>(1u<<f.index);entry->size[f.index]=f.size;bytes_+=f.size;
        std::memcpy(entry->data.data()+f.index*FragmentBytes,f.payload.data(),f.size);
        if(entry->mask!=((1u<<f.count)-1))return false;
        out.source=f.source;out.channel=f.channel;out.size=0;
        for(unsigned i=0;i<entry->count;++i){std::memcpy(out.data.data()+out.size,entry->data.data()+i*FragmentBytes,entry->size[i]);out.size+=entry->size[i];}
        Erase(*entry);return true;
    }
};
struct Bucket {
    double tokens=0,rate=0,burst=0;uint64_t last=0;
    void Reset(double r,double b,uint64_t now){tokens=burst=b;rate=r;last=now;}
    bool Take(double amount,uint64_t now){tokens=std::min(burst,tokens+static_cast<double>(now-last)*rate/1000);last=now;if(tokens<amount)return false;tokens-=amount;return true;}
};
}
