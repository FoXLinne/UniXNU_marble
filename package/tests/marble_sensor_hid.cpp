#include "../MarbleSensorHid.h"
#include <cassert>
#include <cstdio>
#include <cstring>
using namespace MarbleSensorHid;
int main() {
    assert(axis(0,9807)==-1000 && axis(0,-9807)==1000 && axis(0,0)==0);
    assert(axis(0,INT32_MIN)==32767 && axis(1,INT32_MAX)==32767 && axis(1,-1024)==-1024);
    uint32_t s[115]={};s[16]=1;s[28]=s[108]=15;
    int32_t out[3]={};uint64_t t=0;
    for (unsigned i=0;i<4;++i) {
        auto *p=s+80+i*7;
        p[0]=2;p[1]=100;p[2]=1;p[3]=((i==3?1031:1025)<<8)|(i==2?1:3);
        p[4]=i==3?1:i==2?202020:9807;p[5]=uint32_t(-130);p[6]=0;
        assert(!decode(i,s,0,t,out));
        s[32+4*i]=1;
        assert(decode(i,s,0,t,out) && t==(1ull<<32)+100);
        assert(!decode(i,s,t,t,out));
        uint8_t bytes[6]={};encode(i,out,bytes);
        if (i<2) {int16_t xyz[3];memcpy(xyz,bytes,6);assert(xyz[0]==(i?9807:-1000) && xyz[1]==(i?-130:13));}
        if (i==2) {unsigned n=0;memcpy(&n,bytes,4);assert(n==202020);}
        if (i==3) assert(bytes[0]==1);
        p[0]=3;assert(!decode(i,s,0,t,out));p[0]=4;
        p[3]=0;assert(!decode(i,s,0,t,out));
    }
    puts("PASS HID conversion, wire bytes, stale data, missing SUID, invalid records");
}
