// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleReceiverPll.h"
#include <cassert>
#include <cstdio>
#include <cstring>
using namespace MarbleReceiverPll;
struct Sim {
    uint32_t r[16]={uncalibrated};
    unsigned fail=0,writes=0,starts=0,elapsed=0,level=192;
    bool own=true,idle=true,stuck=false,noLock=false,noCal=false;
    Sim(){r[user/4]=1;}
    bool exclusive(){return own;}
    bool votesReady(unsigned min){return level>=min;}
    bool consumersOff(){return idle;}
    void delayUs(unsigned n){elapsed+=n;}
    uint32_t read(unsigned reg){assert(!(reg&3) && reg<sizeof(r));return r[reg/4];}
    void write(unsigned reg,uint32_t value) {
        assert(own && idle && level>=192);
        if(++writes==fail)return;
        if(reg==mode){
            if(value&output)assert((r[0]&(lock|uncalibrated))==lock && (r[user/4]&7)==7);
            r[0]=(r[0]&(lock|uncalibrated))|(value&(resetN|output));return;
        }
        if(reg==opmode){
            if(value){
                ++starts;
                assert((r[0]&resetN) && !(r[0]&output));
                if(!noLock)r[0]|=lock;
                if(!noCal && !noLock)r[0]&=~uncalibrated;
            }else if(!stuck)r[0]&=~lock;
        }else if(reg!=user)assert(!(r[0]&(output|lock)));
        r[reg/4]=value;
    }
    void restored() {
        assert(!(r[0]&~uncalibrated));
        for(unsigned i=1;i<16;++i)assert(r[i]==unsigned(i==user/4));
    }
};
int main(){
    Sim normal;Pll<Sim> pll(normal);
    assert(pll.enable() && !pll.enable() && normal.starts==2 && normal.r[0]==(lock|5));
    assert(pll.restore() && pll.restore());normal.restored();
    for(unsigned n=1;n<=normal.writes;++n){
        Sim s;s.fail=n;Pll<Sim> p(s);
        if(p.enable())assert(s.r[0]==(lock|5));
        if(!p.restore())assert(p.restore());
        s.restored();
    }
    for(unsigned k=0;k<6;++k) {
        Sim s;Pll<Sim> p(s);
        if(k==0)s.own=false;
        if(k==1)s.level=128;
        if(k==2)s.idle=false;
        if(k==3)s.r[0]=lock;
        if(k==4)s.r[user/4]|=1u<<25;
        if(k==5)s.r[1]=1;
        assert(!p.enable() && p.restore() && !s.writes);
    }
    for(unsigned i=0;i<2;++i){
        Sim s;Pll<Sim> p(s);s.noLock=i==0;s.noCal=i==1;
        assert(!p.enable() && s.elapsed==1510 && p.restore());s.restored();
    }
    Sim warm;warm.r[0]=0;Pll<Sim> p(warm);
    assert(p.enable() && warm.starts==1);
    warm.idle=false;unsigned old=warm.writes;assert(!p.restore() && old==warm.writes);
    warm.idle=true;warm.stuck=true;assert(!p.restore());
    warm.stuck=false;assert(p.restore());warm.restored();
    printf("PASS Cape PLL0 calibration, lock timeout, ownership, restore and %u single-write faults\n",normal.writes);
}
