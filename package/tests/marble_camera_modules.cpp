// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleMacroId.h"
#include "../MarbleCameraModules.h"
#include "../MarbleMacroBuffer.h"
#include <cassert>
#include <cstdio>
#include <algorithm>
struct Bus {
    bool data=true,clock=true,held=true;
    unsigned edge=0,starts=0,stops=0,reply=0,nack=0,longest=0;
    void delayUs(unsigned){}
    void lowScl(){clock=false;}
    void releaseScl(){if(!clock)++edge;clock=true;}
    void lowSda(){if(data && clock)++starts;data=false;}
    void releaseSda(){
        if(!data && clock){++stops;longest=std::max(edge,longest);edge=starts=0;}
        data=true;
    }
    bool leasedAndPowered(){return held;}
    bool scl(){return clock;}
    bool sda(){
        if(starts==2){
            if(edge==37)return false;
            if(edge>=38 && edge<=45)return (reply>>(53-edge))&1;
            if(edge>=47 && edge<=54)return (reply>>(54-edge))&1;
        }else if(edge && !(edge%9))return edge==nack;
        return data;
    }
};
int main(){
    for(auto &m:MarbleModules::modes){
        if(m.slot==0){
            assert(m.laneSize==452 && m.lanes[2]==0x2a);
            for(unsigned trio=0;trio<3;++trio){
                auto *delta=m.lanes+16+trio*32;
                assert(delta[0]==0x70 && delta[1]==2+4*trio && delta[2]==3);
                assert(delta[8]==0x78 && delta[10]==0x3e && delta[18]==0xf8);
                assert(delta[28]==0x14 && delta[30]==9);
            }
            assert(m.lanes[112]==0x8c && m.lanes[113]==0x10 && !m.lanes[114]);
            assert(m.lanes[116]==0x68 && m.lanes[117]==2);
        }else assert(m.laneSize==364);
        Bus bus;uint32_t d[20]={};
        MarbleModules::Sensor<Bus> sensor(bus,m,d);
        assert(!sensor.setup() && !sensor.streamOn() && !bus.stops);
        assert(!sensor.identify() && !sensor.setup() && bus.stops==1);
        bus.reply=m.chip;
        assert(sensor.identify() && d[8]==m.chip);
        bus.nack=36;
        assert(!sensor.setup() && !d[9]);
        bus.nack=0;
        assert(sensor.setup());
        if(m.slot==1)assert(bus.longest==9*(3+2796)+1);
        assert(sensor.streamOn());
        bus.held=false;assert(!sensor.streamOn());
        MarbleRawPlan p={};ArmSmmu4KResult r={};
        uint64_t tables[2048]={};
        unsigned pitch=(m.width*5/4+15)&~15u,bytes=pitch*m.height;
        assert(marble_raw_geometry(&p,0x1000000,0x110000000,0x400000,0x120000000,pitch,m.height));
        assert(!ArmSmmu4KBuild(&p.config,&p.range,1,tables,4,&r));
        assert(r.leaf_pages==(bytes+4095)/4096 && r.table_pages==2+(bytes+2097151)/2097152);
        assert(!marble_raw_geometry(&p,0x1000000,0x110000000,bytes-1,0x120000000,pitch,m.height));
        assert(!marble_raw_geometry(&p,0x1000000,0x110000000,0x400000,0x120000000,pitch,m.height+1));
        printf("PASS module %x, %u writes, %u bytes, %zu leaf pages, ID and NACK guards\n",m.chip,d[9],bytes,r.leaf_pages);
    }
}
