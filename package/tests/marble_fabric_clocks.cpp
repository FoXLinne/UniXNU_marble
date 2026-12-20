// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleReceiverClocks.h"
#include <cassert>
#include <cstdio>
using namespace MarbleReceiverClocks;
struct Fabric {
    unsigned cmd[2]={off,off},cfg[2]={},cb[3]={off|0x220,off|0x220,off|0x220};
    unsigned writes=0,drop=0;
    bool owned=true,ready=true;
    bool exclusive(){return owned;}
    bool receiverReady(){return ready;}
    void delayUs(unsigned us){assert(us==5);}
    unsigned read(unsigned r) {
        for(unsigned i=0;i<2;++i){
            if(r==fabricRoots[i].cmd)return cmd[i];
            if(r==fabricRoots[i].cmd+4)return cfg[i];
        }
        for(unsigned j=0;j<3;++j)if(r==fabricGates[j])return cb[j];
        assert(false);return 0;
    }
    void sync(unsigned i){
        cmd[i]=(cmd[i]&~off)|((cmd[i]&force)||(cb[i+1]&1)?0:off);
    }
    void write(unsigned r,unsigned v){
        assert(owned && ready);
        if(++writes==drop)return;
        for(unsigned i=0;i<2;++i){
            if(r==fabricRoots[i].cmd){cmd[i]=v&~update;sync(i);return;}
            if(r==fabricRoots[i].cmd+4){
                assert(cmd[i]&force);
                for(auto val:cb)assert(!(val&1));
                cfg[i]=v;return;
            }
        }
        for(unsigned j=0;j<3;++j)if(r==fabricGates[j]){
            assert((v&~1u)==0x220);
            if(v&1){
                assert(cfg[0]==0x20b && cfg[1]==0x203);
                if(j)assert(cb[j-1]&1);
            } else if(j<2)assert(!(cb[j+1]&1));
            cb[j]=v|((v&1)?0:off);
            if(j)sync(j-1);
            return;
        }
        assert(false);
    }
    void check(){
        for(auto v:cb)assert(v==(off|0x220));
        for(auto v:cmd)assert(v==off);
        for(auto v:cfg)assert(!v);
    }
};
int main(){
    using Trial=Lease<Fabric,2,3>;
    Fabric b;Trial t(b,fabricRoots,fabricGates);
    assert(t.enable() && t.gatesHeld()==3 && t.rootsHeld()==2);
    b.ready=false;assert(!t.restore());b.ready=true;
    assert(t.restore() && t.restore());b.check();
    for(unsigned i=1;i<=b.writes;++i){
        Fabric f;f.drop=i;Trial x(f,fabricRoots,fabricGates);
        if(x.enable())for(auto v:f.cb)assert(v==0x221);
        if(!x.restore())assert(x.restore());
        f.check();
    }
    for(unsigned i=0;i<5;++i){
        Fabric f;Trial x(f,fabricRoots,fabricGates);
        if(!i)f.owned=false;
        if(i==1)f.ready=false;
        if(i==2)f.cmd[1]=0;
        if(i==3)f.cfg[0]=0x101;
        if(i==4)f.cb[2]=1;
        assert(!x.enable() && x.restore() && !f.writes);
    }
    printf("PASS 2 fabric roots and 3 gates, guarded restore and %u fault points\n",b.writes);
}
