// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleReceiverSurvey.h"
#include <cassert>
#include <cstdio>
int main(){
    using namespace MarbleReceiverSurvey;
    for(unsigned fail=0;fail<=5;++fail){
        unsigned n=0,mode=0;
        uint32_t out[20]={};out[19]=0xbadbeef;
        snapshot(out,[&](unsigned r)->uint32_t {
            ++n;
            assert(r<0x20000 && !(r&3));
            if(r==0x131dc)return (fail==1 || (fail==3 && n>1))?1:0x80000000;
            if(r==0x15018)return fail==2?0x80000000:1;
            if(!r)return fail==4?++mode:fail==5?UINT32_MAX:0x80000005;
            return r;
        });
        assert(out[19]==0xbadbeef && out[0]==(fail?0:marker));
        assert(n==(fail==1?1u:fail==2?2u:20u));
        if(!fail) assert(out[6]==0x1511c && out[16]==0x13028);
    }
    puts("PASS Cape CAMCC read-only survey, unavailable domain, stopped MCLK, unstable clock and bounds");
}
