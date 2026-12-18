// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7475 SWRM v1.7. Follow swrm_get_ssp_period / enable_bank_switch in
// swr-mstr-ctrl.c and wcd938x_swr_slv_get_current_bank in wcd938x.c.
// The enumerator runs on bank 0 (50 x 2). Only bank 1 carries microphone
// data (50 x 16). Keep the original empty bank intact for disconnect.
#pragma once
#include "MarbleVoiceSwr.h"
namespace marble_voice {
constexpr unsigned kMicFrame=((9600000*2/(50*16*4000)-1)<<16)|(1<<3)|7;
constexpr unsigned kFrameMask=0xff07ff;
static_assert(kSwrFrame==0x002f0008 && kMicFrame==0x0005000f);
template<class Io> struct MicFrame {
    Io &io;
    volatile uint32_t *d;
    bool sent=false;
    bool match(unsigned bank,unsigned at) {
        unsigned value=0;
        const unsigned master=io.bus.read(0x104c);
        d[at]=master;
        if (master==UINT32_MAX || !io.ready() || !io.get(0x44,value)) return false;
        d[at+1]=value;
        return io.ready() && (master&1)==bank && ((value>>6)&1)==bank;
    }
    bool idle() {
        for (unsigned i=0;i<16;++i) d[i]=0;
        d[0]=1;d[1]=io.bus.read(0x101c);
        return (d[1]&kFrameMask)==kSwrFrame && match(0,2);
    }
    bool select(unsigned bank,unsigned at) {
        constexpr unsigned done=0x100000;
        const unsigned frame=bank?kMicFrame:kSwrFrame;
        if (!io.ready() || (io.bus.read(0x101c+0x40*bank)&kFrameMask)!=frame) return false;
        // Dedicated broadcast ID 15, address 15. Only the already verified
        // WCD TX slave is attached. Do not clear any unrelated event.
        io.bus.write(0x31c,((frame&255)<<24)|0xff0000u|(0x60+0x10*bank));
        io.delay(10000);
        for (unsigned poll=0;poll<40;++poll) {
            const unsigned irq=io.bus.read(0x200);
            d[at]=d[at]|irq;
            if (irq==UINT32_MAX || (irq&~(done|6u))) return false;
            if (irq&done) io.bus.write(0x208,done);
            const unsigned m=io.bus.read(0x104c);
            d[at+1]=m;d[at+3]=poll+1;
            if (m!=UINT32_MAX && (m&1)==bank && io.ready())
                return match(bank,at+1);
            io.delay(250);
        }
        return false;
    }
    bool start() {
        if (sent || d[0]!=1 || !match(0,2)) return false;
        d[0]=2;d[4]=io.bus.read(0x105c);
        if ((d[4]&kFrameMask)!=kMicFrame) return false;
        sent=true;
        if (!select(1,5)) return false;
        d[0]=3;
        return true;
    }
    bool stop() {
        if (!sent) return true;
        // Also return a partially completed switch to the known empty bank.
        if (!select(0,9)) return false;
        sent=false;d[13]=1;
        return true;
    }
};
}
