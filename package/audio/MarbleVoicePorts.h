// SPDX-License-Identifier: BSD-2-Clause-Patent
// marble_live.dts WCD938x TX slave and VA SWRM 1.7, normal 9.6 MHz UC0.
// mixer_paths_overlay_static.xml handset-dmic-endfire assigns the two
// analogue inputs to different master ports. No ADC or bias vote here.
#pragma once
#include "MarbleMicFrame.h"
namespace marble_voice {
struct MicPort {
    unsigned slave,master,channel,lane,offset,dec,mux;
};
constexpr MicPort kMicPorts[]={
    {1,2,1,1,0,1,5},  // ADC1 -> TX2_CH1 -> SWR_MIC4
    {2,3,2,2,0,3,10}  // ADC4 -> TX3_CH2 -> SWR_MIC9
};
// XiguaAudioPcm::captureMic uses a mono endpoint with mask 1. Route
// the actual bottom ADC to DEC0 as in marble's va-mic-enroll mapping.
// Retain ADC_NORMAL and its 9.6 MHz clock instead of changing bus rates.
constexpr MicPort kBottomPort[]={{1,2,1,1,0,0,5}};
struct MicPath {
    const MicPort *ports;
    unsigned count,mask;
    constexpr const MicPort *begin() const {return ports;}
    constexpr const MicPort *end() const {return ports+count;}
};
constexpr MicPath kCallPath{kMicPorts,2,10},kMemoPath{kBottomPort,1,1};
// The analog high-pass gate sequence follows lpass-cdc-tx-macro.c.
// Preserve the actual pre-session corner for the 300 ms settle transition.
template<class Bank,class Delay> static bool micHpf(Bank &tx,SwrChanges<Bank> &changes,
        const unsigned *corners,bool settled,Delay delay,const MicPath &path=kCallPath) {
    unsigned i=0;
    for (const auto &p:path) {
        const unsigned ctl=0x400+0x80*p.dec,corner=corners[i++];
        if (corner==0x40) continue;
        if ((corner&~0x60u) || (tx.read(ctl)&0x3f)!=0x34) return false;
        if (settled && !changes.update(tx,ctl+4,0x60,corner)) return false;
        if (!changes.update(tx,ctl+24,3,2)) return false;
        if (settled) delay(20); // one sample at 48 kHz
        if (!changes.update(tx,ctl+24,3,1)) return false;
        if (!settled) delay(6000);
    }
    return true;
}
// LPI GPIO input bit only. Counts have no sequence or sampled audio.
template<class Bank> static void micLanes(Bank &lpi,volatile uint32_t *s) {
    constexpr unsigned pins[]={0,1,2,14};
    for (unsigned j=0;j<4;++j) {
        const unsigned reg=pins[j]*4096+4;
        unsigned last=lpi.read(reg)&1,high=0,edges=0;
        for (unsigned i=0;i<128;++i) {
            unsigned v=lpi.read(reg)&1;
            high+=v;edges+=v!=last;last=v;
        }
        s[1+j]+=high;s[5+j]+=edges;
    }
    ++s[0];
}
template<class Bank,class Io> struct MicPorts {
    Bank &tx;
    Io &io;
    volatile uint32_t *s;
    volatile uint32_t *audit=nullptr;
    volatile uint32_t *dp=nullptr;
    const MicPath &path=kCallPath;
    SwrChanges<Bank> macro{},master{};
    struct Byte {uint16_t reg;uint8_t before,after;};
    Byte changed[36]={};
    unsigned count=0,corner[2]={};
    bool controller(unsigned reg,unsigned mask,unsigned value) {
        s[2]=reg;
        if (dp) {
            dp[0]=reg;dp[1]=mask;dp[2]=io.bus.read(reg);dp[3]=value;
        }
        bool ok=master.update(io.bus,reg,mask,value);
        if (dp) {
            dp[4]=io.bus.read(reg);dp[5]=io.bus.read(0x200);dp[6]=master.count;
        }
        return ok && io.ready();
    }
    bool horizontal(unsigned reg) {
        // On the SM7475 TX block, optional PDM HCTRL reads as zero after
        // the stock write. Accept that exact read-as-zero case only. Other
        // controller fields still require a full readback match.
        const unsigned before=io.bus.read(reg),saved=master.count;
        if (controller(reg,0xff,0xf0)) return true;
        return !before && master.count==saved+1 && !io.bus.read(reg) && io.ready();
    }
    bool setByte(unsigned reg,unsigned value) {
        unsigned old=0,got=0;
        s[2]=reg;
        if (audit) {audit[0]=reg;audit[1]=1;audit[2]=io.bus.read(0x200);}
        if (value>255 || count>=36 || !io.get(reg,old)) return false;
        if (audit) {audit[1]=2;audit[3]=io.bus.read(0x200);}
        if (!io.ready()) return false;
        s[3]=old;s[4]=value;
        if (old==value) return true;
        changed[count++]={uint16_t(reg),uint8_t(old),uint8_t(value)};
        if (!io.port(reg,value)) return false;
        if (audit) {audit[1]=3;audit[4]=io.bus.read(0x200);}
        if (!io.get(reg,got)) return false;
        if (audit) {audit[1]=4;audit[5]=io.bus.read(0x200);}
        if (!io.ready()) return false;
        s[5]=got;
        return got==value;
    }
    bool idle() {
        // Check both WCD supplies and both data ports even for a single mic.
        for (const auto &p:kCallPath) {
            unsigned value=0;
            if (!io.get(p.slave==1?0x3022:0x3026,value) || (value&0xc0)) return false;
            for (unsigned b=0;b<2;++b) {
                if (!io.get(0x100*p.slave+0x20+0x10*b,value) || value ||
                    (io.bus.read(0x1024+0x100*p.master+0x40*b)>>24)) return false;
            }
            if (tx.read(0x400+0x80*p.dec)&0x20) return false;
        }
        return !(tx.read(0x400)&0x20);
    }
    bool clocks() {
        if (s[0] || !io.ready() || (tx.read(0)&1) || (tx.read(4)&1)) return false;
        s[0]=1;
        if (!idle()) return false;
        s[0]=2;
        if (!macro.update(tx,0,1,1) || !macro.update(tx,4,1,1)) return false;
        for (const auto &p:path) {
            const unsigned mux=0x100+8*p.dec, ctl=0x400+0x80*p.dec;
            s[1]=p.dec;
            s[2]=ctl;
            corner[&p-path.ports]=tx.read(ctl+4)&0x60;
            if (!macro.update(tx,ctl,0x3f,0x14)) return false;
            s[2]=mux;
            if (!macro.update(tx,mux,15,p.mux) || !macro.update(tx,mux+4,3,1) ||
                !macro.update(tx,ctl+4,0xe6,0x40)) return false;
            s[6]=s[6]|(1u<<p.dec);
        }
        return true;
    }
    bool connect(bool streaming=false) {
        if (s[0]!=2 || s[6]!=path.mask || !io.ready()) return false;
        for (const auto &p:path) {
            s[0]=3;s[1]=p.dec;
            const unsigned slave=0x100*p.slave,control=0x1024+0x100*p.master;
            // Live streams prepare only the inactive bank. The older
            // readback-only test can exercise both banks while muted.
            for (unsigned bank=streaming?1:0;bank<2;++bank) {
                const unsigned a=slave+0x20+0x10*bank;
                // The UC0 ADC ports need neither an interval high byte nor
                // a second offset. An optional register read on DP1 left
                // status bit 31 latched on SWRM 1.7. Leave unused fields
                // at hardware reset, as the 9.6 MHz WCD profile permits.
                if (!setByte(a+2,1) || !setByte(a+4,p.offset) || !setByte(a+8,p.lane)) return false;
            }
            s[0]=4;
            if ((!streaming && !setByte(slave+0x20,p.channel)) || !setByte(slave+0x30,p.channel)) return false;
            s[7]=s[7]|(1u<<p.slave);
            s[0]=5;s[2]=control;
            // swrm_copy_data_port_config leaves the optional WCD HCTRL
            // alone but programs the controller's full horizontal range
            // (HSTART=0, HSTOP=15) even when UC0 has no explicit pair.
            // The two independent TX lanes both use offset zero.
            if (dp) {
                auto *d=dp+8+8*(p.master-2);
                d[0]=io.bus.read(control+8);d[1]=io.bus.read(control+16);
                d[2]=io.bus.read(control+0x50);d[3]=io.bus.read(control+0x28);
            }
            for (unsigned bank=streaming?1:0;bank<2;++bank) {
                const unsigned a=control+0x40*bank;
                if (!controller(a,UINT32_MAX,1|(p.offset<<8)|(p.channel<<24)) ||
                    !controller(a+24,0xff,0) || !controller(a+4,7,p.lane) ||
                    !horizontal(a+16)) return false;
                if (dp) {
                    dp[9+8*(p.master-2)+bank]=io.bus.read(a+16);
                    auto *d=dp+12+8*(p.master-2)+2*bank;
                    d[0]=io.bus.read(a);d[1]=io.bus.read(a+4);
                }
            }
            s[8]=s[8]|(1u<<p.master);
        }
        s[0]=6;
        if (streaming && !controller(0x105c,kFrameMask,kMicFrame)) return false;
        for (const auto &p:path) {
            const unsigned ctl=0x400+0x80*p.dec;
            if (!macro.update(tx,ctl,0x20,0x20)) return false;
            // As in lpass_cdc_tx_macro_enable_dec, re-latch the current
            // digital gain after enabling the decimator. No added gain.
            if (streaming) {
                unsigned gain=tx.read(ctl+12);
                if (gain>255) return false;
                tx.write(ctl+12,gain);
                if (tx.read(ctl+12)!=gain) return false;
            }
        }
        if (streaming && !micHpf(tx,macro,corner,false,[&](unsigned us){io.delay(us);},path)) return false;
        s[9]=io.bus.read(0x200);
        for (const auto &p:path) {
            const unsigned i=10+unsigned(&p-path.ports);
            s[i]=tx.read(0x400+0x80*p.dec);
            if ((s[i]&0x3f)!=0x34) return false;
        }
        return io.ready();
    }
    bool release() {
        s[12]=master.restore();s[13]=count;
        while (count) {
            const auto &c=changed[--count];
            unsigned value=0;
            if (io.get(c.reg,value) && (value==c.before || (value==c.after && io.port(c.reg,c.before) &&
                io.get(c.reg,value) && value==c.before))) continue;
            if (!s[14]) s[14]=c.reg;
        }
        s[15]=macro.restore();
        s[16]=io.ready() && idle();
        s[17]=!s[12] && !s[14] && !s[15] && s[16];
        return s[17];
    }
};
template<class Bank,class Io> static void micPortProbe(Bank &tx,Io &io,volatile uint32_t *s,
        volatile uint32_t *audit=nullptr,volatile uint32_t *dp=nullptr) {
    if (s[0]) return;
    MicPorts<Bank,Io> route{tx,io,s,audit,dp};
    const bool on=route.clocks() && route.connect();
    s[18]=on;
    if (on) io.delay(2000);
    s[19]=io.bus.read(0x200);
    if (dp) dp[7]=io.bus.read(0x104c);
    if (audit) {
        audit[6]=io.bus.read(0x220);audit[7]=io.bus.read(0x14);audit[8]=io.bus.read(0x328);
        audit[9]=io.bus.read(0x1090);audit[10]=io.bus.read(0x230);
    }
    s[20]=route.release() && on && !(s[19]&~6u);
    if (audit) audit[11]=io.bus.read(0x200);
}
}
