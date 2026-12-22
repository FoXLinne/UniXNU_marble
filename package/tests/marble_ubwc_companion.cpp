// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleUbwcCompanion.h"
#include <cassert>
#include <cstdio>
int main(){
    using namespace MarbleUbwc;
    using A=Companions::Action;
    constexpr unsigned fmt=0x34325258,body=4352*2400,meta=19*4096;
    Surface s{1080,2400,4352,fmt,meta,body,16,128,body+meta};
    Proof p{0x40000000,0x40000000,fmt,16,true,true,0};
    MarbleScanoutLayout l;
    assert(marbleScanoutLayout(MarbleSplashBase,1080,2400,4320,&l));
    assert(l.slotBytes==0x9e4000 && MarbleSplashBytes-l.bytes-l.slotBytes<s.allocationBytes);
    Companions c;
    uint64_t drop=42;
    assert(c.submit(0,1,false,7,1,s,p)==A::Hold);
    assert(c.submit(0,1,true,7,1,s,p)==A::Compressed);
    assert(c.retained(7) && c.latch(0,1,drop) && !drop);
    assert(c.submit(0,2,true,8,2,s,p)==A::Hold);
    assert(c.submit(1,2,true,8,2,s,p)==A::Compressed);
    assert(!c.latch(1,1,drop) && !drop && !c.latch(2,2,drop));
    assert(c.submit(2,3,true,9,3,s,p)==A::Hold);
    assert(c.retained(7) && c.retained(8) && !c.retained(9));
    assert(c.latch(1,2,drop) && drop==7 && !c.retained(7));
    assert(c.submit(2,3,true,8,3,s,p)==A::Linear);
    assert(c.latch(2,3,drop) && drop==8);
    assert(c.submit(0,3,true,9,3,s,p)==A::Hold);
    assert(c.submit(0,4,true,9,3,s,p)==A::Linear);
    assert(c.latch(0,4,drop) && !drop);
    p.fenceComplete=false;
    assert(c.submit(1,5,true,10,5,s,p)==A::Linear && c.latch(1,5,drop));
    p.fenceComplete=true;
    assert(c.submit(2,6,true,11,6,s,p)==A::Compressed);
    c.decoderFault();assert(c.disabled() && c.retained(11));
    assert(c.latch(2,6,drop) && !drop);
    assert(c.submit(0,7,true,12,7,s,p)==A::Linear);
    assert(c.latch(0,7,drop) && drop==11);
    assert(!c.retained(11) && !c.retained(12));
    puts("PASS UBWC reference lifetime, sequence, fence, duplicate token, late latch and sticky error fallback");
}
