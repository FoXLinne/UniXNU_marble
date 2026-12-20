// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Cape cam_cc_cape_fixup, Lucid OLE. The owner must hold the RPMh
// votes and exclude all downstream
// consumers until restore() succeeds, including across any retry.
namespace MarbleReceiverPll {
constexpr uint32_t lock=1u<<31,uncalibrated=1u<<8,resetN=4,output=1;
constexpr unsigned mode=0,opmode=4,user=0x18;
constexpr unsigned minMxcLevel=192; // SVS_L1 virtual level, never a raw ARC index
struct Setting {unsigned reg; uint32_t value;};
constexpr Setting cape[]={
    {0x10,0x4444003e},{0x14,0x8000},{0x20,0x20485699},{0x24,0x00182261},
    {0x28,0x82aa299c},{user,0x8400},{0x1c,5},{0x30,3},{0x34,0x9000},{0x38,0x34}
};
constexpr unsigned count=sizeof(cape)/sizeof(*cape);
template<class IO> class Pll {
    IO &io;
    uint32_t original[count]={};
    bool held=false;
    unsigned phase=0,last=0,sample=0;
    bool write(unsigned r,uint32_t v) {
        io.write(r,v);
        last=r;sample=io.read(r);return sample==v;
    }
    bool control(uint32_t bits) {
        // Only RESET_N and OUTCTRL are writable here. Preserve unrelated bits.
        io.write(mode,(io.read(mode)&~(resetN|output))|bits);
        last=mode;sample=io.read(mode);return (sample&(resetN|output))==bits;
    }
    bool awaitMode(uint32_t mask,uint32_t wanted) {
        for(unsigned n=0;n<1500;++n){
            const uint32_t value=io.read(mode);
            last=mode;sample=value;
            if(value==UINT32_MAX)return false;
            if((value&mask)==wanted)return true;
            io.delayUs(1);
        }
        return false;
    }
    bool standby() {
        if(!control(io.read(mode)&resetN))return false;
        if(!write(user,io.read(user)&~7u))return false;
        return write(opmode,0) && awaitMode(lock,0);
    }
    bool run() {
        if(!write(opmode,1) || !awaitMode(lock|uncalibrated,lock))return false;
        if(!write(user,0x8407) || !control(resetN|output))return false;
        return (io.read(mode)&(lock|uncalibrated|resetN|output))==(lock|resetN|output);
    }
public:
    unsigned progress() const {return phase;}
    unsigned lastReg() const {return last;}
    unsigned lastValue() const {return sample;}
    explicit Pll(IO &i):io(i){}
    Pll(const Pll&)=delete;
    bool enable() {
        if(held || !io.exclusive() || !io.votesReady(minMxcLevel) || !io.consumersOff())
            return false;
        const uint32_t initial=io.read(mode);
        // Accept only the cold state observed on system43, or its calibrated idle state.
        if((initial&~uncalibrated) || io.read(opmode) || io.read(user)!=1)return false;
        for(unsigned i=0;i<count;++i) {
            original[i]=io.read(cape[i].reg);
            if(original[i]==UINT32_MAX)return false;
        }
        if(io.read(mode)!=initial || !io.consumersOff())return false;
        held=true;phase=1;
        for(unsigned i=0;i<count;++i)
            if(!write(cape[i].reg,cape[i].value))return false;
        phase=2;
        if(!control(resetN))return false;
        io.delayUs(10);
        if(initial&uncalibrated) {
            phase=3;
            if(!run())return false;
            phase=4;
            if(!standby())return false;
        }
        phase=5;
        return run();
    }
    bool restore() {
        if(!held)return true;
        if(!io.exclusive() || !io.votesReady(minMxcLevel) || !io.consumersOff())return false;
        if(!standby() || !control(0))return false;
        for(unsigned i=count;i--;)
            if(!write(cape[i].reg,original[i]))return false;
        if((io.read(mode)&~uncalibrated) || io.read(opmode))return false;
        held=false;
        return true;
    }
};
}
