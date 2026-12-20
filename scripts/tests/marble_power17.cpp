// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include "MarblePower17.h"
#include "MarbleGpuIdlePolicy.h"
int main() {
    for (unsigned p=1;p<=128;p<<=1) for (unsigned mask=0;mask<256;++mask)
        for (unsigned mode=0;mode<8;++mode) {
            bool bg=mode&1, render=mode&2, recent=mode&4;
            auto out=marbleIdleTie(mask,p,bg,render,recent);
            assert(!(out & ~mask) && (!mask || out));
            if (!(mask&p) || !(mask&~p)) assert(out==mask);
            else if (bg || (recent && !render)) assert(out==(mask&~p));
            else if (render && recent) assert(out==p);
            else assert(out==mask);
        }
    MarbleQuiet17 q;
    for(unsigned i=0;i<12;i++) assert(!q.update(16,200,10,24,false));
    assert(q.update(16,200,10,24,false));
    assert(q.update(32,200,35,43,false));
    assert(!q.update(32,200,35,43,false));
    assert(q.update(201,200,0,0,false));
    assert(!q.update(16,200,0,0,true));
    assert(!q.update(300,200,10,55,false));
    MarbleDomain17 d;
    for(unsigned i=0;i<3;i++) assert(!d.update(9,false));
    assert(d.update(9,false) && d.update(14,false));
    assert(!d.update(15,false));
    for(unsigned i=0;i<4;i++) d.update(0,false);
    assert(!d.update(0,true));
    MarbleGpuQuiet g;
    assert(!g.eligible(true,true,0,1));
    assert(!g.eligible(true,true,0,400000));
    assert(g.eligible(true,true,0,400001));
    assert(!g.eligible(false,true,0,400002));
    assert(!g.eligible(true,true,0,900002));
    assert(!g.eligible(true,true,1,1400002));
    assert(g.eligible(true,false,0,1400003));
    assert(!g.eligible(true,true,0,1400004));
    assert(!g.eligible(true,true,0,100));
    assert(!g.eligible(false,false,0,110));
}
