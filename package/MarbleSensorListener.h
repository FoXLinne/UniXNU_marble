// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "xigua/XiguaFastrpcWire.h"
#include <string.h>
namespace MarbleSensorListener {
using XiguaFastrpcWire::get32;
using XiguaFastrpcWire::put32;
struct Request {
    struct In {const uint8_t *data; unsigned size;};
    struct Out {uint8_t *data; unsigned size;};
    In in[5]; Out out[4];
    unsigned inputs,outputs,method,used;
    // FastRPC listener sbuf. Parse lengths before publishing any output.
    bool decode(uint32_t sc,const uint8_t *src,unsigned len,uint8_t *dst,unsigned cap) {
        *this={};
        unsigned ni=(sc>>16)&255,no=(sc>>8)&255;
        if (ni>5 || no>4 || sc&0xe00000ffu || !src || !dst || len>65536 || cap>65536 ||
            XiguaFastrpcWire::overlap(uintptr_t(src),len,uintptr_t(dst),cap)) return false;
        Request parsed={};
        unsigned pos=0,bytes=0;
        for(unsigned i=0;i<ni+no;++i) {
            if(len-pos<4) return false;
            unsigned n=get32(src+pos);pos+=4;
            if(i<ni) {
                if(n) pos=(pos+7)&~7u;
                if(pos>len || n>len-pos) return false;
                parsed.in[i]={src+pos,n}; pos+=n;
            } else {
                if(cap-bytes<4) return false;
                bytes+=4;
                if(n) bytes=(bytes+7)&~7u;
                if(bytes>cap || n>cap-bytes) return false;
                parsed.out[i-ni]={dst+bytes,n};bytes+=n;
            }
        }
        if(pos!=len) return false;
        memset(dst,0,bytes);
        unsigned at=0;
        for(unsigned i=0;i<no;i++) {
            put32(dst+at,parsed.out[i].size);
            at=unsigned(parsed.out[i].data-dst)+parsed.out[i].size;
        }
        parsed.inputs=ni; parsed.outputs=no; parsed.method=sc>>24; parsed.used=bytes;
        *this=parsed;
        return true;
    }
    int remoteControl() const {
        if(method==1 && inputs==1 && outputs==2 && in[0].size>=8 && out[0].size>=4) {
            put32(out[0].data,0); return 0;
        }
        if(method!=0 || inputs!=2 || outputs!=2 || in[0].size!=8 || out[0].size<8 ||
           get32(in[0].data)!=in[1].size || get32(in[0].data+4)>out[1].size ||
           !in[1].size || in[1].data[in[1].size-1] || memchr(in[1].data,0,in[1].size-1)) return 14;
        constexpr char name[]="apps_std";
        const bool known=in[1].size==sizeof(name) && !memcmp(in[1].data,name,sizeof(name));
        put32(out[0].data,known?16:0);
        put32(out[0].data+4,known?0:62);
        return 0;
    }
};
}
