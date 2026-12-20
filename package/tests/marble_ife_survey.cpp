// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleIfeSurvey.h"
#include <initializer_list>
#include <cassert>
#include <cstdio>
int main(){
    using namespace MarbleIfeSurvey;
    unsigned r[0xa00/4]={},d[8]={};
    r[0]=1u<<10;r[8]=(1u<<30)|(1u<<27)|128;r[9]=0x60000060;r[10]=1u<<12;
    r[0x800/4]=valid|0x1801;
    auto rd=[&](unsigned o){assert(o<0xa00 && !(o&3));return r[o/4];};
    observe(d,rd);assert(d[0]==complete && d[5]==128 && d[6]==1 && !d[7]);
    for(unsigned sid:{0x800u,0x820u,0x840u,0x860u,0xc00u,0xc20u,0xc40u,0xc60u}){
        r[0x9fc/4]=valid|sid;observe(d,rd);assert(d[0]==complete && d[7]==1);
    }
    r[0x9fc/4]=valid|(0x100u<<16)|0x900;observe(d,rd);assert(d[7]==1);
    for(unsigned j=0;j<128;++j){
        unsigned calls=0;
        observe(d,[&](unsigned o){return rd(o)^unsigned(o==0x800+4*j && ++calls>1);});
        assert(!d[0]);
    }
    r[8]|=256;observe(d,rd);assert(!d[0]);
    puts("PASS read-only IFE stream membership, foreign masks, 128 changing slots and extended-mode refusal");
}
