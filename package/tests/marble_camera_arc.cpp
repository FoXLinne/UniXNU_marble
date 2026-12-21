// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleCameraArc.h"
#include <initializer_list>
#include <cassert>
#include <cstdio>
using namespace MarbleCameraArc;
struct Bus {
    QcomRscLayout l;
    uint32_t words[64]={};
    unsigned n=0,delays=0,writes=0;
    bool timeout=false,busy=false,discardTrigger=false;
    unsigned current=0,updates=0,drop=0,failAck=0;
    explicit Bus(unsigned version):l(qcom_rsc_layout(version<<16)) {
        words[l.status/4]=1;words[l.control/4]=gate;words[l.cmd_addr/4]=123;
        words[l.wait_for_cmpl/4]=3;words[l.cmd_msgid/4]=0x10108;
    }
    uint32_t read(unsigned r){assert(r>=base && r<base+256 && !(r&3));return words[(r-base)/4];}
    void write(unsigned r,uint32_t v){
        ++writes;
        if(writes==drop || (discardTrigger && r==base+l.control && v==(gate|trigger)))return;
        if(r==base+l.control && (words[l.control/4]&trigger))assert(v==gate);
        assert(r!=base && r>=base && r<base+256);
        const unsigned i=(r-base)/4;words[i]=v;
        if(r==base+l.control && v==(gate|trigger)){
            assert(words[l.cmd_enable/4]==1);
            if(words[l.cmd_msgid/4]==0x10108) {
                assert(words[l.cmd_addr/4]==mxc || words[l.cmd_addr/4]==0x43004);
                const unsigned value=words[l.cmd_data/4];
                assert(value==0 || value==(words[l.cmd_addr/4]==mxc?2u:1u));
                current=value;++updates;
            }else assert(words[l.cmd_msgid/4]==0x108);
            assert(words[l.cmd_addr/4]==mxc || words[l.cmd_addr/4]==mmcx || words[l.cmd_addr/4]==0x43004 || MarbleCameraBcm::allowed(words[l.cmd_addr/4]));
            ++n;words[l.status/4]=busy?0:1;
            words[l.cmd_data/4+1]=(timeout || n==failAck)?issued:issued|complete;
            words[l.cmd_data/4+2]=words[l.cmd_addr/4]==mxc?current:1;
        }
    }
    void delayUs(unsigned v){delays+=v;}
};
int main(){
    for(unsigned rev:{2u,3u}){
        {
            Bus b(rev);Reply reply;
            for(unsigned address:{0x41e04u,0x42204u,0x43000u,0x43008u,0x43104u}){
                assert(!transfer(b,b.l,address,reply,Op::Raise,0x43000,1));
                assert(!transfer(b,b.l,address,reply,Op::Raise,address-4,1));
            }
            assert(!transfer(b,b.l,0x43004,reply,Op::Raise,0x43000,2));
            assert(!b.writes);
            assert(transfer(b,b.l,0x43004,reply,Op::Raise,0x43000,1) && b.current==1);
            assert(transfer(b,b.l,0x43004,reply,Op::Release,0x43000,0) && !b.current);
            assert(b.updates==2 && !b.words[b.l.cmd_enable/4]);
        }
        for(const auto &resource:MarbleCameraBcm::resources){
            Bus b(rev);Reply reply;
            assert(!transfer(b,b.l,resource.address,reply,Op::Raise) && !b.writes);
            assert(!transfer(b,b.l,resource.address,reply,Op::Release) && !b.writes);
            assert(!fetch(b,b.l,resource.address+1,reply) && !b.writes);
            assert(fetch(b,b.l,resource.address,reply) && b.n==1 && !b.updates);
            assert(b.words[b.l.control/4]==gate && b.words[b.l.cmd_addr/4]==123);
        }
        for(unsigned i=0;i<7;++i){
            Bus b(rev);auto l=b.l;Reply r;
            if(i==1)b.words[l.status/4]=0;
            if(i==2)b.words[l.cmd_enable/4]=1;
            if(i==3)b.timeout=true;
            if(i==4)b.busy=true;
            if(i==5)b.words[l.irq_status/4]=1;
            if(!i){
                assert(fetch(b,l,mxc,r) && r.value==0);
                assert(fetch(b,l,mmcx,r) && r.value==1 && b.n==2);
            }else{
                assert(!fetch(b,l,i==6?0:mxc,r));
                if(i!=3 && i!=4)assert(!b.writes);
                if(i==4){assert(r.error==7 && b.words[l.cmd_enable/4]==1);continue;}
                if(i==3)assert(r.error==5 && b.delays==5100);
            }
            assert(b.words[l.control/4]==gate && b.words[l.cmd_addr/4]==123);
            assert(b.words[l.wait_for_cmpl/4]==3 && b.words[l.cmd_msgid/4]==0x10108);
        }
    }
    for(unsigned rev:{2u,3u}){
        for(unsigned test=0;test<12;++test){
            Bus b(rev);auto l=b.l;uint32_t d[64]={};
            d[1]=0x20700;d[7]=d[9]=1;d[26]=192;d[16]=d[35]=64;
            b.words[l.cmd_data/4]=0x987;
            MxcVote<Bus> v(b,l,d);
            if(test==1)b.current=1;
            if(test==2)d[26]=128;
            if(test==3)d[8]=3;
            if(test>=4 && test<=10)b.failAck=test-3;
            if(test==11){b.discardTrigger=true;b.words[l.cmd_data/4+1]=issued|complete;}
            const bool ready=v.acquire();
            if(test==0 || (test>=8 && test<=10))assert(ready && b.current==2);
            else assert(!ready);
            assert(v.restore() || v.restore());
            assert(b.current==(test==1?1u:0u));
            assert(b.words[l.cmd_data/4]==0x987 && b.words[l.cmd_enable/4]==0);
            assert(b.words[l.control/4]==gate && b.words[l.wait_for_cmpl/4]==3);
            if(test==0)assert(d[40]==3 && d[43]==2 && d[45]==2 && d[46]==0 && d[49]==1 && b.updates==2);
            if(test==1 || test==2 || test==3 || test==11)assert(!b.updates);
        }
        Bus b(rev);uint32_t d[64]={};d[1]=0x20700;d[7]=d[9]=1;d[26]=192;d[16]=d[35]=64;
        MxcVote<Bus> v(b,b.l,d);
        assert(v.acquire());b.current=4;
        assert(!v.restore() && b.updates==1 && b.current==4);
        Reply r;assert(!transfer(b,b.l,mmcx,r,Op::Release) && b.updates==1);
    }
    QcomRpmhResource res={mxc,{0,16,64,128,192,256},6};
    unsigned value=0;
    assert(level(res,4,value) && value==192 && !level(res,6,value));
    res.levels[2]=16;assert(!level(res,4,value));
    puts("PASS TCS0 read, response, invalid tables, bounds, occupied and timeout handling, MXC and L4H-enable-only release, foreign votes, lost acknowledgements and stale completion");
}
