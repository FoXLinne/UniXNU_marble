// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleCameraAxi.h"
#include <cassert>
#include <cstdio>
using namespace MarbleCameraAxi;
struct Mock {
    uint32_t v[2]={cold,cold};
    unsigned writes=0,drop=0,readyCalls=0,busy=0;
    bool halted=false;
    bool ready(){return ++readyCalls!=busy;}
    uint32_t &at(unsigned r){assert(r==reg[0] || r==reg[1]);return v[r==reg[1]];}
    uint32_t read(unsigned r){return at(r);}
    void delayUs(unsigned us){assert(us==1);}
    void write(unsigned r,uint32_t x){
        assert((x^at(r))==1);
        if(x&1)assert(r==reg[0] || (v[0]&1));
        else assert(r==reg[1] || !(v[1]&1));
        if(++writes!=drop)at(r)=(x&~status)|((!(x&1)||halted)?status:0);
    }
};
int main(){
    for(unsigned fault=0;fault<=4;++fault)for(unsigned halted=0;halted<2;++halted){
        Mock io;io.drop=fault;io.halted=halted;
        Lease<Mock> lease(io);
        assert(lease.enable()==(fault==0 || fault>=3));
        assert(lease.restore() || lease.restore());
        assert(io.v[0]==cold && io.v[1]==cold && lease.restore());
    }
    for(unsigned i=0;i<2;++i)for(unsigned bit=0;bit<32;++bit){
        Mock io;io.v[i]^=1u<<bit;Lease<Mock> l(io);
        assert(!l.enable() && l.restore() && !io.writes);
    }
    for(unsigned i=1;i<=3;++i){
        Mock io;io.busy=i;Lease<Mock> l(io);
        assert(!l.enable() && l.restore() && io.v[0]==cold && io.v[1]==cold);
    }
    Mock io;Lease<Mock> l(io);assert(l.enable() && !l.enable());
    io.v[1]|=2;assert(!l.restore() && io.writes==2);
    io.v[1]&=~2u;assert(l.restore());
    puts("PASS GCC camera AXI bit ownership, halt-skip, cold checks, reverse release and retry");
}
