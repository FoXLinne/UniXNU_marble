// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleReceiverClocks.h"
#include <cassert>
#include <cstdio>
using namespace MarbleReceiverClocks;
struct Bus {
    unsigned r[4]={},cfg[4]={},cb[7]={},writes=0,fail=0;
    bool owner=true,ready=true,stuck=false;
    static unsigned parent(unsigned i) {
        constexpr unsigned p[]={1,0,2,3,0,2,2};
        return p[i];
    }
    Bus() {
        for(auto &v:r)v=off;
        for(auto &v:cb)v=off;
        cb[3]|=0x220;cb[5]|=0x220;
    }
    bool exclusive(){return owner;}
    bool receiverReady(){return ready;}
    void delayUs(unsigned n){assert(n==5);}
    void sync(unsigned i){
        bool used=(r[i]&force)!=0;
        for(unsigned j=0;j<7;++j)if(parent(j)==i && (cb[j]&1))used=true;
        r[i]=(r[i]&~off)|(used?0:off);
    }
    unsigned read(unsigned reg){
        for(unsigned i=0;i<4;++i){
            if(reg==roots[i].cmd)return r[i];
            if(reg==roots[i].cmd+4)return cfg[i];
        }
        for(unsigned i=0;i<7;++i)if(reg==gates[i])return cb[i];
        assert(false);return 0;
    }
    void write(unsigned reg,unsigned val) {
        assert(ready && owner);
        if(++writes==fail)return;
        for(unsigned i=0;i<4;++i){
            if(reg==roots[i].cmd){
                r[i]=stuck?val:val&~update;sync(i);return;
            }
            if(reg==roots[i].cmd+4){
                assert((r[i]&force) && !(r[i]&update));
                for(unsigned j=0;j<7;++j)assert(!(cb[j]&1));
                cfg[i]=val;return;
            }
        }
        for(unsigned i=0;i<7;++i)if(reg==gates[i]){
            if(val&1)assert(cfg[parent(i)]==roots[parent(i)].cfg);
            cb[i]=val|((val&1)?0:off);
            sync(parent(i));return;
        }
        assert(false);
    }
    void clean(){
        Bus b;
        for(unsigned i=0;i<4;++i)assert(r[i]==off && cfg[i]==0);
        for(unsigned i=0;i<7;++i)assert(cb[i]==b.cb[i]);
    }
};
int main(){
    Bus b;Lease<Bus> l(b);
    assert(l.enable() && l.gatesHeld()==7 && l.rootsHeld()==4 && !l.enable());
    assert(l.restore() && l.restore());b.clean();
    for(unsigned i=1;i<=b.writes;++i){
        Bus s;s.fail=i;Lease<Bus> k(s);
        bool ok=k.enable();
        if(ok)for(auto v:s.cb)assert((v&(off|1))==1);
        if(!k.restore())assert(k.restore());
        s.clean();
    }
    for(unsigned i=0;i<5;++i){
        Bus s;Lease<Bus> k(s);
        if(!i)s.ready=false;
        if(i==1)s.owner=false;
        if(i==2)s.r[1]=force;
        if(i==3)s.cb[6]=1;
        if(i==4)s.cfg[2]=0x301;
        assert(!k.enable() && !s.writes && k.restore());
    }
    Bus root;Lease<Bus> isolated(root);
    assert(isolated.enable(false) && isolated.gatesHeld()==0 && isolated.rootsHeld()==4);
    for(auto v:root.cb)assert((v&(off|1))==off);
    assert(isolated.restore());root.clean();
    for(unsigned i=1;i<=root.writes;++i){
        Bus fault;fault.fail=i;Lease<Bus> trial(fault);
        (void)trial.enable(false);
        assert(!trial.gatesHeld());
        if(!trial.restore())assert(trial.restore());
        fault.clean();
    }
    Bus s;s.stuck=true;Lease<Bus> k(s);
    assert(!k.enable() && !k.restore());
    s.stuck=false;s.r[0]&=~update;
    assert(k.restore());s.clean();
    printf("PASS 4 RCGs, 7 gates, busy and timeout rejection, %u single write fault simulations\n",b.writes);
}
