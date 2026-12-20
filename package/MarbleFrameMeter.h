// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// The scanout lock serializes all updates. No allocation or timer per frame.
struct MarbleFrameMeter {
    static constexpr unsigned width=252,height=46,right=20,top=151;
    uint64_t times[256],lastPaint;
    uint32_t pixels[height][width];
    unsigned first,count,fps;
    int temperature;
    bool valid;
    static constexpr uint32_t ink=0xfff2f6fa,base=0xff17202b,teal=0xff72edca;
    void text(unsigned x,unsigned y,char c,unsigned scale,uint32_t color) {
        static constexpr uint8_t glyphs[][7]={
            {14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},
            {30,1,1,14,1,1,30},{2,6,10,18,31,2,2},{31,16,16,30,1,1,30},
            {6,8,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},
            {14,17,17,15,1,2,12},{14,17,16,16,16,17,14},{31,16,16,30,16,16,16},
            {30,17,17,30,16,16,16},{15,16,16,14,1,1,30},{6,9,9,6,0,0,0},
            {0,0,0,0,0,6,6},{0,0,0,14,0,0,0}
        };
        unsigned i=c>='0' && c<='9'?unsigned(c-'0'):c=='C'?10:c=='F'?11:c=='P'?12:
            c=='S'?13:c=='o'?14:c=='.'?15:16;
        if (x+5*scale>width || y+7*scale>height) return;
        for (unsigned r=0;r<7*scale;++r) for (unsigned k=0;k<5*scale;++k)
            if (glyphs[i][r/scale]&(16u>>(k/scale))) pixels[y+r][x+k]=color;
    }
    static unsigned inset(unsigned y) {
        const unsigned h=y<height/2?y:height-1-y;
        static constexpr uint8_t pad[]={12,9,7,6,5,4,3,2,2,1,1,1};
        return h<sizeof pad?pad[h]:0;
    }
    void paint() {
        for (unsigned y=0;y<height;++y) for (unsigned x=0;x<width;++x)
            pixels[y][x]=(x==124 && y>=10 && y<36)?0xff495460:base;
        unsigned t=unsigned((temperature<0?-temperature:temperature)+5)/10;
        const auto tint=!valid?ink:t>=450?0xffff967c:t>=400?0xffffce75:teal;
        if (valid && temperature<0) text(3,16,'-',2,tint);
        text(15,12,valid?char('0'+t/100):'-',3,tint);
        text(34,12,valid?char('0'+t/10%10):'-',3,tint);
        text(50,12,'.',3,tint);
        text(65,12,valid?char('0'+t%10):'-',3,tint);
        text(83,10,'o',2,tint);text(96,12,'C',3,tint);
        if (fps>=100) text(136,12,char('0'+fps/100),3,ink);
        if (fps>=10) text(155,12,char('0'+fps/10%10),3,ink);
        text(174,12,char('0'+fps%10),3,ink);
        text(198,16,'F',2,teal);text(211,16,'P',2,teal);text(224,16,'S',2,teal);
    }
    void frame(uint64_t now,int centi,bool measured) {
        while (count && now-times[first]>=1000000000ULL) {first=(first+1)%256;--count;}
        if (count==256) {first=(first+1)%256;--count;}
        times[(first+count)%256]=now;++count;
        if (!lastPaint || now-lastPaint>=250000000ULL) {
            lastPaint=now;fps=count;
            valid=measured && centi>=-4000 && centi<=9000;temperature=valid?centi:0;
            paint();
        }
    }
    void draw(volatile uint32_t *dst,unsigned pitch) const {
        if (!dst || pitch<width) return;
        for (unsigned y=0;y<height;++y) {
            const unsigned pad=inset(y);
            for (unsigned x=pad;x<width-pad;++x) dst[y*pitch+x]=pixels[y][x];
        }
    }
};
