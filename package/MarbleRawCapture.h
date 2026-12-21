// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// GC02M1, CSIPHY1 -> CSID Lite 680 RDI0 -> IFE Lite WM0.
// CSID and bus offsets are relative to the same Marble register window.
namespace MarbleRaw {
constexpr uint32_t bytes=2400000, iova=0x1000000, arena=0x24c000;
static_assert(arena>=bytes && (arena&16383)==0);
struct Profile {
    unsigned phy=1,stride=2000,rows=1200,rx=2u<<20,mask=0x81,laneBytes=364;
    unsigned frame() const {return stride*rows;}
    unsigned allocation() const {return (frame()+16383u)&~16383u;}
};
constexpr uint32_t magic=0x52415731;
template<class IO> bool idle(IO &io,volatile uint32_t *d) {
    d[8]=io.rd(0);d[9]=io.rd(0x1000);d[10]=io.rd(0x1200);
    d[64]=io.phy(0x1014);d[65]=io.phy(0x1018);d[66]=io.phy(0x1000);
    constexpr unsigned masks[]={0x80,0x90,0xa0,0xf0};
    for(unsigned i=0;i<4;++i){
        d[67+i]=io.rd(masks[i]);
        d[71+i]=io.rd(0x500+i*256);d[75+i]=io.rd(0x1400+i*256);
        d[79+i]=io.rd(0x504+i*256);
    }
    if (d[8]!=0x30000000 || d[9]!=0x20000000 || d[10]!=0x20020000) {d[2]=101;return false;}
    for(unsigned i=0;i<4;++i){
        if((d[71+i]>>31) || (d[75+i]&1) || (d[79+i]&1)){d[2]=110+i;return false;}
        if(d[67+i]==UINT32_MAX){d[2]=120+i;return false;}
    }
    // Hardware reset masks and lane-select bits can be nonzero while powered
    // down. The parent lease has already checked every clock consumer.
    if(d[64]==UINT32_MAX || d[65]==UINT32_MAX || d[66]==UINT32_MAX ||
       ((d[64]&0x7f) && (d[65]&1) && !(d[66]&1))){d[2]=130;return false;}
    return true;
}
template<class IO> void clear(IO &io) {
    io.wr(0x84,io.rd(0x7c)); io.wr(0x94,io.rd(0x8c));
    io.wr(0xa4,io.rd(0x9c)); io.wr(0xf4,io.rd(0xec)); io.wr(0x14,1);
}
template<class IO,class Sensor>
bool run(IO &io,Sensor &sensor,const uint8_t *lanes,volatile uint32_t *d,Profile p={}) {
    const bool triple=p.phy==2;
    const unsigned streamReg=p.phy==1?0x3e:0x100, enabled=p.phy==1?0x90:1;
    bool attempted=false,armed=false;
    constexpr unsigned masks[]={0x80,0x90,0xa0,0xf0};
    for(unsigned i=0;i<4;++i)io.wr(masks[i],0);
    const auto cgc=io.rd(0x1208);
    auto acquire=[&](){
        d[1]=6;
        io.phy(0x1014,0);io.phy(0x1000,1);io.wait(1000);io.phy(0x1000,triple?14:2);if(triple)io.wait(3048);
        for(unsigned i=0;i<p.laneBytes;i+=4) {
            io.phy(lanes[i]+256u*lanes[i+1],lanes[i+2]);
            if(lanes[i+3])io.wait(triple?lanes[i+3]:1000);
        }
        d[11]=io.phy(0x1014);d[12]=io.phy(0x1018);
        if ((d[11]&255)!=p.mask || !(d[12]&1))return;
        d[1]=7;
        clear(io);io.wr(0x80,1);io.wr(0xc,0x11);io.wr(0x10,5);
        for(unsigned i=0;i<400;++i){
            d[13]=io.rd(0x7c);
            if(d[13]&1)break;
            io.wait(50);
        }
        if(!(d[13]&1) || d[13]==UINT32_MAX)return;
        clear(io);io.wr(0x80,0);io.wr(0x90,2);io.wr(0xf0,0x800000);
        d[1]=8;
        // Lite 680 reads both 780 timestamp flags as zero (system54).
        constexpr uint32_t cfg=(0x2bu<<16)|(15u<<12);
        io.wr(0x500,cfg);io.wr(0x510,0x85e0);io.wr(0x54c,0);io.wr(0x548,1);
        io.wr(0x504,0);io.wr(0x500,cfg|0x80000000u);
        io.wr(0x200,p.rx);io.wr(0x204,1);
        d[14]=io.rd(0x500);d[15]=io.rd(0x200);
        if(d[14]!=(cfg|0x80000000u) || d[15]!=p.rx || io.fault()){d[2]=150;return;}
        d[83]=io.rd(0x1228);d[84]=io.rd(0x122c);
        if(d[83] || d[84]) {
            io.wr(0x1220,d[83]);io.wr(0x1224,d[84]);io.wr(0x1230,1);
            if(io.rd(0x1228) || io.rd(0x122c))return;
        }
        d[1]=9;
        // No expanded_memory on Marble. Use byte addresses, no UBWC or prefetch.
        io.wr(0x1208,0x07ffffff);io.wr(0x1404,iova);io.wr(0x1408,p.frame());
        io.wr(0x140c,0xffff);io.wr(0x1414,0xffff);io.wr(0x1418,0);
        io.wr(0x1430,0);io.wr(0x1434,1);io.wr(0x1438,0);io.wr(0x143c,1);
        io.wr(0x1460,0);
        d[16]=io.rd(0x1404);d[17]=io.rd(0x1408);
        if(io.fault())return;
        armed=true;io.wr(0x1400,0x10001);io.wr(0x504,1);io.wr(0x18,0x100010);
        d[18]=io.rd(0x1400);d[19]=io.rd(0x504);
        if(!(d[18]&1) || io.fault()){d[2]=151;return;}
        d[1]=10;attempted=true;
        uint8_t value=0;
        if(!sensor.streamOn()){d[2]=152;return;}
        if(!sensor.readByte(streamReg,value)){d[2]=153;return;}
        d[20]=value;
        // The stock sequence has no readback condition. A command ACK is
        // followed by a bounded wait for independent CSI and DMA evidence.
        d[99]=value;
        if(value!=enabled)d[2]=154;
        d[1]=11;
        for(unsigned n=0;n<1600;++n) {
            if((n==50 || n==400 || n==1100) && value!=enabled) {
                if(!sensor.readByte(streamReg,value)){d[2]=153;return;}
                d[99]|=uint32_t(value)<<(n==50?8:n==400?16:24);
                d[20]=value;
                if(value==enabled)d[2]=0;
            }
            d[21]=n+1;d[22]=io.rd(0x7c);d[23]=io.rd(0x9c);
            d[24]=io.rd(0xec);d[25]=io.rd(0x8c);
            d[26]=io.rd(0x1228);d[27]=io.rd(0x122c);
            if(io.fault() || d[25]==UINT32_MAX) return;
            if(d[25]&2){d[1]=12;return;}
            if(d[26]&1){d[1]=13;return;}
            if(d[25]&1){d[1]=14;return;}
            io.wait(100);
        }
    };
    acquire();
    if(armed){
        constexpr unsigned status[]={0x1470,0x1474,0x1478,0x147c,0x1480,0x1484,0x1488,0x1234,0x1238,0x123c,0x1240,0x1244};
        for(unsigned i=0;i<12;++i)d[85+i]=io.rd(status[i]);
    }
    if(attempted){
        uint8_t value=0;
        if(sensor.readByte(streamReg,value) && value==enabled){d[20]=value;d[2]=0;}
    }
    if(armed) {
        io.wr(0x1400,0);io.wr(0x504,0);io.wr(0x18,0x100010);io.wait(1000);
        if(io.rd(0x1400)&1)d[3]|=2;
    }
    if(attempted && !sensor.streamOff() && !sensor.streamOff())d[3]|=1;
    io.wr(0x500,0);io.wr(0x200,0);io.wr(0x204,0);
    io.wr(0x80,0);io.wr(0x90,0);io.wr(0xf0,0);clear(io);
    io.wr(0x1208,cgc);
    io.phy(0x1014,0);io.phy(0x1018,0);io.phy(0x1000,1);io.wait(1000);
    if((io.phy(0x1014)&255) || (io.rd(0x500)>>31))d[3]|=4;
    for(unsigned i=0;i<4;++i)io.wr(masks[i],d[67+i]);
    return !d[3];
}
inline bool pixels(const uint8_t *p,volatile uint32_t *d,Profile mode={}) {
    unsigned rows=0,tail=0;
    for(unsigned y=0;y<mode.rows;++y) {
        unsigned changed=0;
        for(unsigned x=0;x<mode.stride;++x)changed+=p[y*mode.stride+x]!=0xa5;
        if(changed>mode.stride*3/4)++rows;
    }
    for(unsigned i=mode.frame();i<mode.allocation();++i)tail+=p[i]!=0xa5;
    d[35]=rows;d[36]=tail;
    for(unsigned i=0;i<16;++i){
        auto *q=p+4*i;
        d[40+i]=q[0]|(uint32_t(q[1])<<8)|(uint32_t(q[2])<<16)|(uint32_t(q[3])<<24);
    }
    return rows==mode.rows && !tail;
}
}
