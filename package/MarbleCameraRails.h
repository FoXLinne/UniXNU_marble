// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// PM8008J, QUPv3 SE5. The caller must already own SE5 and hold GPIO11 and
// both parent votes. Never touch the USB repeater (0x4f) or PM8008I.
// A transaction only borrows the configured idle LDO pair. Other consumers prevent entry.
namespace MarbleCameraRails {
template<class Transport,unsigned first=4,unsigned second=5> class Macro {
    static constexpr unsigned chip=0x0c,ldos=0x0d,chipEnable=0x950;
    struct Saved {uint16_t base,mv;uint8_t mode,enable;bool changed;};
    Transport &io;
    static_assert((first==4 && second==5) || (first==2 && second==3) ||
                  (first==1 && second==7) || (first==6 && second==0));
    Saved rails[2]={{0x3f00+first*256,0,0,0,false},{0x3f00+second*256,0,0,0,false}};
    uint8_t original=0;
    bool held=false,chipChanged=false;
    bool set(unsigned slave,unsigned reg,uint8_t v) {
        uint8_t x=0;
        return io.write8(slave,reg,v) && io.read8(slave,reg,x) && x==v;
    }
    bool voltage(unsigned base,uint16_t mv) {
        uint16_t x=0;
        return io.writeLE16(ldos,base+0x40,mv) && io.readLE16(ldos,base+0x40,x) && x==mv;
    }
public:
    explicit Macro(Transport &t):io(t){}
    Macro(const Macro&)=delete;
    Macro &operator=(const Macro&)=delete;
    bool claim() {
        if (held || !io.exclusiveSE5() || !io.pm8008jReady() ||
            !io.parentsReady() || !io.read8(chip,chipEnable,original)) return false;
        for (unsigned i=0;i<7;++i) {
            uint8_t en=0;
            if (!io.read8(ldos,0x4046+i*0x100,en) || (en&0x80)) return false;
            if (i+1==first) rails[0].enable=en;
            if (i+1==second) rails[1].enable=en;
        }
        for (auto &r:rails) {
            if (r.base==0x3f00) continue;
            uint8_t state=0;
            if (!io.read8(ldos,r.base+8,state) || (state&0xa0) ||
                !io.readLE16(ldos,r.base+0x40,r.mv) || !io.read8(ldos,r.base+0x45,r.mode)) return false;
        }
        held=true;
        return true;
    }
    bool enableLdo(unsigned n,unsigned mv) {
        if (!held || !io.exclusiveSE5() || !io.parentsReady() ||
            !n || (n!=first && n!=second) ||
            mv!=(n==1?1000u:n==2?1200u:n==5?1800u:2800u)) return false;
        auto &r=rails[n==first?0:1];
        if (r.changed || (n==first && second && !rails[1].changed)) return false;
        if (!(original&1) && !chipChanged) {
            chipChanged=true;
            if (!set(chip,chipEnable,original|1)) return false;
        }
        r.changed=true;
        if (!voltage(r.base,uint16_t(mv)) || !set(ldos,r.base+0x45,(r.mode&0xf8)|7) ||
            !set(ldos,r.base+0x46,r.enable|0x80)) return false;
        for (unsigned i=0;i<10;++i) {
            io.delayUs(650);
            uint8_t state=0;
            if (!io.read8(ldos,r.base+8,state) || (state&0x20)) return false;
            if (state&0x80) return true;
        }
        return false;
    }
    bool restoreLdo(unsigned n) {
        if (!held || !io.exclusiveSE5() || (!n || (n!=first && n!=second))) return false;
        auto &r=rails[n==first?0:1];
        if (!r.changed) return true;
        if (!set(ldos,r.base+0x46,r.enable)) return false;
        if (!set(ldos,r.base+0x45,r.mode) || !voltage(r.base,r.mv)) return false;
        r.changed=false;
        return true;
    }
    bool release() {
        if (!held || !io.exclusiveSE5()) return false;
        bool a=restoreLdo(first),b=!second || restoreLdo(second);
        if (!a || !b || (chipChanged && !set(chip,chipEnable,original))) return false;
        held=false;chipChanged=false;
        return true;
    }
};
}
