// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// CCI0 M0/M1 and CCI1 M0, dedicated sensor bus. Only low or high impedance,
// never drive a high level. No access to the SE5/USB pins.
namespace MarbleMacroPins {
template<class TLMM> class Pins {
    TLMM &io;
    unsigned data,clock;
    uint32_t cfg[2]={},latch[2]={};
    bool held=false;
    void drive(unsigned p,bool low) {
        if (held) io.config(p,low?0x203u:3u);
    }
public:
    explicit Pins(TLMM &t,unsigned sda,unsigned scl):io(t),data(sda),clock(scl){}
    Pins(const Pins &)=delete;
    bool claim(){
        if (held || !io.powered() || !((data==114 && clock==115) || (data==110 && clock==111) || (data==112 && clock==113))) return false;
        for(unsigned i=0;i<2;++i) {
            const unsigned p=i?clock:data;
            cfg[i]=io.config(p);latch[i]=io.line(p)&2;
            if (cfg[i]!=1 || io.irqEnabled(p)) return false;
        }
        held=true;
        io.latch(data,0);io.latch(clock,0);
        releaseSda();releaseScl();delayUs(10);
        if (!scl() || !sda() || io.config(data)!=3 || io.config(clock)!=3) {restore();return false;}
        return true;
    }
    bool leasedAndPowered(){return held && io.powered();}
    bool restore(){
        if (!held) return true;
        releaseSda();releaseScl();
        bool ok=true;
        for(unsigned i=0;i<2;++i) {
            const unsigned p=i?clock:data;
            io.latch(p,latch[i]);io.config(p,cfg[i]);
            if (io.config(p)!=cfg[i] || (io.line(p)&2)!=latch[i])ok=false;
        }
        if(ok)held=false;
        return ok;
    }
    void lowSda(){drive(data,true);}
    void lowScl(){drive(clock,true);}
    void releaseSda(){drive(data,false);}
    void releaseScl(){drive(clock,false);}
    bool sda(){return held && (io.line(data)&1);}
    bool scl(){return held && (io.line(clock)&1);}
    void delayUs(unsigned us){io.delayUs(us);}
};
}
