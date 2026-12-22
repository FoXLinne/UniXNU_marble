#include "../MarbleThermalProbe.h"
#include <cassert>
#include <cstdio>
int main() {
    using namespace MarbleThermal;
    assert(!enabled(8,0) && !enabled(1,0) && enabled(9,0));
    assert(enabled(1|(8<<15),15) && !enabled(~0u,15) && !enabled(9,16));
    assert(decode(0)==kNone && decode(~0u)==kNone);
    assert(decode((1u<<21)|0xffb)==-500 && decode((1u<<21)|952)==95200);
    int32_t v[2][16],g[7];
    for(auto &a:v) for(auto &t:a)t=kNone;
    groups(v,g);for(auto t:g)assert(t==kNone);
    v[0][4]=48400;v[0][10]=73600;v[0][11]=83100;v[0][13]=91100;
    v[0][14]=99100;v[1][4]=60500;v[1][9]=50500;v[1][15]=51000;
    groups(v,g);
    assert(g[0]==60500 && g[1]==73600 && g[2]==91100 && g[3]==99100);
    assert(g[4]==48400 && g[5]==50500 && g[6]==51000);
    assert(filtered(95000,90100)==95000 && filtered(95000,90000)==90000);
    assert(filtered(95000,kNone)==kNone && filtered(kNone,82000)==82000);
    Lut lut={{300000,0,1000000,750000,2000000}};
    assert(lut.ceiling(4,0,800000)==3 && lut.ceiling(4,0,1500000)==2);
    assert(lut.ceiling(4,0,100000)==0 && lut.ceiling(3,0,1500000)==3);
    uint64_t vote=(100ull<<8)|4;
    assert(apply(vote,99,4,lut)==3 && apply(vote,100,4,lut)==4);
    assert(apply(vote,1,0,lut)==0 && apply(0,1,4,lut)==4);
    puts("PASS valid signed TSENS, enabled channels, 7 DTS groups, cooling hysteresis, sparse LUT, stale ceiling");
}
