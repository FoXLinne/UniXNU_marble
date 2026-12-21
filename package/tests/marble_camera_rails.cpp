#include "../MarbleCameraRails.h"
#include <cassert>
#include <cstdio>
#include <cstring>
struct Bus {
    uint8_t raw[0x4800]={},status=0x80;
    unsigned seq=0,fail=0,writes=0;
    bool exclusive=true,parents=true;
    bool exclusiveSE5(){return exclusive;}
    bool pm8008jReady(){return true;}
    bool parentsReady(){return parents;}
    void delayUs(unsigned us){assert(us==650);}
    bool step(){return ++seq!=fail;}
    bool read8(unsigned a,unsigned r,uint8_t &v){
        assert((a==12 && r==0x950) || (a==13 && r>=0x4000 && r<sizeof raw));
        v=raw[r];if ((r&255)==8 && (raw[r+0x3e]&128))v=status;
        return step();
    }
    bool write8(unsigned a,unsigned r,uint8_t v){
        assert((a==12 && r==0x950) || (a==13 && (r==0x4345 || r==0x4346 || r==0x4445 || r==0x4446)));
        ++writes;raw[r]=v;return step();
    }
    bool readLE16(unsigned a,unsigned r,uint16_t &v){
        assert(a==13 && (r==0x4340 || r==0x4440));v=uint16_t(raw[r]|(raw[r+1]<<8));return step();
    }
    bool writeLE16(unsigned a,unsigned r,uint16_t v){
        assert(a==13 && (r==0x4340 || r==0x4440));++writes;raw[r]=v&255;raw[r+1]=v>>8;return step();
    }
};
static bool cycle(Bus &b){
    MarbleCameraRails::Macro<Bus> power(b);
    if(!power.claim())return false;
    bool ok=power.enableLdo(5,1800) && power.enableLdo(4,2800);
    if(ok)assert(b.raw[0x4440]==8 && b.raw[0x4441]==7 && b.raw[0x4340]==240 && b.raw[0x4341]==10);
    bool done=power.release();
    if(!done)assert(power.release());
    return ok && done;
}
int main(){
    Bus base;base.raw[0x4345]=0xa0;base.raw[0x4445]=0x4c;base.raw[0x950]=0x60;
    Bus run=base;assert(cycle(run) && !memcmp(base.raw,run.raw,sizeof base.raw));
    for(unsigned i=1;i<=run.seq;i++){
        Bus b=base;b.fail=i;assert(!cycle(b));assert(!memcmp(base.raw,b.raw,sizeof b.raw));
    }
    for(unsigned i=0;i<7;i++){Bus b=base;b.raw[0x4046+i*256]=128;assert(!cycle(b) && !b.writes);}
    Bus bus=base;bus.exclusive=false;assert(!cycle(bus) && !bus.writes);
    Bus low=base;low.parents=false;assert(!cycle(low) && !low.writes);
    for(unsigned i=0;i<2;i++){Bus b=base;b.status=i?0xa0:0;assert(!cycle(b) && !memcmp(base.raw,b.raw,sizeof b.raw));}
    printf("PASS PM8008J L5/L4, reserved bits, shared-bus exclusion, active rails, OCP, timeout, %u fault points\n",run.seq);
}
