// SPDX-License-Identifier: BSD-2-Clause-Patent
// The same worker owns regular PCM and handset playback. This follows
// XiguaVoiceDemand.inc and XiguaVoiceGraphProbe.inc with marble's TDM,
// Forte blobs and dev0 receiver profile. No call audio is copied to the AP.
extern "C" bool marble_voice_native_active(uint64_t) __attribute__((weak_import));
extern "C" bool marble_voice_early_active(uint64_t) __attribute__((weak_import));
static uint64_t vgDemand;
static uint32_t vgEarlyLast[2];
static bool vgEarly(XiguaVoiceCall c) {
    return c.state==5 && c.direction==1 && c.sub<2 && marble_voice_early_active &&
        marble_voice_early_active(xigua_voice_pack(c));
}
static uint32_t vgLast[2];
static unsigned vgClockMode=1;
static void vgEnableMedia() {
    unsigned stage=0;
    if (PE_parse_boot_argn("marble-ipa-stage",&stage,sizeof stage) &&
        stage>=55 && stage<=kLastIpaStage && native_xigua_prepare[7] &&
        (stage<56 || (native_xigua_tdm[2] && !native_xigua_tdm[3])) &&
        (stage<57 || (native_xigua_slots[1]&3)==3) &&
        native_xigua_receiver[7] && native_xigua_voice_power[7] && native_xigua_forte[14]) {
        if (stage>=61 && marble_voice_native_active && native_xigua_ports[23] &&
            native_xigua_front[0]==3 && native_xigua_front[9] && native_xigua_lpass[22] &&
            native_xigua_gain[28] && native_xigua_swr_repeat[21]) native_xigua_duplex[0]=1;
        __atomic_store_n(native_xigua_handset,1,__ATOMIC_RELEASE);
    }
}
static bool vgPending() {
    const auto call=xigua_voice_unpack(__atomic_load_n(&vgDemand,__ATOMIC_ACQUIRE));
    if (call.state==5 && call.sub<2 && call.epoch==vgEarlyLast[call.sub]) return false;
    if (call.state==5 && !vgEarly(call)) return false;
    if (vgEarly(call)) return call.epoch &&
        graphsReady && up && !stopping && memoryHandle;
    return call.epoch && call.sub<2 && call.epoch!=vgLast[call.sub] && xigua_voice_media_needed(call) &&
           (!call.sub || (call.state==3 && marble_voice_native_active && marble_voice_native_active(xigua_voice_pack(call)))) &&
           graphsReady && up && !stopping && memoryHandle;
}
static uint32_t vgMs() {
    uint64_t ns=0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return uint32_t(ns/1000000u);
}
// The physical capture route has two mutually exclusive owners. Each one
// must check its own live demand before unmuting either decimator.
struct MicControl {
    volatile uint32_t *stats;
    uint32_t began;
    Window *tx=nullptr,*swr=nullptr;
    unsigned validSlot=0,biased=0;
    Window *lpi=nullptr;
    marble_voice::SwrChanges<Window> *edits=nullptr;
    const unsigned *corners=nullptr;
    volatile uint32_t *link=nullptr;
    const marble_voice::MicPath *path=&marble_voice::kCallPath;
    void sampleLanes() {
        if (!lpi || !link || !attached()) return;
        marble_voice::micLanes(*lpi,link);
        unsigned at=9;
        for (const auto &p:*path) {
            const unsigned reg=0x400+0x80*p.dec;
            link[at++]=tx->read(reg);link[at++]=tx->read(reg+4);
            link[at++]=tx->read(reg+12);link[at++]=tx->read(reg+24);
            link[at++]=tx->read(0x100+8*p.dec);link[at++]=tx->read(0x104+8*p.dec);
        }
    }
    bool attached() const {
        return tx && swr && validSlot && validSlot<=5 && !(swr->read(0x200)&~6u) &&
               (swr->read(0x14)&1) && (swr->read(0x104c)&1) &&
               swr->read(0x1090)==(1u<<(2*validSlot));
    }
    bool mute() {
        if (!tx) return true;
        bool ok=true;
        for (auto &port:*path) {
            const unsigned reg=0x400+0x80*port.dec,old=tx->read(reg);
            if (old>255) {ok=false;continue;}
            if (!(old&16)) tx->write(reg,old|16);
            if ((tx->read(reg)&0x3f)!=0x34) ok=false;
        }
        stats[19]=ok;
        if (!ok) stats[3]=EIO;
        return ok;
    }
    template<class Current> bool unmute(Current current) {
        if (!tx || !current() || !attached() || vgMs()-biased<300 || !edits || !corners || !link) return false;
        if (!marble_voice::micHpf(*tx,*edits,corners,true,vgMicDelay,*path)) return false;
        link[21]=corners[0];link[22]=corners[1];link[23]=1;
        for (auto &port:*path) {
            const unsigned reg=0x400+0x80*port.dec,old=tx->read(reg);
            if (old>255 || (old&0x3f)!=0x34 || !current() || !attached()) {mute();return false;}
            tx->write(reg,old&~16u);
            if ((tx->read(reg)&0x3f)!=0x24) {mute();return false;}
        }
        if (!current() || !attached()) {mute();return false;}
        stats[18]=1;stats[2]=9;
        sampleLanes();
        stats[22]=vgMs()-biased;
        return true;
    }
};
struct HandsetContext : MicControl {
    XiguaVoiceCall selected;
    bool early=false;
    bool retryLocal=false,canRetry=false;
    bool system() const {
        return selected.state==3 && selected.sub<2 && marble_voice_native_active &&
               marble_voice_native_active(xigua_voice_pack(selected));
    }
    bool duplex() const {
#if defined(MARBLE_VOICE_DIAGNOSTICS) && MARBLE_VOICE_DIAGNOSTICS
        if (early) return false;
        if (system()) return true;
        return selected.direction==2 && selected.state==3 && !selected.sub &&
               marble_voice_pickup_active && marble_voice_pickup_active(selected.epoch);
#else
        return !early && system();
#endif
    }
    bool current() const {
        const auto c=xigua_voice_unpack(__atomic_load_n(&vgDemand,__ATOMIC_ACQUIRE));
        // Release the muted setup graph before granting the physical microphone.
        if (early) return !tx && up && !stopping && xigua_voice_pack(c)==xigua_voice_pack(selected) && vgEarly(c);
        if (!up || stopping || !c.epoch || c.epoch!=selected.epoch || c.id!=selected.id ||
            c.direction!=selected.direction || c.sub!=selected.sub || (c.sub && !system()) || !xigua_voice_media_needed(c) ||
            (c.direction==2 && (c.state!=3 || !duplex())) ||
            (tx && !duplex())) return false;
        if (c.state==3) native_xigua_handset[20]=1;
        return true;
    }
    bool talk() {
        return duplex() && unmute([&](){return duplex() && current();});
    }
};
#include "MarbleVoiceDuplex.inc"
static bool vgDrainOrdinary(unsigned leave=0) {
    if (!inFlight) return true;
    uint64_t deadline;
    clock_interval_to_deadline(300,kMillisecondScale,&deadline);
    IOLockLock(lock);
    bool ok=true;
    while (inFlight>leave && !stopping && up && mach_absolute_time()<deadline) {
        if (!count) {
            if (IOLockSleepDeadline(lock,&count,deadline,THREAD_UNINT)==THREAD_TIMED_OUT) break;
            continue;
        }
        Message message=inbox[head];head=(head+1)%16;--count;
        ArAnswer a={};
        if (ar_parse(message.data,message.size,&a)==ArBad || a.opcode!=AR_OP_WRITE_DONE ||
            a.token>=kSlots || !slotInFlight[a.token]) continue;
        slotInFlight[a.token]=false;--inFlight;
        ++marble_audio_stats[51];
        if (a.status) ok=false;
    }
    IOLockUnlock(lock);
    return ok && inFlight<=leave && !stopping && up;
}
static bool vgTdm(bool active) {
    uint8_t packet[96];
    const auto n=ar_prm_clock_attr(packet,sizeof packet,0x3001,++token,0x204,active?96000u*4*32:0,
                                   vgClockMode==4?4:1);
    return command(packet,n,active?AR_OP_PRM_REQUEST:AR_OP_PRM_RELEASE);
}
static bool vgCloseOrdinary() {
    if (inFlight || !graphsReady || !memoryHandle || !up || stopping) return false;
    graphsReady=false;
    if (playing) {
        muteAmps();
        playing=false;
        if (!graphControl(AR_OP_GRAPH_STOP) || !vgTdm(false)) return false;
        ++marble_audio_stats[49];
    }
    uint8_t packet[128];
    const unsigned graphs[]={AR_SG_PLAY,AR_SG_SPEAKER};
    for (const unsigned g:graphs) {
        const auto n=ar_graph_command(packet,sizeof packet,0x3001,++token,AR_OP_GRAPH_CLOSE,g);
        if (!command(packet,n,AR_OP_GRAPH_CLOSE)) return false;
    }
    const auto n=ar_unmap(packet,sizeof packet,0x3001,++token,memoryHandle);
    if (!command(packet,n,AR_OP_MEM_UNMAP)) return false;
    memoryHandle=0;
    return true;
}
static bool vgOtherQuiet() {
    uint16_t gain=0,power=0;
    return !readAmp(0x35,5,gain) && !readAmp(0x35,4,power) && gain!=0xffff && power!=0xffff &&
           (gain&marble_voice::kMute) && (power&3)==3;
}
static void vgTdmPins() {
    const unsigned pins[]={121,122,123};
    for (auto g:pins) pin(g,(1u<<2)|(3u<<6),-1);
    pin(124,(1u<<2)|(3u<<6)|1u,-1);
}
static void vgCheckTdm() {
    using namespace marble_voice;
    unsigned stage=0;
    if (!PE_parse_boot_argn("marble-ipa-stage",&stage,sizeof stage) || stage<56 || stage>kLastIpaStage ||
        !native_xigua_prepare[7] || !native_xigua_receiver[7] || !native_xigua_forte[14] ||
        memoryHandle || playing || inFlight || graphsReady || !up || stopping) return;
    auto *v=native_xigua_tdm;
    auto quiet=[]() {
        uint16_t power=0,gain=0;
        return !readAmp(0x34,4,power) && !readAmp(0x34,5,gain) && (power&3)==3 &&
               power!=0xffff && gain!=0xffff && (gain&kMute) && vgOtherQuiet() &&
               !(tlmm.read(kReceiverPin*4096+4)&3);
    };
    v[0]=1;
    vgClockMode=0;
    if (!quiet()) return;
    vgTdmPins();
    // Forte configures 0x428f with PARAM_ID_HW_INTF_CLK_CFG attribute 4.
    // Let the endpoint own BCLK. Only request an external vote if needed.
    const unsigned modes[]={0,4};
    for (unsigned i=0;i<2;++i) {
        auto *p=v+4+14*i;
        vgClockMode=modes[i];
        p[0]=1;
        if (vgClockMode && !(p[10]=vgTdm(true))) {v[3]=1;return;}
        int32_t graph[16]={};uint32_t audit[8]={};
        auto *region=reinterpret_cast<volatile uint64_t *>(marble_audio_dma_virtual+vgOffset);
        p[7]=vgForte(vgDual,region,graph,audit,nullptr,nullptr,p);
        p[8]=graph[4];p[9]=graph[5];p[12]=quiet();
        if (!p[7] || !p[12]) {v[3]=1;return;}
        if (vgClockMode && !(p[11]=vgTdm(false))) {v[3]=1;return;}
        p[13]=graph[3] && p[1]==7 && p[5]>0 && p[6]>0;
        if (p[13]) {v[1]=int(vgClockMode);v[2]=1;break;}
    }
    v[0]=2;
}
static bool vgSelectReceiver() {
    using namespace marble_voice;
    if ((tlmm.read(kReceiverPin*4096)&0x3ff)!=0x201 || (tlmm.read(kReceiverPin*4096+4)&3)) return false;
    vgTdmPins();
    if (!configureAmps() && (!reinitI2cAndAmps() || !configureAmps())) return false;
    uint16_t gain=0,power=0;
    if (!vgOtherQuiet() || readAmp(0x34,4,power) || (power&3)!=3 || power==0xffff ||
        writeAmp(0x34,5,kReceiverGain|kMute) || readAmp(0x34,5,gain) || gain!=(kReceiverGain|kMute)) return false;
    pin(kReceiverPin,0x201,1);IOSleep(1);
    return (tlmm.read(kReceiverPin*4096+4)&3)==3 && vgOtherQuiet();
}
static void vgVoiceMute(void *ctx) {
    if (ctx) static_cast<HandsetContext *>(ctx)->mute();
    muteAmps();
    uint16_t gain=0,power=0;
    native_xigua_handset[27]=!readAmp(0x34,4,power) && (power&3)==3 && power!=0xffff &&
        !readAmp(0x34,5,gain) && gain!=0xffff && (gain&marble_voice::kMute) && vgOtherQuiet();
}
// Use the ordinary 96 kHz stream exclusively, with the handset profile.
// Never send app samples to the handset or program a transmit endpoint.
extern "C" bool marble_voice_local_active(uint64_t) __attribute__((weak_import));
extern "C" { volatile uint32_t marble_ringback_stats[8]; }
static bool vgRingback(HandsetContext &owner) {
    using namespace marble_voice;
    auto *v=marble_ringback_stats;
    auto requested=[&](){return owner.current() && marble_voice_local_active &&
        marble_voice_local_active(xigua_voice_pack(owner.selected));};
    if (!requested()) return true;
    owner.canRetry=false;
    ++v[0];
    if (playing) {
        muteAmps();
        playing=false;
        if (!graphControl(AR_OP_GRAPH_STOP) || !vgTdm(false)) {++v[6];return false;}
        ++marble_audio_stats[49];
    }
    bool selected=vgSelectReceiver();
    bool clock=selected && vgTdm(true);
    bool prepared=clock && graphControl(AR_OP_GRAPH_PREPARE);
    bool started=prepared && graphControl(AR_OP_GRAPH_START);
    bool safe=selected && clock && prepared && started;
    uint8_t packet[128];
    Ringback tone={};
    auto submit=[&](bool quiet) {
        const unsigned slot=nextSlot++%kSlots;
        if (slotInFlight[slot] || !requested()) return false;
        auto *dst=reinterpret_cast<int32_t *>(marble_audio_dma_virtual+slot*kPeriodBytes);
        for (unsigned j=0;j<kPeriodFrames;++j) {
            const int32_t sample=quiet?0:tone.sample();
            dst[2*j]=dst[2*j+1]=sample;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        const auto n=ar_write(packet,sizeof packet,0x3001,slot,
            uint64_t(kAudioIova+slot*kPeriodBytes)|(1ULL<<32),memoryHandle,kPeriodBytes);
        if (!n || marble_adsp_send(channel,packet,n)) return false;
        slotInFlight[slot]=true;++inFlight;++marble_audio_stats[50];
        if (!quiet) ++v[2];
        return true;
    };
    uint16_t gain=0;
    bool audible=started && submit(true) && submit(true) && submit(true) && startAmps(1,true) &&
        vgOtherQuiet() && !readAmp(0x34,5,gain) && gain==(kReceiverGain|kMute) &&
        requested() && updateAmp(0,5,kMute,0) && !readAmp(0x34,5,gain) && gain==kReceiverGain;
    if (audible) ++v[1];
    while (audible && requested()) {
        if (!vgDrainOrdinary(2)) {++v[3];break;}
        if (!requested()) break;
        if (!(v[2]%10)) {
            uint16_t status=0;
            if (readAmp(0x34,1,status) || (status&0x480a) || (status&0x11)!=0x11 ||
                !vgOtherQuiet()) {++v[4];break;}
        }
        if (!submit(false)) break;
    }
    vgVoiceMute(nullptr);
    if (!vgDrainOrdinary()) safe=false;
    if (started && !graphControl(AR_OP_GRAPH_STOP)) safe=false;
    if (clock && !vgTdm(false)) safe=false;
    pin(kReceiverPin,0x201,0);IOSleep(1);
    if (!native_xigua_handset[27] || (tlmm.read(kReceiverPin*4096+4)&3) ||
        writeAmp(0x34,5,kMusicGain|kMute) || readAmp(0x34,5,gain) ||
        gain!=(kMusicGain|kMute) || !vgOtherQuiet()) safe=false;
    if (!safe) {++v[6];graphsReady=false;return false;}
    ++v[5];
    return true;
}
static bool vgReceiverLoop(void *ctx,bool txStarted) {
    using namespace marble_voice;
    auto &owner=*static_cast<HandsetContext *>(ctx);
    auto *s=native_xigua_handset;
    s[2]=5;s[35]=txStarted;
    auto *d=native_xigua_duplex;
    if (owner.tx) {d[30]=txStarted;d[2]=8;}
    if (!owner.current() || !startAmps(1,true)) return false;
    s[17]=1;
    if (!(s[18]=vgOtherQuiet()) || !owner.current()) return false;
    uint16_t gain=0;
    if (readAmp(0x34,5,gain) || gain!=(kReceiverGain|kMute) || !owner.current() ||
        !updateAmp(0,5,kMute,0) || readAmp(0x34,5,gain) || gain!=kReceiverGain) return false;
    s[19]=1;s[2]=6;
    while (owner.current()) {
        // Local alerting can arrive after the graph starts. Retire the
        // silent graph first. Never cut off an audible network announcement.
        if (owner.canRetry && owner.early && !s[23] && !s[25] && marble_voice_local_active &&
            marble_voice_local_active(xigua_voice_pack(owner.selected)) &&
            vgMs()-owner.began<5000) {owner.retryLocal=true;break;}
        // Per-boot diagnostic call. A lost modem indication must not leave
        // the amplifier running indefinitely. Keep only aggregate counters.
        if (!owner.early && !owner.system() && vgMs()-owner.began>30000) {s[3]=ETIMEDOUT;return false;}
        if (owner.tx) {
            d[20]=owner.swr->read(0x200);d[21]=d[21]+1;
            if (!owner.attached()) {d[3]=EIO;return false;}
            if (txStarted && !d[18] && vgMs()-owner.biased>=300 && !owner.talk()) {
                d[3]=EIO;return false;
            }
        }
        uint16_t status=0;
        if (readAmp(0x34,1,status) || (status&0x480a) || (status&0x11)!=0x11 || !vgOtherQuiet()) {
            s[26]=status?int(status):-1;
            return false;
        }
        if (s[20] || owner.early) {
            uint16_t cur=0,vol=0;
            if (readAmp(0x34,0x57,cur) || readAmp(0x34,0x58,vol)) return false;
            const int i=int16_t(cur),v=int16_t(vol);
            const int ic=i<0?-i:i,vc=v<0?-v:v;
            if (ic>s[24]) s[24]=ic;
            if (vc>s[25]) s[25]=vc;
            unsigned last=tlmm.read(124*4096+4)&1,edges=0;
            for (unsigned j=0;j<128;++j) {
                const unsigned level=tlmm.read(124*4096+4)&1;
                edges+=level!=last;last=level;
            }
            s[21]=s[21]+1;s[22]=s[22]+int(edges);
            if (edges) s[23]=s[23]+1;
        }
        uint64_t time;
        clock_interval_to_deadline(40,kMillisecondScale,&time);
        IOLockLock(lock);
        if (owner.current() && !count) IOLockSleepDeadline(lock,&count,time,THREAD_UNINT);
        // No solicited GPR commands or ordinary DMA are in flight here.
        while (count) {head=(head+1)%16;--count;s[34]=s[34]+1;}
        IOLockUnlock(lock);
    }
    if (owner.tx) d[31]=1;
    s[32]=1;
    return true;
}
static void vgHandset(XiguaVoiceCall call,bool early,bool retry=false) {
    using namespace marble_voice;
    HandsetContext owner={{native_xigua_duplex,vgMs()},call,early};
    auto *s=native_xigua_handset;
    for (unsigned i=2;i<36;++i) s[i]=0;
    for (unsigned i=0;i<16;++i) native_xigua_session[i]=0;
    s[1]=s[1]+1;s[2]=1;s[4]=playing;s[5]=int(inFlight);
    if (!owner.current() || !vgDrainOrdinary()) {s[3]=EBUSY;return;}
    s[6]=1;s[2]=2;
    if (!owner.current()) {s[3]=ECANCELED;return;}
    if (early) {
        owner.canRetry=!retry;
        // The first alert indication can be superseded during setup.
        if (!retry) IOSleep(450);
        if (!owner.current()) return;
        if (!vgRingback(owner)) {s[3]=EIO;return;}
        if (!owner.current()) {s[30]=graphsReady && memoryHandle;return;}
        ++marble_ringback_stats[7];
    }
    if (!vgCloseOrdinary()) {s[3]=EIO;return;}
    s[7]=1;s[2]=3;
    bool safe=true;
    if (native_xigua_tdm[0] && !native_xigua_tdm[2]) s[3]=ENODEV;
    else if (!(s[16]=vgSelectReceiver())) s[3]=EIO;
    else if (!owner.current()) s[3]=ECANCELED;
    else if (vgClockMode && !vgTdm(true)) {s[3]=ETIMEDOUT;safe=false;}
    else {
        s[8]=1;s[2]=4;
        uint32_t audit[8]={};
        Media media={&owner,[](void *p){return static_cast<HandsetContext *>(p)->current();},
                     vgReceiverLoop,vgVoiceMute,call.sub};
        auto *region=reinterpret_cast<volatile uint64_t *>(marble_audio_dma_virtual+vgOffset);
        if (owner.duplex() && native_xigua_duplex[0])
            safe=vgDuplex(owner,media,region,audit);
        else if (owner.current())
            safe=vgForte(vgDual,region,native_xigua_session,audit,nullptr,&media);
        s[33]=native_xigua_session[4];
        if (!native_xigua_session[3] && !s[3]) s[3]=EIO;
    }
    s[2]=7;
    if (!s[27]) vgVoiceMute(nullptr);
    if (s[8] && safe) {s[28]=!vgClockMode || vgTdm(false);safe=s[28];}
    pin(kReceiverPin,0x201,0);IOSleep(1);
    uint16_t gain=0;
    s[29]=s[27] && !(tlmm.read(kReceiverPin*4096+4)&3) && !writeAmp(0x34,5,kMusicGain|kMute) &&
          !readAmp(0x34,5,gain) && gain==(kMusicGain|kMute) && vgOtherQuiet();
    if (safe && s[29] && up && !stopping) {openGraphs();s[30]=graphsReady && memoryHandle;}
    if (!s[30] && !s[3]) s[3]=EIO;
    s[31]=int(vgMs()-owner.began);s[2]=8;
    if (owner.retryLocal && !retry && !s[3] && s[30] && owner.current()) {
        // Run at most once more, after every DSP resource was restored.
        vgHandset(call,true,true);
    }
}
