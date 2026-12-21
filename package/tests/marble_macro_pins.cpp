#include "../MarbleMacroPins.h"
#include "../MarbleMacroId.h"
#include <cstdio>
#include <cassert>
struct PinMock {
    unsigned a[2]={1,1},b[2]={2,0},writes=0;
    bool active=true,irq=false,grounded=false;
    unsigned index(unsigned p){assert(p==114 || p==115);return p-114;}
    unsigned config(unsigned p){return a[index(p)];}
    void config(unsigned p,unsigned v){
        assert(v==1 || v==3 || v==0x203);
        if(v&512)assert(!b[index(p)]);
        ++writes;a[index(p)]=v;
    }
    void latch(unsigned p,unsigned v){assert(!(config(p)&512));b[index(p)]=v;++writes;}
    unsigned line(unsigned p){return b[index(p)]|(!grounded && config(p)==3);}
    bool irqEnabled(unsigned p){index(p);return irq;}
    void delayUs(unsigned us){assert(us>0 && us<20);}
    bool powered(){return active;}
};
int main(){
    PinMock m;
    using Bus=MarbleMacroPins::Pins<PinMock>;
    Bus b(m,114,115);
    assert(b.claim() && !b.claim() && b.sda() && b.scl());
    b.lowSda();assert(!b.sda() && b.scl());b.releaseSda();
    b.lowScl();assert(!b.scl() && b.sda());b.releaseScl();
    uint16_t id=0;assert(!MarbleMacroId::Reader<Bus>(b).identify(id));
    assert(b.restore() && b.restore() && m.a[0]==1 && m.a[1]==1 && m.b[0]==2 && !m.b[1]);
    for(unsigned i=0;i<6;++i){
        PinMock t;Bus x(t,i==1?206:114,i==2?114:115);
        if(!i)t.active=false;
        if(i==3)t.irq=true;
        if(i==4)t.a[1]=4;
        if(i==5)t.grounded=true;
        assert(!x.claim() && x.restore() && !x.leasedAndPowered());
        assert(i==5?(t.a[0]==1 && t.a[1]==1 && t.b[0]==2 && !t.b[1]):!t.writes);
    }
    puts("PASS CCI1 pin lease, no active-high drive, idle check, transfer NACK, IRQ/USB exclusion and exact restore");
}
