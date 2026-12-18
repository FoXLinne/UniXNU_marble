// SPDX-License-Identifier: BSD-2-Clause-Patent
// WCD938x handset-dmic-endfire on marble. No DMA or AP recording path.
// The caller owns RESET, the settled TX slave, and both muted decimators.
#pragma once
#include <stdint.h>
namespace marble_voice {
constexpr unsigned micWritable(unsigned reg) {
    switch (reg) {
        case 0x3103:return 0xce;                 // sleep control
        case 0x312a:return 0x10; case 0x3029:return 0xf0;
        case 0x3001:return 0xc0; case 0x345b:return 2;
        case 0x31e1:case 0x34d0:case 0x34d1:case 0x34d2:case 0x34d3:case 0x34d4:return 255;
        case 0x31df:case 0x300e:return 31;
        case 0x306b:case 0x306e:case 0x3071:case 0x3074:return 0xe0;
        case 0x306c:case 0x306f:case 0x3072:case 0x3075:case 0x308f:case 0x3417:return 1;
        case 0x3022:case 0x3026:return 255;      // AMIC1 and AMIC5 only
        case 0x3127:return 0x20; case 0x3408:return 0x18;
        case 0x3405:case 0x3409:return 0xf0; case 0x3457:return 3;
        case 0x300f:return 0x40; case 0x3011:return 0x3f;
        case 0x3410:return 15; case 0x3411:return 0xf0;
        default:return 0;
    }
}
template<class Io> struct MicFront {
    Io &io;
    volatile uint32_t *d;
    struct Change {uint16_t reg;uint8_t mask,before,after;};
    Change fields[40]={};
    unsigned count=0;
    bool set(unsigned reg,unsigned mask,unsigned value) {
        if (!mask || (mask&~micWritable(reg)) || value&~mask || !io.ready()) return false;
        d[1]=reg;d[2]=mask;d[3]=value;
        unsigned old=0,now=0;
        if (!io.get(reg,old) || !io.ready()) return false;
        d[4]=old&mask;
        if ((old&mask)==value) return true;
        unsigned i=0;
        for (;i<count && fields[i].reg!=reg;++i) {}
        if (i>=40) return false;
        auto &f=fields[i];
        if (i==count) {f.reg=uint16_t(reg);++count;}
        if ((old&f.mask)!=f.after) return false;
        f.before|=uint8_t(old&mask&~f.mask);
        f.mask|=uint8_t(mask);
        f.after=uint8_t((old&f.mask&~mask)|value);
        if (!io.analog(reg,(old&~mask)|value) || !io.get(reg,now) || !io.ready()) return false;
        d[4]=now&mask;d[5]=d[5]+1;
        return (now&f.mask)==f.after;
    }
    bool bootstrap() {
        if (d[0] || !io.ready()) return false;
        d[0]=1;
        constexpr unsigned biases[]={0x3022,0x3026};
        for (unsigned reg:biases) {
            unsigned value=0;
            if (!io.get(reg,value) || (value&0xc0)) return false;
        }
        // wcd938x_init_reg, TX subset only. Leave all HPH/RX controls alone.
        if (!set(0x3103,14,14) || !set(0x3103,128,128)) return false;
        io.delay(1000);
        if (!set(0x3103,64,64)) return false;
        io.delay(1000);
        if (!set(0x312a,16,0) || !set(0x3029,0xf0,0x80) ||
            !set(0x3001,128,128) || !set(0x3001,64,64)) return false;
        io.delay(10000);
        d[0]=2;
        if (!set(0x3001,64,0) || !set(0x345b,2,2) || !set(0x31e1,255,0x14) ||
            !set(0x31df,31,8)) return false;
        constexpr unsigned fb[]={0x55,0x44,0x11,0,0};
        for (unsigned i=0;i<5;++i) if (!set(0x34d0+i,255,fb[i])) return false;
        for (unsigned i=0;i<4;++i) if (!set(0x306b+3*i,0xe0,0xe0)) return false;
        unsigned trim=0;
        if (!set(0x308f,1,0) || !io.get(0x34ce,trim) ||
            !set(0x3103,14,(trim&7)<<1)) return false;
        d[0]=3;
        return true;
    }
    template<class Current> bool start(Current current,bool bottomOnly=false) {
        if (d[0]!=3 || !current()) return false;
        // 2750 mV per regulator in the board DTS, digital clocks before bias.
        d[0]=4;
        // wcd938x_micbias_control votes the whole TX digital clock group
        // even for one mic. Only the requested bias and ADC are enabled.
        if (!set(0x3022,63,35) || (!bottomOnly && (!set(0x3026,63,35) || !set(0x3127,32,0))) ||
            !set(0x3409,0xf0,0xf0) || !set(0x3408,16,16) || !set(0x3417,1,1)) return false;
        for (unsigned i=0;i<4;++i) if (!set(0x306c+3*i,1,1)) return false;
        if (!current() || !set(0x3022,0xc0,0x40) ||
            (!bottomOnly && (!current() || !set(0x3026,0xc0,0x40)))) return false;
        d[6]=bottomOnly?1:9;d[0]=5;
        if (!current() || !set(0x3408,0x18,0x18) || !set(0x3457,3,2)) return false;
        // wcd938x_enable_req pulses the TX request around each mode update.
        if (!set(0x300f,0x40,0x40) || !set(0x3410,15,3) || !set(0x300f,0x40,0) ||
            !set(0x300e,31,8)) return false;
        d[7]=1;
        if (bottomOnly) {d[0]=6;return current() && io.ready();}
        if (!current() || !set(0x3011,0x20,0x20) || !set(0x3411,0xf0,0x30) ||
            !set(0x3011,0x20,0) || !set(0x3011,31,8)) return false;
        d[7]=9;d[0]=6;
        return current() && io.ready();
    }
    bool release() {
        // A repeated request or a bandgap pulse must never be replayed
        // while unwinding. Only the original fields are put back.
        bool ok=true;
        auto restore=[&](Change &f) {
            if (!f.mask) return;
            unsigned old=0,got=0;
            if (io.get(f.reg,old) && ((old&f.mask)==f.before ||
                ((old&f.mask)==f.after && io.analog(f.reg,(old&~f.mask)|f.before) &&
                 io.get(f.reg,got) && (got&f.mask)==f.before))) {
                f.mask=0;return;
            }
            if (!d[8]) d[8]=f.reg;
            ok=false;
        };
        // Stop the ADC modes and turn both bias generators off before
        // dismantling their clocks, even after a partial power-up.
        constexpr unsigned early[]={0x3411,0x3410,0x3011,0x300f,0x3026,0x3022};
        for (auto r:early) for (unsigned i=0;i<count;++i) if (fields[i].reg==r) restore(fields[i]);
        while (count) restore(fields[--count]);
        d[9]=ok && io.ready();
        return d[9];
    }
};
}
