// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleUbwc.h"
#include "pm4_a740/ubwc_a740.h"
#include <cassert>
#include <cstdio>

int main() {
    using namespace MarbleUbwc;
    static_assert(config == 0x103e && fetch == 0xc0087);
    uint32_t regs[0x158/4]{};
    unsigned writes=0, barriers=0;
    bool reject=false;
    auto read=[&](unsigned off){return regs[off/4];};
    auto write=[&](unsigned off,uint32_t value){
        ++writes;
        if (!(reject && off==0x150 && value==2)) regs[off/4]=value;
    };
    auto barrier=[&](){++barriers;};
    auto program=[&](unsigned mode){return configure(mode,read,write,barrier);};
    assert(!program(2) && writes==0);
    regs[0x58/4]=decoder;
    assert(!program(0) && !program(3) && writes==0);
    regs[0x144/4]=17;regs[0x150/4]=6;regs[0x154/4]=3;
    reject=true;
    assert(!program(2) && writes==6 && barriers==2);
    assert(read(0x144)==17 && read(0x150)==6 && read(0x154)==3);
    reject=false;
    assert(program(2) && writes==9 && barriers==3);
    assert(program(1) && writes==9 && barriers==3);
    assert(read(0x144)==0x103e && read(0x150)==2 && read(0x154)==1);
    const unsigned sizes[][2]={{1080,2400},{1179,2556},{1125,2436},{960,2079}};
    for (auto &size:sizes) {
        const unsigned w=size[0],h=size[1];
        NmA740Ubwc4Layout l{};
        assert(nm_a740_compute_ubwc4_layout(w,h,NM_FMT_BGRA8_UNORM,1,1,1,&l)==0);
        const uint32_t n=l.total_bo_bytes, off=l.pixel_offset, p=l.pixel_pitch, f=l.flag_pitch;
        assert(l.block_width==16 && l.block_height==4);
        assert(covers(n,off,p,f,w,h));
        assert(!covers(off+p*l.pixel_height_aligned-1,off,p,f,w,h));
        assert(!covers(n,off-4096,p,f,w,h));
        assert(!covers(n,off,p-256,f,w,h));
        assert(!covers(n,off,p,f-64,w,h));
        assert(!covers(n,off+1,p,f,w,h));
        std::printf("PASS %ux%u bytes=%u offset=%u pitch=%u flags=%u\n",w,h,n,off,p,f);
    }
}
