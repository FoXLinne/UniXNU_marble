// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleCameraBcm.h"
#include <cassert>
#include <cstdio>
#include <cstring>
using namespace MarbleCameraBcm;
static uint8_t db[144+count*32];
static void store(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;++i)p[i]=uint8_t(v>>(8*i));}
int main(){
    uint32_t d[words]={};
    store(db+4,0x0c0330db);db[8]=5;db[12]=count*24;db[14]=count;
    for(unsigned i=0;i<count;++i){
        auto *p=db+144+i*24;auto *a=db+144+count*24+8*i;
        auto &r=resources[i];
        memcpy(p,r.name,3);store(p+16,r.address);p[20]=8;p[22]=8*i;
        store(a,r.unit);store(a+4,r.widthVcd);
    }
    for(size_t i=0;i<sizeof(db);++i)assert(!inspect(db,i,d));
    for(unsigned i=0;i<count;++i)for(unsigned k=0;k<32;++k){
        if(k>=8 && k<16)continue;
        auto &x=db[k<24?144+24*i+k:144+24*count+i*8+k-24];x^=1;
        assert(!inspect(db,sizeof(db),d));x^=1;
    }
    db[24]=5;assert(!inspect(db,sizeof(db),d));db[24]=0;
    for(unsigned i=0;i<13;++i){
        assert(inspect(db,sizeof(db),d));unsigned calls=0;
        auto read=[&](unsigned addr,uint32_t &v,uint32_t &status){
            assert(allowed(addr) && addr==resources[calls<6?calls:11-calls].address);
            v=addr;status=0x10101;return ++calls==i?7u:0u;
        };
        assert(observe(d,read)==!i);
        if(i)assert(calls==i && d[3]==i-1 && d[4]==7);
        else assert(d[0]==marker && d[3]==12 && calls==12);
    }
    assert(inspect(db,sizeof(db),d));
    auto slotsRead=[](unsigned r)->uint32_t{
        if(r==0)return 0x20700;
        if(r==12)return (16u<<27)|(7u<<12);
        assert(r>=0xd00 && r<0xd00+7*0x2a0);
        r=(r-0xd00)%0x2a0;
        if(r==0x1c)return 3;
        assert(r>=0x34 && (r-0x34)%20==0);
        return r<0x70?0x50030:0;
    };
    slots(d,slotsRead);
    assert(d[49]==127 && d[52]==3 && d[53]==1 && d[54]==1 && d[55]==1);
    puts("PASS six camera BCM descriptors, all truncations, DRV2 slot bounds, reverse observations and interrupted reads");
}
