// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleThermalProbe.h"
#include <cassert>
#include <cstdio>
int main() {
    using MarbleThermal::staleDecision;
    assert(staleDecision(500,100,100,false,true,true));
    assert(staleDecision(500,0,100,false,true,true));
    assert(!staleDecision(499,100,100,false,true,true));
    assert(!staleDecision(500,100,100,true,true,true));
    assert(!staleDecision(500,100,100,false,false,true));
    assert(!staleDecision(500,100,100,false,true,false));
    assert(!staleDecision(500,100,0,false,true,true));
    assert(!staleDecision(100,500,100,false,true,true));
    using MarbleThermal::track;
    uint32_t a[8]={};
    track(a,0,100,true,true);track(a,100,0,true,true);track(a,100,120,false,true);
    track(a,100,120,true,true);track(a,100,100,true,true);
    track(a,100,90,true,false);track(a,100,140,true,true);
    const unsigned expected[]={3,4,1,1,2,3,2,100};
    for(unsigned i=0;i<8;++i)assert(a[i]==expected[i]);
    puts("PASS paired EPSS samples, invalid and changing votes, floor readback minimum");
}
