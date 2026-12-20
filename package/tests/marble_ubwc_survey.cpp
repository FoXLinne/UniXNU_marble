// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleUbwcSurvey.h"
#include <cassert>
#include <cstdio>
int main() {
    using namespace MarbleUbwcSurvey;
    for(unsigned fault=0;fault<=10;++fault) {
        uint32_t out[11]={};out[0]=out[10]=0x1234;
        unsigned n=0;
        const uint32_t base[]={fault==9?0u:0x40000001u,0x103e,2,fault==10?UINT32_MAX:1u};
        auto read=[&](unsigned r) {
            unsigned index=n<4?n:7-n;
            assert(index<4 && r==offsets[index]);
            return base[index]^(++n==fault?1u:0u);
        };
        assert(observe(out+1,read)==(fault==0));
        assert(out[0]==0x1234 && out[10]==0x1234 && n==8 && out[1]==(fault?0:tag));
    }
    puts("PASS read-only MDSS survey, eight unstable reads, absent decoder and bounded output");
}
