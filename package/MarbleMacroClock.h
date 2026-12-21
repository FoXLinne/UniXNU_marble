// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Cape CAM_CC_MCLK0, TCXO 19.2 MHz, divider 1. No PLL, IFE or PHY changes.
// The owner holds the parent rails and GCC clocks for the entire transaction.
namespace MarbleMacroClock {
constexpr unsigned domain=0x131dc,command=0x15000,config=0x15004,branch=0x15018;
constexpr uint32_t on=1u<<31,mask=0x371f;
template<class IO> class Clock {
    IO &io;
    uint32_t gd=0,cfg=0,cb=0,pin=0;
    bool domainChanged=false,cfgChanged=false,branchChanged=false,pinChanged=false;
    bool wait(unsigned reg,uint32_t bits,uint32_t expected) {
        for(unsigned i=0;i<500;++i){
            if ((io.read(reg)&bits)==expected) return true;
            io.delayUs(1);
        }
        return false;
    }
    bool apply(uint32_t value) {
        io.write(config,value);
        if ((io.read(config)&mask)!=(value&mask)) return false;
        io.write(command,io.read(command)|1);
        return wait(command,1,0);
    }
public:
    explicit Clock(IO &i):io(i){}
    Clock(const Clock &)=delete;
    bool enable() {
        if (domainChanged || cfgChanged || !io.parentsReady()) return false;
        pin=io.mclkPin();
        if (pin&0x123c) return false;
        gd=io.read(domain);
        if (gd&2) return false; // HW_CONTROL, owned elsewhere
        if (gd&1) {
            if (gd&on) return false;
            domainChanged=true;
            io.write(domain,gd&~1u);
            io.delayUs(1);
        }
        if (!wait(domain,on|1,on)) return false;
        cb=io.read(branch);cfg=io.read(config);
        if ((cb&1) || !(cb&on) || (io.read(command)&1)) return false;
        cfgChanged=true;
        if(!apply((cfg&~mask)|1u)) return false;
        branchChanged=true;io.write(branch,cb|1);
        if(!wait(branch,on|1,1)) return false;
        pinChanged=true;io.setMclkPin((pin&~0x3ffu)|0x44);
        return (io.mclkPin()&0x3ff)==0x44;
    }
    bool restore() {
        if (pinChanged) {
            io.setMclkPin(pin);
            if (io.mclkPin()!=pin) return false;
            pinChanged=false;
        }
        if (branchChanged) {
            io.write(branch,cb);
            if(!wait(branch,on|1,on)) return false;
            branchChanged=false;
        }
        if (cfgChanged) {
            if(!wait(command,1,0) || !apply(cfg)) return false;
            cfgChanged=false;
        }
        if (domainChanged) {
            io.write(domain,gd);
            if (!wait(domain,on|1,1)) return false;
            domainChanged=false;
        }
        return true;
    }
};
}
