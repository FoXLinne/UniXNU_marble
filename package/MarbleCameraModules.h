// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace MarbleModules {
struct Mode {
    unsigned slot,phy,mclk,reset,sda,slave,chipReg,chip,width,height;
    const uint8_t *init,*start,*stop,*lanes;
    unsigned initSize,startSize,stopSize,laneSize;
};
#define MODULE_TABLE(n) module##n##init,module##n##start,module##n##stop,module##n##phy, \
    sizeof(module##n##init),sizeof(module##n##start),sizeof(module##n##stop),sizeof(module##n##phy)
#include "MarbleModuleData.inc"
static constexpr Mode modes[]={
    {0,2,102,126,112,0x20,0x300a,0x5664,1920,1080,MODULE_TABLE(0)},
    {1,3,105,127,110,0x20,0,0x3109,2304,1296,MODULE_TABLE(1)},
    {2,0,101,24,110,0x34,0x16,0x355,1640,928,MODULE_TABLE(2)}
};
#undef MODULE_TABLE
template<class Lines> class Sensor : private MarbleMacroId::Reader<Lines> {
    using Wire=MarbleMacroId::Reader<Lines>;
    using Wire::io; using Wire::start; using Wire::finish; using Wire::write;
    using Wire::read; using Wire::lost;
    const Mode &m;
    volatile uint32_t *d;
    bool matched=false;
    bool address(unsigned reg){
        return reg<=0xffff && m.slave<=0xfe && start() && write(uint8_t(m.slave)) && write(uint8_t(reg>>8)) && write(uint8_t(reg));
    }
    bool get(unsigned reg,unsigned n,uint16_t &v){
        if(!io.leasedAndPowered())return false;
        lost=false;
        uint8_t hi=0,lo=0;
        if(!finish(address(reg) && start() && write(uint8_t(m.slave|1)) &&
                   (n==1 || read(hi,false)) && read(lo,true)))return false;
        v=uint16_t(unsigned(hi)*256+lo);
        return true;
    }
    static unsigned word(const uint8_t *p){return p[0]*256u+p[1];}
    bool sequence(const uint8_t *p,unsigned left){
        if(!matched || !io.leasedAndPowered())return false;
        while(left){
            if(left<9)return false;
            const unsigned op=p[0],size=p[1],reg=word(p+2),count=word(p+4),delay=word(p+6);
            if(!size || size>2 || !count || count*size>left-8)return false;
            d[10]=reg;p+=8;left-=8;
            if(op==4){
                if(reg!=5 || count!=1 || size!=1 || !delay)return false;
                uint16_t v=0;
                for(unsigned t=0;;t+=1000){
                    if(!get(reg,1,v))return false;
                    if(v==*p)break;
                    if(t>=delay)return false;
                    io.delayUs(1000);
                }
            }else{
                if((op!=0 || count!=1) && !(op==1 && reg==0x6f12 && size==2))return false;
                lost=false;
                bool ok=address(reg);
                for(unsigned j=0;ok && j<count*size;++j)ok=write(p[j]);
                if(!finish(ok))return false;
                if(delay)io.delayUs(delay);
            }
            p+=count*size;left-=count*size;++d[9];
        }
        return true;
    }
public:
    Sensor(Lines &l,const Mode &mode,volatile uint32_t *log):Wire(l),m(mode),d(log){}
    bool identify(){
        uint16_t v=0;
        if(!get(m.chipReg,2,v))return false;
        d[8]=v;matched=v==m.chip;return matched;
    }
    bool setup(){return sequence(m.init,m.initSize);}
    bool streamOn(){return sequence(m.start,m.startSize);}
    bool streamOff(){
        uint16_t v=0;
        return sequence(m.stop,m.stopSize) && get(0x100,1,v) && !(v&1);
    }
    bool readByte(unsigned reg,uint8_t &v){
        uint16_t x=0;
        if(reg!=0x100 || !get(reg,1,x))return false;
        v=uint8_t(x);return true;
    }
};
}
