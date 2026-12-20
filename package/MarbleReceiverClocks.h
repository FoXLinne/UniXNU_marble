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
// Low-SVS fast AHB and CAMNOC AXI use PLL0 even / 6 and / 2.
// Slow AHB is already running. Never reparent or gate the shared root.
constexpr Root fabricRoots[]={{0x10018,0x20b},{0x13194,0x203}};
constexpr unsigned fabricGates[]={0x13164,0x1316c,0x131ac};
constexpr unsigned fabricPeers[]={0x1004c,0x10030,0x13128,0x11048,0x12048,0x12094,
                                    0x100c0,0x100c4,0x100c8,0x100f0,0x13090,0x130d8};
template<class IO, unsigned N=4, unsigned G=7> class Lease {
    const Root (&source)[N];
    const unsigned (&gate)[G];
    IO &io;
    unsigned saved[N]={},branches[G]={},configured=0,enabled=0;
    bool wait(unsigned r,unsigned bits,unsigned expected) {
        for(unsigned i=0;i<200;++i){
            const uint32_t v=io.read(r);
            if(v!=UINT32_MAX && (v&bits)==expected)return true;
            io.delayUs(5);
        }
        return false;
    }
    bool program(unsigned i,uint32_t cfg) {
        const auto r=source[i].cmd;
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
    explicit Lease(IO &i,const Root (&s)[N]=roots,const unsigned (&g)[G]=gates)
        :source(s),gate(g),io(i){}
    Lease(const Lease&)=delete;
    unsigned rootsHeld() const {return configured;}
    unsigned gatesHeld() const {return enabled;}
    // Root-only trial keeps every downstream branch gated. The caller
    // also checks the shared CPHY peers before any parent change.
    bool enable(bool withBranches=true) {
        if(configured || enabled || !io.exclusive() || !io.receiverReady())return false;
        for(unsigned i=0;i<N;++i) {
            const auto r=source[i].cmd;
            // The shared CPHY root must also be unused by every other PHY.
            if(io.read(r)!=off)return false;
            saved[i]=io.read(r+4);
            if(saved[i]==UINT32_MAX || (saved[i]&mask))return false;
        }
        for(unsigned i=0;i<G;++i){
            branches[i]=io.read(gate[i]);
            if((branches[i]&(off|1))!=off)return false;
        }
        for(unsigned i=0;i<N;++i){
            configured=i+1;
            if(!program(i,(saved[i]&~mask)|source[i].cfg))return false;
        }
        if(!withBranches) {
            for(unsigned i=0;i<N;++i)
                if(!wait(source[i].cmd,off|force|update,off))return false;
            return true;
        }
        for(unsigned i=0;i<G;++i){
            enabled=i+1;
            io.write(gate[i],(branches[i]&~off)|1);
            if(!wait(gate[i],off|1,1))return false;
        }
        for(unsigned i=0;i<N;++i)
            if(!wait(source[i].cmd,off|update|force,0))return false;
        return true;
    }
    bool restore() {
        if(!configured && !enabled)return true;
        if(!io.exclusive() || !io.receiverReady())return false;
        while(enabled){
            const unsigned i=enabled-1;
            io.write(gate[i],branches[i]&~off);
            if(!wait(gate[i],off|1,off) || io.read(gate[i])!=branches[i])return false;
            --enabled;
        }
        while(configured){
            const unsigned i=configured-1;
            if(!program(i,saved[i]) || !wait(source[i].cmd,off|force|update,off))return false;
            --configured;
        }
        return true;
    }
};
}
