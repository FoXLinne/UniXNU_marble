// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleMacroId.h"
#include "../MarbleMacroStandby.h"
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <vector>

// Model each rising clock edge, including START setup and the driver's final
// NACK. Each readback transaction uses a repeated START and a single STOP.
struct Wire {
    bool data=true,clock=true,lease=true;
    unsigned starts=0,stops=0,nack=0,activeStarts=0;
    uint16_t reply=0x02e0;
    std::vector<bool> bits;
    std::vector<std::vector<bool>> history;
    bool leasedAndPowered() const {return lease;}
    unsigned settling=0;
    void delayUs(unsigned us) {if(us==2000 && settling && !--settling)reply=0;}
    void lowScl(){clock=false;}
    void releaseScl(){if(!clock)bits.push_back(data);clock=true;}
    void lowSda(){if(data && clock){++starts;++activeStarts;}data=false;}
    void releaseSda(){
        if(!data && clock){++stops;activeStarts=0;history.push_back(bits);bits.clear();}
        data=true;
    }
    bool scl() const{return clock;}
    bool sda() const{
        const unsigned n=unsigned(bits.size());
        if(n==9 || n==18 || n==27 || n==28) {
            // Edge 27 is the last bit of the read address for combined reads.
            if(n==27 && activeStarts==2)return true;
            return n==nack;
        }
        if(n>=29 && n<=36)return (reply>>(44-n))&1;
        if(n>=38 && n<=45)return (reply>>(45-n))&1;
        return data;
    }
    static uint8_t byte(const std::vector<bool> &v,unsigned at) {
        unsigned x=0;
        for(unsigned i=0;i<8;++i)x=x*2+v.at(i+at);
        return uint8_t(x);
    }
    void reset(unsigned ack=0){starts=stops=activeStarts=0;nack=ack;history.clear();bits.clear();}
};
int main(){
    Wire w;MarbleMacroId::Reader<Wire> r(w);uint16_t id=0;uint8_t value=0;
    assert(!r.writeStandby(0xfe,1) && !r.readByte(0x95,value) && !w.starts);
    assert(r.identify(id) && id==0x02e0);w.reset();
    assert(!r.readByte(0x100,value) && !w.starts);
    assert(!r.writeStandby(0x3e,0x90) && !w.starts);
    assert(r.writeStandby(0xfe,1) && w.starts==1 && w.stops==1);
    const auto &write=w.history.at(0);
    assert(write.size()==28 && Wire::byte(write,0)==0x6e && Wire::byte(write,9)==0xfe && Wire::byte(write,18)==1);
    w.reset();w.reply=0xb000;
    assert(r.readByte(0x96,value) && value==0xb0 && w.starts==2 && w.stops==1);
    const auto &read=w.history.at(0);
    assert(read.size()==38 && read[36] && Wire::byte(read,0)==0x6e && Wire::byte(read,9)==0x96 && Wire::byte(read,19)==0x6f);
    w.reset();assert(r.streamOn() && w.history.size()==3);
    const uint8_t start[][2]={{0xfe,0},{0x17,0x83},{0x3e,0x90}};
    for(unsigned i=0;i<3;++i){
        const auto &tx=w.history.at(i);
        assert(Wire::byte(tx,0)==0x6e && Wire::byte(tx,9)==start[i][0] && Wire::byte(tx,18)==start[i][1]);
    }
    w.reset();w.reply=0;assert(r.streamOff() && w.history.size()==3);
    assert(Wire::byte(w.history.at(1),9)==0x3e && !Wire::byte(w.history.at(1),18));
    w.reset();w.reply=0x9000;w.settling=15;
    assert(r.streamOff() && !w.settling && w.stops==18);
    for(unsigned ack:{9u,18u,27u}) {
        w.reset();w.reply=0x02e0;assert(r.identify(id));w.reset(ack);
        assert(!r.writeStandby(0xfe,1) && w.stops==1);
        assert(!r.writeStandby(0xfe,0) && w.starts==1);
    }
    puts("PASS GC02M1 wire bytes, combined one-byte reads, NACK stops, chip gate, dedicated stream on/off");
}
