// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// GC02M1 transactions, on the dedicated CCI1/M0 pins. The caller
// supplies a powered, reset-released, clocked device and exclusive pin lease.
// No bus scan, bus recovery or PMIC traffic. Writes require a matched ID.
namespace MarbleMacroId {
template<class Lines> class Reader {
protected:
    Lines &io;
    bool lost=false,matched=false;
    unsigned step=0;
    void half(){io.delayUs(5);}
    bool high() {
        io.releaseScl();
        for (unsigned i=0;i<50;++i) {
            if (io.scl()) {half();return true;}
            io.delayUs(2);
        }
        return false;
    }
    bool start() {
        io.releaseSda();half();
        if (!high() || !io.sda()) {lost=true;return false;}
        io.lowSda();half();io.lowScl();return true;
    }
    bool bit(bool release,bool check,bool *out=nullptr) {
        if (release) io.releaseSda();else io.lowSda();
        half();
        if (!high()) return false;
        if (out) *out=io.sda();
        if (check && release && !io.sda()) {lost=true;return false;}
        io.lowScl();return true;
    }
    bool write(uint8_t x) {
        for (unsigned mask=0x80;mask;mask>>=1) if (!bit(x&mask,true)) return false;
        bool nack=true;
        return bit(true,false,&nack) && !nack;
    }
    bool read(uint8_t &x,bool last) {
        uint8_t v=0;
        for (unsigned i=0;i<8;++i) {
            bool one=false;
            if (!bit(true,false,&one)) return false;
            v=uint8_t((v<<1)|one);
        }
        x=v;
        return bit(last,true);
    }
    bool finish(bool ok) {
        if (!lost) {
            io.lowScl();io.lowSda();half();
            if (!high()) ok=false;
        }
        io.releaseSda();io.releaseScl();half();
        if (!ok || !io.scl() || !io.sda() || !io.leasedAndPowered()) return false;
        return true;
    }
public:
    explicit Reader(Lines &pins):io(pins){}
    unsigned progress() const {return step;}
    bool identify(uint16_t &id) {
        id=0;lost=false;matched=false;step=0;
        if (!io.leasedAndPowered()) return false;
        uint8_t a=0,b=0;
        bool ok=start() && (++step,write(0x6e)) && (++step,write(0xf0)) && (++step,start()) &&
            (++step,write(0x6f)) && (++step,read(a,false)) && (++step,read(b,true));
        if(ok)++step;
        if (!finish(ok)) return false;
        id=uint16_t((unsigned(a)<<8)|b);
        matched=id==0x02e0;
        return matched;
    }
    // Dedicated start command. The standby table remains unable to start CSI.
    bool streamOn() {
        if (!writeStandby(0xfe,0) || !writeStandby(0x17,0x83)) return false;
        lost=false;
        matched=finish(start() && write(0x6e) && write(0x3e) && write(0x90));
        return matched;
    }
    bool streamOff() {
        uint16_t id=0;
        if (!matched && !identify(id)) return false;
        uint8_t value=0xff;
        if(!writeStandby(0xfe,0) || !writeStandby(0x3e,0))return false;
        // A streaming GC02M1 latches the command on its own frame boundary.
        // Do not rewrite it between polls. Allow three 30 Hz frame periods.
        for(unsigned n=0;n<50;++n){
            if(!readByte(0x3e,value))return false;
            if(!value)return true;
            io.delayUs(2000);
        }
        return false;
    }
    bool writeStandby(uint8_t reg,uint8_t value) {
        if (!matched || !io.leasedAndPowered() || (reg==0x3e && value)) return false;
        lost=false;
        matched=finish(start() && write(0x6e) && write(reg) && write(value));
        return matched;
    }
    bool readByte(unsigned reg,uint8_t &value) {
        if (reg > 0xff) return false;
        if (!matched || !io.leasedAndPowered()) return false;
        lost=false;
        uint8_t v=0;
        matched=finish(start() && write(0x6e) && write(uint8_t(reg)) && start() && write(0x6f) && read(v,true));
        if (matched) value=v;
        return matched;
    }
};
}
