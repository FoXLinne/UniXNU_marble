// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleSensorListener.h"
#include <cstdio>
#include <cassert>
using namespace MarbleSensorListener;
int main(){
    constexpr unsigned sc=0x20200;
    uint8_t src[41]={},dst[152]={};
    put32(src,8);put32(src+8,9);put32(src+12,128);put32(src+16,9);
    memcpy(src+24,"apps_std",9);put32(src+33,8);put32(src+37,128);
    Request r={};
    for(unsigned i=0;i<sizeof(src);i++) assert(!r.decode(sc,src,i,dst,sizeof(dst)));
    for(unsigned i=0;i<sizeof(dst);i++) assert(!r.decode(sc,src,sizeof(src),dst,i));
    assert(!r.decode(sc,src,sizeof(src),src,sizeof(src)));
    assert(r.decode(sc,src,sizeof(src),dst,sizeof(dst)));
    assert(r.used==152 && !r.remoteControl() && get32(dst)==8 && get32(dst+8)==16 && get32(dst+16)==128);
    src[24]='x';
    assert(!r.remoteControl() && !get32(dst+8) && get32(dst+12)==62);
    src[24]=0; assert(r.remoteControl()==14);
    put32(src+37,UINT32_MAX);assert(!r.decode(sc,src,sizeof(src),dst,sizeof(dst)));
    assert(!r.used && !r.outputs && !r.inputs);
    puts("PASS FastRPC reverse buffers, truncation, aliasing, module whitelist and lengths");
}
