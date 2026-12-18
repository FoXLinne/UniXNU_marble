// SPDX-License-Identifier: BSD-2-Clause-Patent
// marble_live.dts, va_swr_master. The TX controller on SM7475 implements
// the 1.7 CPU1 FIFO and has a 9.6 MHz bus derived from the 19.2 MHz clock.
#pragma once
#include "MarbleVoiceLpass.h"
#include "MarbleVoiceMic.h"
namespace marble_voice {
template<class Bank> struct SwrChanges {
    struct Field { Bank *bank; unsigned reg,mask,before,after; };
    Field changed[24];
    unsigned count;
    bool update(Bank &b,unsigned reg,unsigned mask,unsigned value) {
        if (count>=24 || (value&~mask)) return false;
        const unsigned old=b.read(reg);
        if (old==UINT32_MAX) return false;
        if ((old&mask)==value) return true;
        changed[count++]={&b,reg,mask,old&mask,value};
        b.write(reg,(old&~mask)|value);
        const unsigned check=b.read(reg);
        return check!=UINT32_MAX && (check&mask)==value;
    }
    unsigned restore(volatile uint32_t *detail=nullptr) {
        unsigned errors=0;
        while (count) {
            const Field &f=changed[--count];
            const unsigned now=f.bank->read(f.reg);
            if (now!=UINT32_MAX && (now&f.mask)==f.before) continue;
            if (now!=UINT32_MAX && (now&f.mask)==f.after) {
                f.bank->write(f.reg,(now&~f.mask)|f.before);
                const unsigned v=f.bank->read(f.reg);
                if (v!=UINT32_MAX && (v&f.mask)==f.before) continue;
            }
            errors|=1u<<count;
            if (detail && !detail[0]) {
                detail[0]=f.reg;detail[1]=f.before;detail[2]=f.after;
                detail[3]=now&f.mask;detail[4]=f.bank->read(f.reg)&f.mask;
            }
        }
        return errors;
    }
};
constexpr unsigned kSwrFrame=((9600000*2/(50*2*4000)-1)<<16)|(1<<3);
constexpr unsigned kSwrFifoBusy=0x1f1f00;
static inline unsigned swrAttached(unsigned status, unsigned slot) {
    const unsigned state=(status>>(2*slot))&3;
    return state==1 || state==2;
}
template<class Bank,class Delay> static bool swrReadByte(Bank &bus,Delay &delay,
            unsigned slot,unsigned tag,unsigned reg,unsigned &out) {
    if (!slot || slot>5 || !tag || tag>14 || reg>0xffff ||
        !swrAttached(bus.read(0x1090),slot) || (bus.read(0x328)&kSwrFifoBusy)) return false;
    delay(100);
    bus.write(0x320,0x01000000|(slot<<20)|(tag<<16)|reg);
    delay(250);
    for (unsigned i=0;i<30;++i) {
        const unsigned pending=(bus.read(0x328)>>16)&31;
        if (!pending) {delay(500);continue;}
        if (pending!=1) return false;
        const unsigned word=bus.read(0x334);
        if (((word>>8)&15)!=tag || (bus.read(0x200)&0xc00c8)) return false;
        out=word&255;
        return true;
    }
    return false;
}
// swrm_runtime_resume clears the link-start clash latch before using the
// command FIFO. Only acknowledge this one transient with interrupts off.
// A second clash, a foreign slot, or an outstanding command is fatal.
template<class Bank,class Delay> static bool swrSettle(Bank &bus,Delay &delay,unsigned slot,
                                                        volatile uint32_t *s) {
    if (!slot || slot>5) return false;
    auto isolated=[&](){
        return (bus.read(0x14)&1) && !bus.read(0x210) &&
               bus.read(0x1090)==(1u<<(2*slot)) && !(bus.read(0x328)&kSwrFifoBusy);
    };
    s[0]=bus.read(0x200);
    if (!isolated() || (s[0]&~14u)) return false;
    if (s[0]&8) bus.write(0x208,8);
    delay(100);
    s[1]=bus.read(0x200);
    if (!isolated() || (s[1]&~6u)) return false;
    delay(500);
    s[2]=bus.read(0x200);
    return isolated() && !(s[2]&~6u);
}
// Only the two stock analog gain fields may be changed here. Both bias
// generators and both source data ports must be off throughout the test.
template<class Io> static bool swrGainCheck(Io &io,volatile uint32_t *s) {
    constexpr unsigned regs[]={0x300e,0x3011}; // ANA_TX_CH1 and ANA_TX_CH4
    unsigned saved[2]={},target[2]={},attempted=0;
    auto quiet=[&](){
        constexpr unsigned checks[]={0x3022,0x3026,0x120,0x130,0x220,0x230};
        for (unsigned i=0;i<6;++i) {
            unsigned value=0;
            if (!io.get(checks[i],value) || (value&(i<2?0xc0u:0xffu))) {
                s[5]=i+1;
                return false;
            }
        }
        return true;
    };
    s[3]=1;
    if (!quiet()) return false;
    s[3]=2;
    for (unsigned i=0;i<2;++i) {
        if (!io.get(regs[i],saved[i]) || (saved[i]&31)>26) return false;
        target[i]=(saved[i]&~31u)|8;
        s[6+i]=saved[i]&31;
    }
    s[3]=3;
    for (unsigned i=0;i<2;++i) {
        unsigned value=0;
        if (saved[i]!=target[i]) {
            attempted|=1u<<i;
            if (!io.put(regs[i],target[i])) break;
        }
        if (!io.get(regs[i],value) || value!=target[i]) break;
        s[8]=s[8]|(1u<<i);
    }
    s[9]=attempted;
    s[3]=4;
    for (unsigned j=2;j;--j) {
        const unsigned i=j-1;
        unsigned value=0;
        if (!io.get(regs[i],value)) continue;
        if (value!=saved[i] && (attempted&(1u<<i)) && value==target[i]) {
            if (!io.put(regs[i],saved[i]) || !io.get(regs[i],value)) continue;
        }
        if (value==saved[i]) s[10]=s[10]|(1u<<i);
    }
    s[11]=quiet();
    s[3]=5;
    s[12]=s[8]==3 && s[10]==3 && s[11];
    return s[12];
}
template<class Bank,class Delay> struct SwrCodecIo {
    Bank &bus;
    Delay &delay;
    unsigned slot,tag;
    volatile uint32_t *s;
    unsigned next() {tag=tag==14?1:tag+1;return tag;}
    bool ready() {
        return slot && slot<=5 && (bus.read(0x14)&1) && !bus.read(0x210) &&
               bus.read(0x1090)==(1u<<(2*slot)) &&
               !(bus.read(0x200)&~6u) && !(bus.read(0x328)&kSwrFifoBusy);
    }
    bool get(unsigned reg,unsigned &value) {
        s[4]=reg;
        if (!ready() || !swrReadByte(bus,delay,slot,next(),reg,value)) return false;
        s[13]=s[13]+1;
        return true;
    }
    bool put(unsigned reg,unsigned value) {
        return (reg==0x300e || reg==0x3011) && writeByte(reg,value);
    }
    bool analog(unsigned reg,unsigned value) {
        return micWritable(reg) && writeByte(reg,value);
    }
    bool port(unsigned reg,unsigned value) {
        const unsigned off=reg&255;
        if ((reg>>8)!=1 && (reg>>8)!=2) return false;
        if (off!=2 && off!=3 && off!=5 && !((off&0xe0)==0x20 &&
            ((off&15)==0 || ((off&15)>=2 && (off&15)<=6) || (off&15)==8))) return false;
        return writeByte(reg,value);
    }
private:
    bool writeByte(unsigned reg,unsigned value) {
        s[4]=reg;
        if (value>255 || !ready()) return false;
        bus.write(0x31c,(value<<24)|(slot<<20)|(next()<<16)|reg);
        s[14]=s[14]+1;
        delay(150);
        for (unsigned j=0;j<20 && (bus.read(0x328)&kSwrFifoBusy);++j) delay(100);
        return ready();
    }
};
struct SwrObserve {
    template<class Io> void operator()(Io &) const {}
};
// Caller holds all PRM resources and owns the VA gate. An optional client
// can use the selected WCD only during the attached, exclusive interval.
template<class Bank,class Delay,class Use=SwrObserve> static bool swrIdentify(Bank &bus,Bank &va,Bank &gpio,
        Bank &lpi,Bank &slew,bool supply,Delay delay,volatile uint32_t *r,
        volatile uint32_t *audit=nullptr,bool resetOwned=false,bool detach=false,
        volatile uint32_t *codec=nullptr,Use use={}) {
    if (r[0]) return false;
    r[0]=1;r[1]=supply;
    constexpr unsigned reset=kWcdReset*4096;
    if (!supply || bus.read(0)!=0x01070000 || bus.read(0x100)!=0x03b84080 ||
        (va.read(8)&3)!=1 || bus.read(4) || bus.read(0x1090) ||
        (bus.read(0x14)&1) || (bus.read(0x328)&kSwrFifoBusy)) return false;
    r[0]=2;
    r[2]=bus.read(0x210);r[3]=bus.read(0x200);
    if (r[2] || r[3] || (gpio.read(reset)&0x3ff)!=1 || (gpio.read(reset+4)&3)) return false;
    for (auto pin:kSwrPins) if ((lpi.read(pin*4096)&0x3ff)!=1) return false;
    SwrChanges<Bank> pins={},regs={};
    const unsigned cfg[]={0x101c,0x500,0x1048,0x314,0x18,0x1044,4,0x210};
    unsigned initial[8]={};
    for (unsigned i=0;i<8;++i) {
        initial[i]=bus.read(cfg[i]);
        if (initial[i]==UINT32_MAX) return false;
    }
    auto pulse=[&]() {
        const auto ctrl=va.read(8);
        if (ctrl>255 || (ctrl&3)!=1) return false;
        va.write(8,ctrl&~1u);
        va.write(8,(ctrl&~1u)|2u);
        va.write(8,ctrl|2u);
        va.write(8,ctrl);
        delay(50);
        return va.read(8)==ctrl && bus.read(0)==0x01070000 && !bus.read(4) &&
               !bus.read(0x210) && !(bus.read(0x14)&1);
    };
    auto attempt=[&]() {
        r[0]=3;
        if (!pins.update(gpio,reset,0x3ff,0x3c0)) return false;
        delay(100);
        if (!pins.update(gpio,reset+4,2,2)) return false;
        delay(2000);
        r[4]=gpio.read(reset+4)&3;
        for (auto pin:kSwrPins)
            if (!pins.update(lpi,pin*4096,0x3ff,pin?0x46:0x44)) return false;
        if (!pins.update(slew,0,0xff,0x55)) return false;
        r[0]=4;
        // Pulse reset around clock enable only on the proven idle master.
        if (!pulse()) return false;
        r[0]=5;
        auto set=[&](unsigned reg,unsigned mask,unsigned value) {
            delay(50);
            r[5]=reg;
            return regs.update(bus,reg,mask,value);
        };
        if (!set(0x101c,0xff07ff,kSwrFrame) || !set(0x500,1,1) ||
            !set(0x1048,0x3e0000,0x3e0000) || !set(0x314,0x80000007,3) ||
            !set(0x18,3,1) || !set(0x1044,7,4) || !set(4,3,2) || !set(4,3,3)) return false;
        r[0]=6;
        for (unsigned i=0;i<100;++i) {
            delay(500);
            r[6]=bus.read(0x14);
            if (r[6]!=UINT32_MAX && (r[6]&1)) break;
        }
        if (!(r[6]&1) || r[6]==UINT32_MAX || !set(0x314,0x80000007,0x80000003)) return false;
        r[0]=7;
        for (unsigned t=0;t<100;++t) {
            const auto status=bus.read(0x1090);
            r[7]=status;r[8]=bus.read(0x504);
            for (unsigned i=1;i<=5;++i) {
                if (!swrAttached(status,i)) continue;
                const unsigned hi=bus.read(0x534+i*8)&0xffff;
                const unsigned lo=bus.read(0x530+i*8);
                if (hi!=0xd || lo!=0x01170223) continue;
                r[9]=i;r[0]=8;
                if (codec && !swrSettle(bus,delay,i,codec)) return false;
                // SCP_DevId is the part address in wire order. Publish only
                // the match and the number of tagged reads completed.
                uint64_t address=0;
                for (unsigned b=0;b<6;++b) {
                    unsigned byte=0;
                    if (!swrReadByte(bus,delay,i,b+1,0x50+b,byte)) return false;
                    address=(address<<8)|byte;r[10]=b+1;
                }
                r[11]=address==0x230217010d00ull || address==0x000d01170223ull;
                r[0]=9;
                if (audit && r[11]) {
                    unsigned variant=0;
                    if (!swrReadByte(bus,delay,i,7,0x34b0,variant)) return false;
                    audit[5]=(variant>>1)&15;
                    audit[6]=1;
                    if (codec && !audit[5]) {
                        SwrCodecIo<Bank,Delay> io={bus,delay,i,7,codec};
                        if (swrGainCheck(io,codec) && resetOwned && detach && io.ready()) use(io);
                        codec[15]=bus.read(0x200);
                    }
                }
                return r[11]!=0;
            }
            delay(1000);
        }
        return false;
    };
    const bool ok=attempt();
    if (detach && ok && audit && (bus.read(0x14)&1) && r[9] && r[9]<=5 &&
        !(r[7]&~(3u<<(2*r[9]))) && (gpio.read(reset)&0x3ff)==0x3c0 &&
        (gpio.read(reset+4)&2) && !(bus.read(0x328)&kSwrFifoBusy)) {
        // While the link still runs, let the enumerator see WCD dropout.
        // The reset pin's original output latch was low.
        gpio.write(reset+4,0);
        for (unsigned i=0;i<30;++i) {
            delay(500);
            if (!(gpio.read(reset+4)&3) && !bus.read(0x1090)) break;
        }
        audit[15]=bus.read(0x1090)?1:2;
    }
    if (r[0]>=5) {
        r[12]=bus.read(0x200);r[13]=bus.read(0x328);
        r[14]=bus.read(0x1044);r[15]=bus.read(0x101c);
    }
    r[16]=regs.restore(audit);
    if (r[0]>=5) {
        for (unsigned i=0;i<50 && (bus.read(0x14)&1);++i) delay(500);
        r[17]=bus.read(0x14);
        // Acknowledge only new status on a previously idle master with interrupts disabled.
        const auto pending=bus.read(0x200);
        // Qualcomm swrm_master_init clears all status bits. At teardown
        // only acknowledge observed events on our detached, idle master.
        if (pending && pending!=UINT32_MAX && !bus.read(0x210)) {
            const bool gone=detach && audit && audit[15]==2 && !(bus.read(0x14)&1) &&
                            !bus.read(0x1090) && !(bus.read(0x328)&kSwrFifoBusy);
            bus.write(0x208,pending&(gone?0x801dfdffu:0x1dfdffu));
        }
        r[18]=bus.read(0x200);
    }
    r[19]=pins.restore();
    r[20]=!r[16] && !r[19] && !(r[17]&1) && !r[18];
    if (audit && r[0]>=5) {
        // COMP_CFG disable may change a command field asynchronously. Verify
        // the complete idle image once the link and codec are both down.
        auto compare=[&]() {
            unsigned mismatch=0;
            for (unsigned i=0;i<8;++i) if (bus.read(cfg[i])!=initial[i]) mismatch|=1u<<i;
            return mismatch;
        };
        delay(100);
        audit[7]=compare();
        const auto oldSlots=bus.read(0x1090);
        // On marble, 0x1044 is a latched START command. Once COMP_CFG is
        // off, SLV_STATUS also retains the last slot until the next reset.
        // Never reset if another slot appeared or another owner is active.
        const bool retained=resetOwned && r[11] && r[9] && r[9]<=5 && oldSlots==r[7] &&
            swrAttached(oldSlots,r[9]) && !(oldSlots&~(3u<<(2*r[9]))) &&
            audit[7]==(1u<<5) && audit[0]==0x1044 && !audit[1] &&
            audit[2]==4 && audit[3]==4 && audit[4]==4 && bus.read(0x1044)==4;
        if (audit[7] && !r[19] && !(gpio.read(reset+4)&3) && !bus.read(4) &&
            !bus.read(0x210) && !bus.read(0x200) && !(bus.read(0x14)&1) &&
            !(bus.read(0x328)&kSwrFifoBusy) && (!oldSlots || retained)) {
            audit[8]=1;
            if (detach) {
                // SWRM 1.7 cold reinitialization uses two SW_RESET strobes.
                bus.write(8,1);bus.write(8,1);delay(100);
            }
            audit[9]=pulse();
            if (detach && audit[9]) {
                for (unsigned i=0;i<20;++i) {
                    delay(500);
                    if (!bus.read(0x1090) && !(bus.read(0x328)&kSwrFifoBusy)) break;
                }
            }
        }
        audit[10]=compare();
        audit[11]=bus.read(0x1090);
        audit[12]=bus.read(0x14);
        audit[13]=bus.read(0x200);
        audit[14]=bus.read(0x328)&kSwrFifoBusy;
        r[20]=!r[19] && (!audit[8] || audit[9]) && !audit[10] && !audit[11] &&
              !(audit[12]&1) && !audit[13] && !audit[14];
    }
    r[21]=ok && r[20];
    return r[21];
}
}
