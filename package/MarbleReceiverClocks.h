// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Cape 400 MHz low-SVS path. PLL0 main / 3 for CPHY_RX, odd / 1 for
// CSI1PHYTIMER, IFE_LITE and IFE_LITE_CSID. No MND fractions in these RCGs.
namespace MarbleReceiverClocks {
struct Root {unsigned cmd,cfg;};
constexpr Root roots[]={{0x1104c,0x105},{0x15104,0x301},{0x13000,0x301},{0x13024,0x301}};
constexpr unsigned gates[]={0x1511c,0x15120,0x13048,0x1303c,0x13044,0x13018,0x13020};
constexpr uint32_t off=1u<<31,update=1,force=2,mask=0x371f;
template<class IO> class Lease {
    IO &io;
    unsigned saved[4]={},branches[7]={},configured=0,enabled=0;
    bool wait(unsigned r,unsigned bits,unsigned expected) {
        for(unsigned i=0;i<200;++i){
            const uint32_t v=io.read(r);
            if(v!=UINT32_MAX && (v&bits)==expected)return true;
            io.delayUs(5);
        }
        return false;
    }
    bool program(unsigned i,uint32_t cfg) {
        const auto r=roots[i].cmd;
        if(!wait(r,update,0))return false;
        io.write(r,force);
        if(!wait(r,off|force|update,force))return false;
        io.write(r+4,cfg);
        if(io.read(r+4)!=cfg)return false;
        io.write(r,force|update);
        if(!wait(r,force|update,force))return false;
        io.write(r,0);
        return wait(r,update|force,0) && io.read(r+4)==cfg;
    }
public:
    explicit Lease(IO &i):io(i){}
    Lease(const Lease&)=delete;
    unsigned rootsHeld() const {return configured;}
    unsigned gatesHeld() const {return enabled;}
    // Root-only trial keeps every downstream branch gated. The caller
    // also checks the shared CPHY peers before any parent change.
    bool enable(bool withBranches=true) {
        if(configured || enabled || !io.exclusive() || !io.receiverReady())return false;
        for(unsigned i=0;i<4;++i) {
            const auto r=roots[i].cmd;
            // The shared CPHY root must also be unused by every other PHY.
            if(io.read(r)!=off)return false;
            saved[i]=io.read(r+4);
            if(saved[i]==UINT32_MAX || (saved[i]&mask))return false;
        }
        for(unsigned i=0;i<7;++i){
            branches[i]=io.read(gates[i]);
            if((branches[i]&(off|1))!=off)return false;
        }
        for(unsigned i=0;i<4;++i){
            configured=i+1;
            if(!program(i,(saved[i]&~mask)|roots[i].cfg))return false;
        }
        if(!withBranches) {
            for(unsigned i=0;i<4;++i)
                if(!wait(roots[i].cmd,off|force|update,off))return false;
            return true;
        }
        for(unsigned i=0;i<7;++i){
            enabled=i+1;
            io.write(gates[i],(branches[i]&~off)|1);
            if(!wait(gates[i],off|1,1))return false;
        }
        for(unsigned i=0;i<4;++i)
            if(!wait(roots[i].cmd,off|update|force,0))return false;
        return true;
    }
    bool restore() {
        if(!configured && !enabled)return true;
        if(!io.exclusive() || !io.receiverReady())return false;
        while(enabled){
            const unsigned i=enabled-1;
            io.write(gates[i],branches[i]&~off);
            if(!wait(gates[i],off|1,off) || io.read(gates[i])!=branches[i])return false;
            --enabled;
        }
        while(configured){
            const unsigned i=configured-1;
            if(!program(i,saved[i]) || !wait(roots[i].cmd,off|force|update,off))return false;
            --configured;
        }
        return true;
    }
};
}
