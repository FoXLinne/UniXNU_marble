#include "../MarbleMacroClock.h"
#include <cassert>
#include <cstdio>
using namespace MarbleMacroClock;
struct Sim {
    bool ready=true;
    unsigned fail=0,writes=0,gd=1,cb=on,cfg=0x6513,cmd=0,pin=1;
    unsigned read(unsigned off){
        if(off==domain) return gd;
        assert(gd&on);
        if(off==branch)return cb;
        if(off==command)return cmd;
        assert(off==config);return cfg;
    }
    void write(unsigned off,unsigned v){
        if (++writes==fail) return;
        if (off==domain) {gd=(v&1)?1:on;return;}
        assert(gd&on);
        if(off==branch)cb=v&1?1:on;
        else if(off==command){assert(v&1);cmd=0;}
        else {assert(off==config);cfg=v;}
    }
    bool parentsReady(){return ready;}
    unsigned mclkPin(){return pin;}
    void setMclkPin(unsigned v){if (++writes!=fail) pin=v;}
    void delayUs(unsigned n){assert(n==1);}
};
int main(){
    for(unsigned f=0;f<=10;++f){
        Sim s;s.fail=f;Clock<Sim> clock(s);
        bool active=clock.enable();
        if(active){assert(s.pin==0x44 && s.cb==1 && (s.cfg&mask)==1 && s.gd==on);}
        else assert(f);
        if(!clock.restore())assert(clock.restore());
        assert(s.pin==1 && s.cb==on && s.cfg==0x6513 && s.gd==1);
    }
    Sim already;already.gd=on;Clock<Sim> owned(already);
    assert(owned.enable() && owned.restore() && already.gd==on);
    for(unsigned i=0;i<4;++i){
        Sim s;s.gd=on;
        if(i==0)s.ready=false;
        if(i==1)s.pin=0x44;
        if(i==2)s.gd|=2;
        if(i==3)s.cb=1;
        Clock<Sim> c(s);assert(!c.enable() && c.restore() && !s.writes);
    }
    puts("PASS Cape MCLK0 XO and pin restore, 10 injected write drops, parent and ownership guards");
}
