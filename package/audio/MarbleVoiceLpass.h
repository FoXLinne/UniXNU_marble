// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7475, lpass-cdc-clk-rsc-mngr and va_swr_master in marble_live.dts.
// The VA macro, not the TX macro, owns the WCD938x TX SoundWire bus.
#pragma once
#include <stdint.h>
namespace marble_voice {
constexpr uint64_t kVaBase=0x033f0000, kTxBase=0x03220000, kSwrBase=0x033b0000;
constexpr uint64_t kLpiBase=0x03440000, kSlewBase=0x034da000;
constexpr unsigned kWcdReset=43;
constexpr unsigned kSwrPins[]={0,1,2,14};
struct VaGate {
    static constexpr unsigned count=7;
    unsigned prior[count],last[count],modified;
    volatile uint32_t *audit;
    bool failed,restored;
    static constexpr unsigned offset(unsigned i) {
        return i>=4?0xd0+4*(i-4):(i==0?0:(i==1?4:(i==2?0x80:8)));
    }
    static constexpr unsigned mask(unsigned i) {
        return i>=4?0xee:(i==0?1:(i==1?3:(i==2?2:3)));
    }
    template<class Bank> bool enter(Bank &va,volatile uint32_t *trace=nullptr) {
        if (modified || failed || restored) return false;
        audit=trace;
        if (audit) for (unsigned i=0;i<12;++i) audit[i]=0;
        for (unsigned i=0;i<4;++i) {
            const unsigned val=va.read(offset(i));
            if (val>255) {failed=true;return false;}
            prior[i]=last[i]=val&mask(i);
        }
        // Never reset an already running bus or borrow another user's clock.
        if (prior[0] || prior[1] || prior[3]) {failed=true;return false;}
        auto apply=[&](unsigned i,unsigned field) {
            const unsigned reg=offset(i),bits=mask(i);
            const unsigned before=va.read(reg);
            if (before>255 || (before&bits)!=last[i]) return false;
            va.write(reg,(before&~bits)|field);
            modified|=1u<<i;
            const unsigned after=va.read(reg);
            const bool cleared=i==1 && field==3 && (after&bits)==1;
            if (after>255 || ((after&bits)!=field && !cleared)) return false;
            last[i]=after&bits;
            return true;
        };
        // qcom,fs-gen-sequence, followed by the VA SoundWire clock gate.
        // The first observation never drives the reset line or bus pins.
        if (!apply(0,1) || !apply(1,3) || !apply(1,1) || !apply(2,2) || !apply(3,1)) {
            failed=true;
            return false;
        }
        // lpass_cdc_va_macro_init on marble sets all six SWR mic clock
        // dividers. As in hakios_dada_audio, wait for VA MCLK and FS first.
        // These are VA offsets, independent of the TX decimator selection.
        for (unsigned i=4;i<count;++i) {
            const unsigned before=va.read(offset(i));
            if (audit) audit[i-4]=before;
            if (before>255) {failed=true;return false;}
            prior[i]=last[i]=before&mask(i);
            if (prior[i]!=0xcc && !apply(i,0xcc)) {failed=true;return false;}
            const unsigned after=va.read(offset(i));
            if (audit) audit[i-1]=after;
            if (after>255 || (after&mask(i))!=0xcc) {failed=true;return false;}
        }
        if (audit) {audit[9]=1;audit[10]=modified>>4;}
        return true;
    }
    template<class Bank> bool leave(Bank &va) {
        if (restored) return false;
        for (unsigned j=count;j;--j) {
            const unsigned i=j-1,bit=1u<<i;
            if (!(modified&bit)) {
                if (i>=4 && audit && audit[9]) audit[i+2]=va.read(offset(i));
                continue;
            }
            const unsigned reg=offset(i),bits=mask(i);
            const unsigned current=va.read(reg);
            if (current>255 || ((current&bits)!=last[i] && (current&bits)!=prior[i])) return false;
            if ((current&bits)!=prior[i]) va.write(reg,(current&~bits)|prior[i]);
            const unsigned check=va.read(reg);
            if (i>=4 && audit) audit[i+2]=check;
            if (check>255 || (check&bits)!=prior[i]) return false;
            modified&=~bit;
        }
        if (audit) audit[11]=1;
        restored=true;
        return true;
    }
};
static inline bool swrVersion(unsigned value) {
    return value==0x01050000 || value==0x01050001 || value==0x01060000 || value==0x01070000;
}
}
