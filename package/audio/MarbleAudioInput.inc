// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by MarbleAudio.cpp. All graph transitions run on the existing
// audio worker. No audio from the modem graph is mapped into this stream.
namespace input {
constexpr unsigned offset=65536+kRingFrames*8;
static_assert(!(offset&4095) && offset+marble_input::kMap<=vgOffset, "overlapping input DMA");
constexpr uint64_t base=(1ull<<32)|(kAudioIova+offset);
static marble_input::Ring ring;
static marble_input::MemoFilter memoFilter;
static void *client;
static unsigned generation,lastRead;
static bool requested,revoked,occupied,blocked,busy,buffered;
static auto *const diag=native_xigua_input;

static void cancelLocked(unsigned reason) {
    if (requested) {diag[15]=reason;diag[37]=diag[37]+1;}
    requested=false;buffered=false;ring.reset();memoFilter.reset();
    IOLockWakeup(lock,&count,false);
}
extern "C" void marble_input_close(void *id) {
    IOLockLock(lock);
    if (client==id) {
        client=nullptr;cancelLocked(1);diag[3]=diag[3]+1;
    }
    IOLockUnlock(lock);
}
extern "C" int marble_input_read(void *id,int16_t *pcm,unsigned frames,unsigned *got) {
    if (!id || !pcm || !got || !frames || frames>MARBLE_INPUT_MAX_FRAMES) return EINVAL;
    IOLockLock(lock);
    const unsigned now=vgMs();
    int error=(client && client!=id) || occupied || vgDemand?EBUSY:blocked || !up || stopping?ENXIO:0;
    if (!error && !client) {
        client=id;revoked=false;requested=false;buffered=false;ring.reset();memoFilter.reset();
        diag[1]=diag[1]+1;
    }
    if (revoked) error=EBUSY;
    unsigned n=0;
    if (!error) {
        diag[4]=diag[4]+1;diag[5]=diag[5]+frames;
        if (requested && now-lastRead>=MARBLE_INPUT_LEASE_MS) {
            cancelLocked(2);diag[13]=diag[13]+1;
        }
        lastRead=now;
        if (!requested) {
            if (!++generation) ++generation;
            requested=true;diag[10]=generation;
            IOLockWakeup(lock,&count,false);
        }
        // Allow two complete periods of jitter before starting delivery.
        if (ring.count>=2*marble_input::kFrames) buffered=true;
        if (buffered) n=ring.take(pcm,frames);
        if (n<frames) {diag[7]=diag[7]+1;buffered=false;}
    }
    if (error) diag[2]=diag[2]+1;
    diag[6]=diag[6]+n;
    *got=n;
    IOLockUnlock(lock);
    return error;
}
static void publish() {
    unsigned stage=0;
    if (!PE_parse_boot_argn("marble-ipa-stage",&stage,sizeof stage) || stage<64 ||
        stage>kLastIpaStage || !native_xigua_duplex[0] || !up || stopping ||
        (stage>=86 && !native_xigua_memo_probe[20])) return;
    const bool ready=marble_input_publish();
    native_xigua_input_mics[0]=ready;
    diag[0]=ready;
}
static bool liveLocked(unsigned epoch) {
    if (!requested || generation!=epoch || !client || revoked || occupied || vgDemand ||
        blocked || !up || stopping) return false;
    if (vgMs()-lastRead<MARBLE_INPUT_LEASE_MS) return true;
    cancelLocked(2);diag[13]=diag[13]+1;return false;
}
static bool pending() {
    return requested && !busy && graphsReady && memoryHandle && liveLocked(generation);
}
struct Context : MicControl {
    unsigned epoch;
    bool current() const {
        IOLockLock(lock);
        const bool ok=liveLocked(epoch);
        IOLockUnlock(lock);
        return ok;
    }
};
static void clearDma() {
    auto *dst=reinterpret_cast<volatile uint64_t *>(marble_audio_dma_virtual+offset);
    for (unsigned i=0;i<marble_input::kMap/8;++i) dst[i]=0;
    __asm__ volatile("dsb sy" ::: "memory");
}
// Unlike a voice graph the capture endpoint contains only Codec DMA TX3.
// The DSP and imic both use xigua's mono 48 kHz S16 format. The
// secondary microphone and the separate call graph stay closed.
static bool deliver(Context &ctx,marble_input::Queue &q) {
    auto &s=q.slots[q.first];
    const auto *pcm=reinterpret_cast<volatile const int16_t *>(
        marble_audio_dma_virtual+offset+q.first*marble_input::kBytes+s.offset);
    __asm__ volatile("dmb oshld" ::: "memory");
    IOLockLock(lock);
    if (!liveLocked(ctx.epoch)) {IOLockUnlock(lock);return false;}
    unsigned nz=0,peak=0,clips=0,lost=0;
    const unsigned frames=s.bytes/marble_input::kStride;
    for (unsigned i=0;i<frames;++i) {
        const int sample=pcm[i];
        const unsigned a=unsigned(sample<0?-sample:sample);
        nz+=a!=0;clips+=a>=32767;
        if (a>peak) peak=a;
        lost+=ring.push(memoFilter.next(int16_t(sample)));
    }
    diag[24]=diag[24]+nz;diag[28]=diag[28]+clips;
    if (peak>diag[26]) diag[26]=peak;
    if (!diag[23]) diag[30]=vgMs()-ctx.began;
    diag[23]=diag[23]+frames;diag[8]=diag[8]+lost;
    IOLockUnlock(lock);
    return true;
}
// A capture cannot reuse ordinary DMA or the voice calibration region.
// Dispatch only replies belonging to the current queue and drain on mute.
static bool capture(Context &ctx,uint32_t handle) {
    marble_input::Queue q{base,handle,marble_voice::kPort};
    uint8_t packet[96]={};
    unsigned progress=vgMs(),overflow=marble_audio_stats[22];
    bool running=true,ok=true,firstPeriod=true;
    auto *probe=native_xigua_input_marker;
    auto *slot0=reinterpret_cast<volatile uint64_t *>(marble_audio_dma_virtual+offset);
    for (unsigned i=0;i<4;++i) probe[i]=0;
    probe[0]=marble_input::prime(slot0);
    __asm__ volatile("dsb oshst" ::: "memory");
    if (!probe[0]) {diag[17]=EIO;return false;}
    auto halt=[&]() {
        if (!running) return;
        ctx.mute();diag[38]=0;
        running=false;progress=vgMs();
    };
    diag[16]=14;diag[38]=1;
    while (running || q.count) {
        if (running && (!ctx.current() || !ctx.attached())) {
            if (ctx.current()) {diag[17]=EIO;ok=false;}
            halt();
        }
        while (running && q.count<marble_input::kSlots) {
            unsigned slot=q.next();
            if (!++token) ++token;
            const unsigned n=ar_read(packet,sizeof packet,q.port,token,q.address(slot),handle,marble_input::kBytes);
            if (!n || !q.issue(token) || marble_adsp_send(channel,packet,n)) {
                diag[17]=EIO;halt();return false;
            }
            diag[19]=diag[19]+1;
        }
        if (!q.count) break;
        if (!up || stopping || overflow!=marble_audio_stats[22] ||
            vgMs()-progress>(running?300u:160u)) {
            diag[17]=(!up || stopping)?ENXIO:ETIMEDOUT;
            halt();return false;
        }
        uint64_t until;
        clock_interval_to_deadline(15,kMillisecondScale,&until);
        IOLockLock(lock);
        if (!count && up && !stopping) IOLockSleepDeadline(lock,&count,until,THREAD_UNINT);
        if (!count) {IOLockUnlock(lock);continue;}
        Message msg=inbox[head];head=(head+1)%16;--count;
        IOLockUnlock(lock);
        uint32_t status=0;
        if (running && !ctx.current()) halt();
        const int matched=q.complete(msg.data,msg.size,status,!running);
        if (!matched) {diag[21]=diag[21]+1;continue;}
        if (matched<0) {
            diag[22]=diag[22]+1;diag[18]=status;diag[17]=EPROTO;
            halt();return false;
        }
        diag[20]=diag[20]+1;
        while (q.ready()) {
            if (running && firstPeriod) {
                const auto &slot=q.slots[q.first];
                __asm__ volatile("dmb oshld" ::: "memory");
                if (q.first || !marble_input::written(slot0,slot.offset,slot.bytes,probe)) {
                    diag[17]=EIO;ok=false;halt();
                }
                __asm__ volatile("dsb oshst" ::: "memory");
                firstPeriod=false;
            } else if (running && !deliver(ctx,q)) halt();
            if (running && (diag[20]==8 || diag[20]==40 || diag[20]==96) && ctx.current())
                ctx.sampleLanes();
            q.retire();
            if (running) progress=vgMs();
        }
    }
    halt();diag[32]=!q.count;
    return ok;
}
static bool graphs(Context &ctx) {
    using namespace marble_voice;
    uint8_t packet[GPR_MAX_PACKET]={};
    uint32_t handle=0;
    unsigned opened=0,prepared=0;
    bool uncertain=false,clean=true;
    const ArFormat format={MARBLE_INPUT_RATE,16,kMemoPath.count};
    const unsigned sg[]={AR_SG_MIC,AR_SG_CAPTURE};
    auto exchange=[&](unsigned step,unsigned n,unsigned op) {
        if (uncertain) return false;
        uint32_t result=0;
        if (!diag[17]) diag[16]=step;
        const int rc=vgExchange(packet,n,op,0,result);
        if (rc==kUncertain) uncertain=true;
        if (rc) {
            if (!diag[17]) {diag[17]=uncertain?ETIMEDOUT:EIO;diag[18]=uint32_t(rc);}
            return false;
        }
        if (op==AR_OP_MEM_MAP) handle=result;
        return true;
    };
    auto control=[&](unsigned step,unsigned op,unsigned index) {
        return exchange(step,ar_graph_command(packet,sizeof packet,kPort,++token,op,sg[index]),op);
    };
    clearDma();
    auto run=[&]() {
        if (!ctx.current() || !exchange(4,ar_map(packet,sizeof packet,kPort,++token,base,marble_input::kMap),AR_OP_MEM_MAP)) return;
        if (!ctx.current() || !exchange(5,ar_open_mic_device(packet,sizeof packet,kPort,++token),AR_OP_GRAPH_OPEN)) return;
        opened=1;
        if (!ctx.current() || !exchange(6,ar_config_mic_device(packet,sizeof packet,kPort,++token,&format,kMemoPath.mask),AR_OP_SET_CFG)) return;
        if (!ctx.current() || !exchange(7,ar_open_capture_stream(packet,sizeof packet,kPort,++token),AR_OP_GRAPH_OPEN)) return;
        opened=2;
        if (!ctx.current() || !exchange(8,ar_config_capture_stream(packet,sizeof packet,kPort,++token,&format),AR_OP_SET_CFG)) return;
        for (unsigned i=0;i<2;++i) {
            if (!ctx.current() || !control(9+i,AR_OP_GRAPH_PREPARE,i)) return;
            ++prepared;
        }
        for (unsigned i=0;i<2;++i)
            if (!ctx.current() || !control(11+i,AR_OP_GRAPH_START,i)) return;
        diag[16]=13;
        while (ctx.current() && vgMs()-ctx.biased<300) IOSleep(5);
        if (!ctx.current()) return;
        if (!ctx.unmute([&](){return ctx.current();})) {diag[17]=EIO;return;}
        capture(ctx,handle);
    };
    run();
    if (!ctx.mute()) {diag[17]=EIO;clean=false;}
    // STOP may return the remaining reads. Only confirmed CLOSE and
    // UNMAP transfer the DMA area back to the AP. Never reuse on timeout.
    while (prepared && !uncertain) if (!control(15,AR_OP_GRAPH_STOP,--prepared)) clean=false;
    while (opened && !uncertain) {
        if (!control(16,AR_OP_GRAPH_CLOSE,opened-1)) {clean=false;break;}
        --opened;
    }
    diag[33]=!opened && !uncertain;
    if (diag[33] && handle && exchange(17,ar_unmap(packet,sizeof packet,kPort,++token,handle),AR_OP_MEM_UNMAP)) handle=0;
    diag[34]=!handle && !uncertain;
    if (diag[34]) {clearDma();diag[36]=1;}
    return clean && !uncertain && !opened && !handle;
}
static void session(unsigned epoch) {
    auto *m=native_xigua_input_mics;
    Context ctx={{m,vgMs()},epoch};
    diag[9]=diag[9]+1;
    for (unsigned i=15;i<=36;++i) diag[i]=0;
    diag[16]=1;
    if (!ctx.current()) return;
    if (!vgDrainOrdinary()) {diag[17]=EBUSY;return;}
    if (!ctx.current()) return;
    diag[16]=2;
    if (!vgCloseOrdinary()) {diag[17]=EIO;return;}
    diag[16]=3;
    const bool safe=vgWithMics(ctx,native_xigua_input_ports,native_xigua_input_front,
                               [&]() {return graphs(ctx);},marble_voice::kMemoPath);
    if (m[3] && m[3]!=ECANCELED && !diag[17]) diag[17]=m[3];
    const bool restored=(!m[9] || (m[27] && (!m[10] || (m[26] && m[25]==2)))) &&
                        (!m[15] || (m[23] && m[24])) && (!m[18] || m[19]);
    if (safe && restored && up && !stopping) {
        openGraphs();diag[35]=graphsReady && memoryHandle;
    }
    if (!diag[35] && !diag[17]) diag[17]=EIO;
    diag[31]=vgMs()-ctx.began;
    if (!diag[17]) diag[16]=18;
}
// Called with the worker lock held. A subsequent demand has its own epoch
// even if audiomxd reopened the service while the previous graph was closing.
static void serve() {
    const unsigned epoch=generation;
    busy=true;handsetBusy=true;diag[11]=1;
    IOLockUnlock(lock);
    session(epoch);
    IOLockLock(lock);
    if (diag[17]) diag[39]=diag[39]+1;
    if (!graphsReady || !memoryHandle) {blocked=true;diag[14]=1;}
    if (generation==epoch && requested) {
        revoked=true;cancelLocked(4);
    }
    ringRead=ringWritten=0;
    busy=false;handsetBusy=false;diag[11]=0;
}
} // namespace input
