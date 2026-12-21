// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleRawCapture.h"
#include <cassert>
#include <cstdio>
#include <vector>
struct Rig {
    uint32_t regs[0x2800/4]={},lane[0x2000/4]={},d[100]={};
    unsigned fail=0,starts=0,stops=0;
    bool running=false;
    uint32_t rd(unsigned o){assert(o<sizeof(regs)&&!(o&3));return regs[o/4];}
    void wr(unsigned o,uint32_t v){
        assert(o<sizeof(regs)&&!(o&3));
        regs[o/4]=v;
        if(o==0x10 && fail!=1)regs[0x7c/4]=1;
        if(o==0x94)regs[0x8c/4]&=~v;
        if(o==0x84)regs[0x7c/4]&=~v;
        if(o==0x1400 && v){assert(rd(0x1404)==0x1000000 && rd(0x1408)==2400000);}
    }
    uint32_t phy(unsigned o){assert(o<sizeof(lane)&&!(o&3));return lane[o/4];}
    void phy(unsigned o,uint32_t v){assert(o<sizeof(lane)&&!(o&3));lane[o/4]=v;}
    bool fault(){return fail==2 || (running && fail==3);}
    void wait(unsigned){if(running && fail!=4)regs[0x8c/4]=2;}
    bool streamOn(){
        assert(rd(0x500)==0x802bf000);
        assert(rd(0x1400)==0x10001 && rd(0x18)==0x100010 && rd(0x504)==1);
        ++starts;running=true;return fail!=5;
    }
    bool readByte(uint8_t reg,uint8_t &v){assert(reg==0x3e);v=fail==8?0:0x90;return fail!=6;}
    bool streamOff(){++stops;running=false;return fail!=7;}
};
int main(int argc,char **argv){
    assert(argc==2);
    uint8_t lanes[364];auto *f=fopen(argv[1],"rb");assert(f && fread(lanes,1,364,f)==364);fclose(f);
    for(unsigned i=0;i<9;++i){
        Rig a;a.fail=i;
        assert(!MarbleRaw::idle(a,a.d));
        a.regs[0]=0x30000000;a.regs[0x1000/4]=0x20000000;a.regs[0x1200/4]=0x20020000;
        a.lane[0x1014/4]=0x81;a.lane[0x1018/4]=1;assert(!MarbleRaw::idle(a,a.d));
        a.lane[0x1018/4]=0;a.regs[0x80/4]=0x1f;
        assert(MarbleRaw::idle(a,a.d));a.d[2]=0;
        a.regs[0x1400/4]=1;assert(!MarbleRaw::idle(a,a.d));a.regs[0x1400/4]=0;
        assert(MarbleRaw::run(a,a,lanes,a.d)==(i!=7));
        assert(a.rd(0x80)==0x1f);
        assert(!a.running && (!a.starts || a.stops) && !a.rd(0x1400) && !a.phy(0x1014));
        assert((a.d[1]==12)==(i==0 || i==7 || i==8));
        if(i==8)assert(a.d[20]==0 && a.d[2]==154 && a.d[21]>0);
        if(i==4)assert(a.d[21]==1600);
    }
    std::vector<uint8_t> p(MarbleRaw::arena,0xa5);uint32_t d[100]={};
    assert(!MarbleRaw::pixels(p.data(),d));
    for(unsigned i=0;i<MarbleRaw::bytes;++i)p[i]=i;
    assert(MarbleRaw::pixels(p.data(),d));
    p[MarbleRaw::bytes]=1;assert(!MarbleRaw::pixels(p.data(),d));
    puts("PASS RAW10 one-shot, timeout, fault, stream NACK, cleanup, row coverage and guard");
}
