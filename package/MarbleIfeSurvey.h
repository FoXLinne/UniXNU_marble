// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// IFE and SFE share eight stream IDs. Observe the global stream table only.
// Never select a bank or inspect a client's translation tables in this survey.
namespace MarbleIfeSurvey {
constexpr unsigned id=0x800, mask=0x460, valid=1u<<31;
constexpr uint32_t complete=0x49464501;
template<class Read> void observe(volatile uint32_t *d,Read rd) {
    d[0]=0;
    const uint32_t ctl=rd(0),id0=rd(0x20),id1=rd(0x24),id2=rd(0x28);
    d[1]=ctl;d[2]=id0;d[3]=id1;d[4]=id2;
    const unsigned count=id0&255;
    if(!count || count>128 || !(id0&(1u<<30)) || !(id0&(1u<<27)) ||
       (id0&(1u<<8)) || !(id2&(1u<<12)) || (ctl&1) || !(ctl&(1u<<10)) ||
       ctl==UINT32_MAX || id1==UINT32_MAX || id2==UINT32_MAX)return;
    uint32_t values[128]={};
    for(unsigned i=0;i<count;++i)values[i]=rd(0x800+4*i);
    unsigned used=0,hits=0;
    for(unsigned i=count;i;){
        --i;
        const unsigned v=values[i];
        if(v==UINT32_MAX || rd(0x800+4*i)!=v)return;
        if(!(v&valid))continue;
        ++used;
        if(!((v^id)&0x7fff&~(mask|(v>>16))))++hits;
    }
    if(rd(0)!=ctl || rd(0x20)!=id0 || rd(0x24)!=id1 || rd(0x28)!=id2)return;
    d[5]=count;d[6]=used;d[7]=hits;d[0]=complete;
}
}
