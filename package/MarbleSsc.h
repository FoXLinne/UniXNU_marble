// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded protobuf reader for SSC sensor reports. Floating-point instructions
// are unavailable in the kernel, so convert IEEE-754 values with integers.
#pragma once
#include <stdint.h>
namespace ssc {
struct View {
    const uint8_t *p;
    unsigned n;
    bool var(uint64_t &v){
        v=0;
        for(unsigned i=0;i<10&&n;i++){
            uint8_t b=*p++;--n;
            if(i==9&&b>1)return false;
            v|=uint64_t(b&127)<<(7*i);
            if(!(b&128))return true;
        }
        return false;
    }
    bool field(unsigned &tag,uint64_t &v,View &child){
        uint64_t key,len;
        if(!var(key)||key<8||key>0xffffffff)return false;
        tag=unsigned(key);child={};v=0;
        switch(key&7){
        case 0:return var(v);
        case 1:len=8;break;
        case 2:if(!var(len))return false;break;
        case 5:len=4;break;
        default:return false;
        }
        if(len>n)return false;
        if((key&7)==2)child={p,unsigned(len)};
        else __builtin_memcpy(&v,p,len);
        p+=len;n-=len;
        return true;
    }
};
struct Id {uint64_t lo,hi;};
inline bool uid(View in,Id &id){
    unsigned tag,mask=0;uint64_t v;View sub;
    while(in.n){
        if(!in.field(tag,v,sub))return false;
        if(tag==9){id.lo=v;mask|=1;}
        if(tag==17){id.hi=v;mask|=2;}
    }
    return mask==3&&(id.lo||id.hi);
}
inline bool micro(uint32_t bits,int32_t &v){
    int exp=int((bits>>23)&255)-150;
    if(exp> -13)return false;
    uint64_t mant=(bits&0x7fffff)|0x800000;
    uint64_t value=exp<=-63?0:(mant*1000000ULL)>>(-exp);
    v=(bits>>31)?-int32_t(value):int32_t(value);
    return true;
}
inline bool axes(View in,int32_t *xyz){
    unsigned tag,k=0;uint64_t v;View sub;
    while(in.n){
        if(!in.field(tag,v,sub))return false;
        if(tag==13){if(k>=3||!micro(uint32_t(v),xyz[k++]))return false;}
        if(tag==10){
            if(k||sub.n!=12)return false;
            for(;k<3;k++){uint32_t b;__builtin_memcpy(&b,sub.p+k*4,4);if(!micro(b,xyz[k]))return false;}
        }
    }
    return k==3;
}
inline unsigned request(uint8_t (&p)[128],uint16_t txn,Id id,const char *type){
    unsigned len=0;
    if(type)while(type[len]){if(len>=32)return 0;len++;}
    uint8_t payload=type?len+6:5;
    unsigned count=12+20+5+6+4+payload+4;
    uint8_t head[]={0,uint8_t(txn),uint8_t(txn>>8),32,0,uint8_t(count-7),0,1,uint8_t(count-14),0,uint8_t(count-16),0,10,18,9};
    __builtin_memcpy(p,head,sizeof(head));
    __builtin_memcpy(p+15,&id.lo,8);p[23]=17;__builtin_memcpy(p+24,&id.hi,8);
    uint8_t body[]={21,uint8_t(type?0:1),2,0,0,26,4,8,1,16,0,34,uint8_t(payload+2),18,payload};
    __builtin_memcpy(p+32,body,sizeof(body));
    if(type){
        p[47]=10;p[48]=len;__builtin_memcpy(p+49,type,len);
        uint8_t opts[]={16,1,24,1};__builtin_memcpy(p+49+len,opts,4);
    }else{
        uint8_t rate[]={13,0,0,0xc8,0x42}; // 100 Hz
        __builtin_memcpy(p+47,rate,5);
    }
    uint8_t mode[]={16,1,0,0};__builtin_memcpy(p+count-4,mode,4);
    return count;
}
}
