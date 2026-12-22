#include <cassert>
#include <cstdio>
#include "../MarbleTorchPolicy.h"
struct Mock {
    unsigned op=0,fail=0;
    uint8_t r[256]={};
    bool update(uint8_t reg,uint8_t mask,uint8_t val) {
        assert(MarbleTorch::allowed(reg));
        if (++op==fail) return false;
        if (reg==0x4e && val) assert(r[0x46]&128);
        r[reg]=(r[reg]&~mask)|(val&mask);
        return true;
    }
};
int main() {
    using namespace MarbleTorch;
    for (unsigned step=0;step<=5;++step) {
        Mock b;b.r[0x49]=0xff;b.r[0x4e]=0x80;
        if (!(step && step<=4)) {assert(!light(b,step) && !b.op);continue;}
        assert(light(b,step));
        assert(b.r[0x4e]==0x89 && b.r[0x49]==0xf6 && b.r[0x42]==step-1 && b.r[0x45]==step-1);
        assert(dark(b) && b.r[0x4e]==0x80 && !b.r[0x46]);
    }
    for (unsigned n=1;n<=9;++n) {
        Mock b;b.fail=n;
        assert(!light(b,4) && !b.r[0x4e] && !b.r[0x46]);
    }
    assert(!healthy(4200,0,0,0) && !healthy(0,0,0,0) && healthy(4199,0,0,0));
    assert(!healthy(3300,1,0,0) && !healthy(3300,0,1,0) && !healthy(3300,0,0,1));
    unsigned count=0;
    for (unsigned i=0;i<256;++i) count+=allowed(uint8_t(i));
    assert(count==9 && !allowed(0x43) && !allowed(0x44) && !allowed(0x78));
    puts("PASS two-channel current steps, masked writes, nine fault injections, thermal and voltage cutoffs");
}
