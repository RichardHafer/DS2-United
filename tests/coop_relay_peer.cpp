// Dead Space 2 United by Richard Hafer.
// Test-only stdin control; credentials are never passed on command lines or printed.
#include "../src/coop_relay_client.h"
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
using namespace coop_relay;
bool Unhex(const std::string& text,uint8_t* out,size_t count){
    if(text.size()!=count*2)return false;
    for(size_t i=0;i<count;++i){unsigned value=0;for(unsigned k=0;k<2;++k){char c=text[i*2+k];unsigned digit=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:99;if(digit>15)return false;value=value*16+digit;}out[i]=static_cast<uint8_t>(value);}return true;
}
std::string Hex(const uint8_t* data,size_t count){const char* alphabet="0123456789abcdef";std::string out;out.reserve(count*2);for(size_t i=0;i<count;++i){out+=alphabet[data[i]>>4];out+=alphabet[data[i]&15];}return out;}
int main(){
    auto worker=std::make_unique<Worker>();if(!worker->Start())return 2;
    std::string line;
    while(std::getline(std::cin,line)){
        std::istringstream input(line);std::string command;input>>command;
        if(command=="install"){
            Allocation a;std::string room,secret;unsigned peer,members,channels,port;input>>a.serial>>room>>secret>>peer>>members>>channels>>port>>a.lifetimeMs;
            a.peer=static_cast<uint8_t>(peer);a.members=static_cast<uint8_t>(members);a.channels=static_cast<uint8_t>(channels);a.relay.sin_family=AF_INET;a.relay.sin_addr.s_addr=htonl(INADDR_LOOPBACK);a.relay.sin_port=htons(static_cast<uint16_t>(port));a.bindIp=htonl(INADDR_LOOPBACK);
            const bool ok=Unhex(room,a.room.data(),16)&&Unhex(secret,a.secret.data(),32)&&worker->InstallAllocation(a);SecureZeroMemory(a.secret.data(),32);std::cout<<(ok?"ok":"busy")<<std::endl;
        }else if(command=="status"){
            Snapshot s;if(!worker->Status(s))std::cout<<"busy";else std::cout<<"status "<<unsigned(s.state)<<' '<<s.serial<<' '<<s.localPort<<' '<<s.rejected<<' '<<s.delivered<<' '<<s.rebindings;
            std::cout<<std::endl;
        }else if(command=="send"){
            uint64_t serial;unsigned target,channel;std::string bytes;input>>serial>>target>>channel>>bytes;
            if(bytes=="-")bytes.clear();std::vector<uint8_t> data(bytes.size()/2);
            const bool ok=bytes.size()%2==0&&Unhex(bytes,data.data(),data.size())&&worker->QueueDatagram(serial,static_cast<uint8_t>(target),static_cast<uint8_t>(channel),data.data(),data.size());
            std::cout<<(ok?"ok":"busy")<<std::endl;
        }else if(command=="poll"){
            Datagram d;if(worker->PollDatagram(d))std::cout<<"data "<<d.serial<<' '<<unsigned(d.source)<<' '<<unsigned(d.channel)<<' '<<(d.size?Hex(d.data.data(),d.size):"-");else std::cout<<"empty";std::cout<<std::endl;
        }else if(command=="rebind")std::cout<<(worker->Rebind()?"ok":"busy")<<std::endl;
        else if(command=="withdraw")std::cout<<(worker->Withdraw()?"ok":"busy")<<std::endl;
        else if(command=="quit")break;
        else return 3;
    }
}
