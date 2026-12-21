// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stddef.h>

// BCM resources from the Marble AOP, in probe order. These are shared
// with other clients. No command here writes a resource or commits a vote.
namespace MarbleCameraBcm {
struct Spec { char name[4]; uint32_t address,unit,widthVcd; };
constexpr Spec resources[]={
    {"MM0",0x50030,2350000,64|(4u<<16)},{"MM1",0x50034,2350000,64|(4u<<16)},
    {"CN0",0x50038,140000,4|(5u<<16)},{"SH0",0x50004,4200000,64|(1u<<16)},
    {"MC0",0x50000,3200000,16},{"ACV",0x50058,1,11u<<16}
};
constexpr unsigned count=sizeof(resources)/sizeof(resources[0]), all=(1u<<count)-1;
constexpr unsigned marker=0x42434d01, words=80;
inline uint32_t u16(const uint8_t *p){return p[0]|(uint32_t(p[1])<<8);}
inline uint32_t u32(const uint8_t *p){return u16(p)|(u16(p+2)<<16);}
inline bool allowed(unsigned address){
    for(const auto &r:resources)if(r.address==address)return true;
    return false;
}
// A BCM trailer is not the zero-padded ARC level list. Preserve zero width
// (ACV) and the VCD byte and reject aliases or unexpected auxiliary data.
inline bool inspect(const uint8_t *db,size_t size,volatile uint32_t *d){
    if(!d)return false;
    for(unsigned i=0;i<words;++i)d[i]=0;
    if(!db || size<144 || u32(db+4)!=0x0c0330db)return false;
    d[0]=1;
    bool found=false;
    for(unsigned s=0;s<8;++s){
        const auto *hdr=db+8+16*s;
        if(u16(hdr)!=5)continue;
        if(found)return false;
        found=true;
        const size_t start=144+u16(hdr+2),aux=144+u16(hdr+4),n=u16(hdr+6);
        if(!n || start>size || n>(size-start)/24 || aux>size)return false;
        for(size_t j=0;j<n;++j){
            const auto *entry=db+start+24*j;
            const unsigned addr=u32(entry+16);
            for(unsigned i=0;i<count;++i){
                const auto &r=resources[i];
                bool match=true;
                for(unsigned k=0;k<8;++k)
                    if(entry[k]!=(k<3?uint8_t(r.name[k]):0))match=false;
                if(!match && addr!=r.address)continue;
                if(!match || (d[1]&(1u<<i)) || u16(entry+20)!=8)return false;
                const size_t at=aux+u16(entry+22);
                if(at>size || size-at<8 || (at<start+n*24 && at+8>start))return false;
                auto *p=d+6+7*i;
                p[0]=addr;p[1]=u32(db+at);p[2]=u32(db+at+4);
                d[1]|=1u<<i;
                if(addr==r.address && p[1]==r.unit && p[2]==r.widthVcd)d[2]|=1u<<i;
            }
        }
    }
    if(d[1]!=all || d[2]!=all)return false;
    d[0]=2;
    return true;
}
// Observe only the 3 active, 2 sleep and 2 wake TCS banks in the
// Marble apps_rsc node. A retained command is not a current resource vote.
// Track enabled matches per bank and flag duplicate resource IDs.
// Layout per bank: enabled slots, matched resources, duplicate resources,
// and a count of matching commands in disabled slots.
template<class Read> void slots(volatile uint32_t *d,Read rd){
    const unsigned cfg=rd(0x0c),ncpt=cfg>>27;
    d[48]=cfg;
    if(rd(0)!=0x20700 || !ncpt || ncpt>16 || ((cfg>>12)&0x3fu)<7)return;
    for(unsigned t=0;t<7;++t){
        const unsigned base=0xd00+t*0x2a0;
        const uint32_t enables=rd(base+0x1c);
        if(enables>>ncpt)return;
        auto *p=d+52+4*t;p[0]=enables;
        for(unsigned i=0;i<ncpt;++i){
            const unsigned cmd=base+0x30+i*20;
            const uint32_t addr=rd(cmd+4);
            for(unsigned k=0;k<count;++k){
                if(addr!=resources[k].address)continue;
                if(!(enables&(1u<<i))){++p[3];continue;}
                if(p[1]&(1u<<k))p[2]|=1u<<k;
                p[1]|=1u<<k;
                if(rd(cmd+4)!=addr)return;
            }
        }
        if(rd(base+0x1c)!=enables)return;
        d[49]|=1u<<t;
    }
}
template<class Read> bool observe(volatile uint32_t *d,Read read){
    if(d[0]!=2 || d[1]!=all || d[2]!=all)return true;
    d[0]=3;
    for(unsigned pass=0;pass<2;++pass){
        for(unsigned j=0;j<count;++j){
            const unsigned i=pass?count-1-j:j;
            auto *p=d+6+7*i;
            uint32_t raw=0,status=0;
            const unsigned err=read(resources[i].address,raw,status);
            p[3+2*pass]=raw;p[4+2*pass]=status;
            if(err){d[4]=err;d[5]=i+1;return err!=6 && err!=7;}
            ++d[3];
        }
    }
    d[0]=marker;
    return true;
}
}
