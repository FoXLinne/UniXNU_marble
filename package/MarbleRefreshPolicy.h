// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace MarbleRefresh {
// M16T video timing, including the 2400 active rows and sync/back porch.
constexpr unsigned lines(unsigned hz) {return hz==60 ? 4832 : hz==120 ? 2432 : 0;}
constexpr bool transition(unsigned from,unsigned hz) {
    return (from==4832 && hz==120) || (from==2432 && hz==60);
}
struct Policy {
    unsigned previous=0,quiet=0;
    bool warm=false;
    unsigned next(bool on,unsigned current,unsigned requested,unsigned latches,
                  int32_t hottest,int32_t battery,bool valid) {
        const unsigned delta=latches-previous;
        previous=latches;
        if(!on || (current!=60 && current!=120)) {quiet=0;return 0;}
        if(!valid || hottest>=87000 || battery>=4000)warm=true;
        else if(hottest<=80000 && battery<=3800)warm=false;
        if(delta>=8)quiet=0;
        else if(quiet<4)++quiet;
        if(current==120)
            return warm || requested!=120 || quiet>=4 ? 60 : 0;
        return !warm && requested==120 && latches>=12 && delta>=8 ? 120 : 0;
    }
};
}
