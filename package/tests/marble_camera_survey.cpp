#include "../MarbleCameraSurvey.h"
#include <cassert>
#include <cstdio>
int main() {
    for (unsigned i=0;i<16;i++) {
        unsigned reads=0,clocks=0;
        uint32_t out[24]={};
        MarbleCameraSurvey::snapshot(out,[&](unsigned offset)->unsigned {
            ++reads;
            unsigned p=offset/4096;
            assert(p==11 || p==206 || p==207 || p==114 || p==115 || p==100 || p==128);
            assert((offset%4096)==0 || (offset%4096)==4);
            if (p==206 || p==207) return offset%4096 ? !(i&1) : 4;
            return (p==128 && (i&2)) ? 512 : 1;
        },[&](unsigned offset)->unsigned {
            ++clocks;
            if (offset==0x62008) return (i&4)?0:~0u;
            assert(offset==0x36004 || offset==0x36020 || offset==0x27004 ||
                   offset==0x27008 || offset==0x33000 || offset==0x3300c || offset==0x27610);
            return (offset==0x27610 && (i&8))?0x80000001:1;
        });
        assert(reads==14 && clocks==8 && out[0]==0x43414d01);
        assert(out[1]==(1023u ^ ((i&1?256:0)|(i&2?512:0)|(i&4?128:0)|(i&8?64:0))));
    }
    puts("PASS 16 camera pin, vote, clock and line-state combinations; read-only");
}
