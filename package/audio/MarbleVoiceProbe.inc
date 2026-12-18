// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in MarbleAudio's one serialized GPR worker. The last 96 KiB
// never aliases the ordinary playback slots or the system speaker ring.
#include "MarbleVoiceInputs.inc"
static constexpr unsigned vgOffset=kAudioDmaBytes-marble_voice::kDualBytes;
static_assert(vgOffset>=65536+kRingFrames*8, "voice DMA overlaps ordinary audio");
static constexpr uint64_t vgBase=(1ull<<32)|(kAudioIova+vgOffset);
static void vgRpcState(void *, int ready) {
    xigua_fastrpc_channel_state(native_xigua_fastrpc,ready!=0);
}
static void vgRpcReceive(void *,const uint8_t *data,uint32_t bytes) {
    xigua_fastrpc_channel_receive(native_xigua_fastrpc,data,bytes);
    if (__atomic_load_n(&vgRpcPending,__ATOMIC_ACQUIRE))
        xigua_fastrpc_push(vgRpcInbox,data,bytes);
}
static int vgExchange(const uint8_t *packet, unsigned bytes, unsigned op, unsigned mid, uint32_t &result,
                      XiguaAmdbLoad *load=nullptr) {
    using namespace marble_voice;
    auto *v=native_xigua_graph;
    if (!bytes || marble_adsp_send(channel,packet,bytes)) return kNotSent;
    v[2]=v[2]+1;
    uint64_t deadline;
    clock_interval_to_deadline(op==kGet?450:2000,kMillisecondScale,&deadline);
    IOLockLock(lock);
    while (!stopping && up && mach_absolute_time()<deadline) {
        if (count) {
            Message message=inbox[head]; head=(head+1)%16; --count;
            IOLockUnlock(lock);
            int rc=kUncertain;
            if (load) {
                GprPacket g={};
                if (gpr_decode(message.data,message.size,&g)==GprOk && g.size==message.size) {
                    const auto kind=xigua_amdb_load_reply(g,kPort,token,mid,*load);
                    if (kind==XiguaAmdbLoadMalformed) { v[4]=v[4]+1; return kUncertain; }
                    if (kind==XiguaAmdbLoadComplete && load->valid) {
                        v[3]=v[3]+1;
                        return load->error>0x7fffffff?0x7fffffff:int(load->error);
                    }
                }
                v[4]=v[4]+1;
                IOLockLock(lock);
                continue;
            }
            const bool power=op==AR_OP_PRM_REQUEST || op==AR_OP_PRM_RELEASE;
            if (power ? resourceReply(message.data,message.size,token,op,mid,rc,result)
                      : reply(message.data,message.size,token,op,mid,rc,result)) {
                v[3]=v[3]+1;
                return rc;
            }
            v[4]=v[4]+1;
            IOLockLock(lock);
        } else if (IOLockSleepDeadline(lock,&count,deadline,THREAD_UNINT)==THREAD_TIMED_OUT) break;
    }
    IOLockUnlock(lock);
    v[5]=v[5]+1;
    return kUncertain;
}
// The PRM client owns both hardware blocks and the TX clock throughout.
// Stage 46 observes only. The next stage enumerates the WCD938x on an
// idle bus and verifies the six SCP part-address bytes before teardown.
struct VgBanks {
    Window va,tx,lpi,slew,swr;
    bool open() {
        using namespace marble_voice;
        return va.open(kVaBase,4096) && tx.open(kTxBase,4096) &&
               lpi.open(kLpiBase,0xf000) && slew.open(kSlewBase,4096) &&
               swr.open(kSwrBase,0x2000);
    }
    ~VgBanks() {
        OSSafeReleaseNULL(swr.map); OSSafeReleaseNULL(slew.map); OSSafeReleaseNULL(lpi.map);
        OSSafeReleaseNULL(tx.map); OSSafeReleaseNULL(va.map);
    }
};
static void vgMicDelay(unsigned us) {
    if (us>=1000) IOSleep((us+999)/1000);
    else marbleMicrosecondDelay(us);
}
static void vgObserveLpass(unsigned level) {
    using namespace marble_voice;
    auto *r=native_xigua_lpass;
    if (r[0] || stopping || !up || !tlmm.va) return;
    r[0]=1;
    VgBanks b;
    if (!b.open()) return;
    r[0]=2;
    r[1]=tlmm.read(kWcdReset*4096)&0x3ff;
    r[2]=tlmm.read(kWcdReset*4096+4)&3;
    for (unsigned i=0;i<4;++i) r[3+i]=b.lpi.read(kSwrPins[i]*4096)&0x3ff;
    r[7]=b.slew.read(0)&255;
    r[0]=3;
    r[8]=b.tx.read(0);r[9]=b.tx.read(4);
    r[10]=b.va.read(0);r[11]=b.va.read(4);
    r[12]=b.va.read(8);r[13]=b.va.read(0x80);
    for (unsigned i=0;i<4;++i) r[14]=r[14]|((b.va.read(0xc0+4*i)&255)<<(8*i));
    r[0]=4;
    if (r[8]>255 || r[9]>255 || r[14]==UINT32_MAX || stopping || !up) return;
    VaGate gate={};
    if (gate.enter(b.va,native_xigua_mic_clocks[0])) {
        r[0]=5;
        marbleMicrosecondDelay(20);
        const unsigned version=b.swr.read(0);
        r[15]=version;
        if (swrVersion(version)) {
            r[16]=b.swr.read(4);
            r[17]=b.swr.read(0x100);
            r[18]=b.swr.read(0x1090);
            r[0]=6;
            if (level>=47 && !stopping && up) {
                // WCN holds S10B at 1.8 V across radio transitions. Never
                // lower a shared vote, even when enumeration fails.
                const auto delay=vgMicDelay;
                const bool clean=swrIdentify(b.swr,b.va,tlmm,b.lpi,b.slew,marble_wcn_power_owners()!=0,
                            delay,native_xigua_swr,level>=48?native_xigua_swr_idle:nullptr,level>=49,level>=50,
                            level>=52?native_xigua_gain:nullptr);
                if (clean && level>=49 && !stopping && up) {
                    auto *second=native_xigua_swr_repeat;
                    swrIdentify(b.swr,b.va,tlmm,b.lpi,b.slew,marble_wcn_power_owners()!=0,
                                delay,second,second+24,true,level>=50,level>=52?native_xigua_gain+16:nullptr,
                                [&](auto &io) {
                                    if (level<58 || stopping || !up || !native_xigua_gain[12]) return;
                                    // Exercise just the WCD TX initialization. Both
                                    // physical bias supplies and ADCs remain off.
                                    MicFront<decltype(io)> front{io,native_xigua_front};
                                    if (level<61 || front.bootstrap()) {
                                        if (level>=83) {
                                            // Use the same bank transition as live calls, with both
                                            // ADC modes and both bias generators still powered off.
                                            auto *p=native_xigua_ports;
                                            MicPorts<Window,decltype(io)> route{b.tx,io,p,native_xigua_wcd,native_xigua_master};
                                            MicFrame<decltype(io)> frame{io,native_xigua_mic_frames[0]};
                                            p[18]=route.clocks() && frame.idle() && front.set(0x3405,0xf0,0) &&
                                                  route.connect(true) && frame.start();
                                            if (p[18]) micLanes(b.lpi,native_xigua_mic_link[0]);
                                            const bool idleBank=frame.stop();
                                            p[19]=io.bus.read(0x200);
                                            p[20]=route.release() && idleBank && p[18] && !(p[19]&~6u);
                                            // Exercise the independent DEC0 mapping while WCD bias
                                            // and ADC modes are still off. No recording graph here.
                                            if (level>=86 && p[20] && !stopping && up) {
                                                auto *m=native_xigua_memo_probe;
                                                MicPorts<Window,decltype(io)> mono{b.tx,io,m,nullptr,nullptr,kMemoPath};
                                                MicFrame<decltype(io)> bank{io,native_xigua_memo_frame};
                                                m[18]=mono.clocks() && bank.idle() && mono.connect(true) && bank.start();
                                                const bool idle=bank.stop();
                                                m[19]=io.bus.read(0x200);
                                                m[20]=mono.release() && idle && m[18] && !(m[19]&~6u);
                                                if (!idle || !m[17]) p[20]=0;
                                            }
                                        } else micPortProbe(b.tx,io,native_xigua_ports,native_xigua_wcd,native_xigua_master);
                                    }
                                    if (level>=61) front.release();
                                });
                    if (level>=58) {
                        native_xigua_ports[21]=second[21];
                        native_xigua_ports[22]=second[39];
                        native_xigua_ports[23]=native_xigua_ports[20] && second[21] && second[39]==2;
                    }
                }
            }
        }
    }
    r[19]=gate.failed;
    r[20]=gate.leave(b.va);
    r[21]=gate.modified;
    r[22]=r[0]==6 && r[20] && !r[21];
}
// Test each board clock while
// the two LPASS votes are held, then release in reverse dependency order.
static void vgPowerProbe(unsigned level) {
    using namespace marble_voice;
    auto *s=native_xigua_voice_power;
    if (s[0] || !up || stopping || memoryHandle || playing || inFlight || graphsReady) return;
    s[0]=1;
    ResourceProbe probe={};
    auto send=[&](unsigned item,bool acquire)->int {
        uint8_t packet[96]={};
        const unsigned n=resourcePacket(packet,sizeof packet,++token,item,acquire);
        uint32_t detail=0;
        const int rc=vgExchange(packet,n,acquire?AR_OP_PRM_REQUEST:AR_OP_PRM_RELEASE,item,detail);
        s[16+item+(acquire?0:4)]=int(detail);
        if (level>=46 && !rc && acquire && item==TxClock && probe.held==3) vgObserveLpass(level);
        return rc;
    };
    s[7]=probe.run(send);
    s[1]=int(probe.tried);s[2]=int(probe.granted);s[3]=int(probe.releaseTried);
    s[4]=int(probe.released);s[5]=int(probe.held);s[6]=probe.uncertain;
    for (unsigned i=0;i<ResourceCount;++i) {
        s[8+i]=probe.request[i];s[12+i]=probe.release[i];
    }
    s[0]=2;
}
// Same control and reference lifecycle as XiguaVoiceAmdbLoad.inc. Only
// try modules declared by the original topology. Every returned reference,
// even on error, must be released.
static bool vgCheckModules(unsigned level) {
    using namespace marble_voice;
    auto *r=native_xigua_amdb;
    r[0]=1;
    auto &rpc=native_xigua_fastrpc;
    static const MarbleAdspClient client={vgRpcState,vgRpcReceive};
    if (!__atomic_exchange_n(&rpc.requested,1u,__ATOMIC_ACQ_REL)) {
        vgRpcChannel=marble_adsp_channel("fastrpcglink-apps-dsp",100,8,1,&client,nullptr);
        __atomic_store_n(&rpc.registered,vgRpcChannel?1u:0u,__ATOMIC_RELEASE);
    }
    for (unsigned i=0;i<100 && !stopping && !__atomic_load_n(&rpc.ready,__ATOMIC_ACQUIRE);++i) IOSleep(5);
    if (level>=42) vgRpcProbe(level);
    const uint32_t mids[]={0x07001015,0x07001031,0x10013d01,0x1000ff51};
    uint8_t packet[GPR_MAX_PACKET]={};
    for (unsigned i=0;i<4;++i) {
        auto *s=r+4+5*i;
        XiguaAmdbLoad load={};
        const uint32_t mid=mids[i];
        s[0]=1;
        unsigned n=xigua_amdb_load_packet(packet,sizeof packet,kPort,++token,mid);
        uint32_t value=0;
        const int rc=vgExchange(packet,n,0x01001020,mid,value,&load);
        s[1]=rc;
        if (rc<0 || !load.valid) { r[1]=rc==kUncertain; return false; }
        if (load.reference) {
            s[2]=1; r[2]=1;
            n=xigua_amdb_load_packet(packet,sizeof packet,kPort,++token,mid,load.reference);
            const int rel=vgExchange(packet,n,0x01001022,mid,value);
            s[3]=rel;
            if (rel) { r[1]=rel==kUncertain; return false; }
            r[2]=0; s[4]=1;
        }
    }
    r[0]=2;
    return true;
}
static void vgTxProbe(const marble_voice::Pack &pack, volatile uint64_t *region, bool parts) {
    using namespace marble_voice;
    auto *r=parts?native_xigua_procgraph:native_xigua_txgraph;
    const Blob tx=pack.blobs[1];
    const auto *graph=vgData+tx.offset;
    for (auto trial:txTrials) if (!txShape(graph,tx.bytes,trial)) { r[0]=-1; return; }
    uint8_t packet[GPR_MAX_PACKET]={};
    uint32_t handle=0;
    snapshotSmmu(); r[6]=int(marble_audio_smmu[0]);
    r[0]=1;
    auto send=[&](unsigned i,uint32_t op)->int {
        unsigned n=0;
        const TxTrial t=parts?TxTrial{0,vgParts[i].size,0xb000003e}:txTrials[i];
        const auto *source=parts?vgParts[i].data:graph+t.start;
        auto *stat=r+8+(parts?4:6)*i;
        if (op==AR_OP_MEM_MAP) n=ar_map(packet,sizeof packet,kPort,++token,vgBase,kBytes);
        else if (op==AR_OP_MEM_UNMAP) n=ar_unmap(packet,sizeof packet,kPort,++token,handle);
        else {
            const uint32_t close[]={1,0x08001005,8,0,1,t.id};
            const bool opening=op==AR_OP_GRAPH_OPEN;
            const Blob b=opening?Blob{tx.offset,t.length}:(t.id?Blob{kScratch,sizeof close}:pack.blobs[5]);
            const uint8_t *data=opening?source:(t.id?reinterpret_cast<const uint8_t *>(close):vgData+b.offset);
            // Copy each original range to a cache-line aligned command buffer.
            for (unsigned j=0;j<b.bytes;j+=8) {
                uint64_t val;
                memcpy(&val,data+j,8);
                region[(b.offset+j)/8]=val;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            n=oob(packet,sizeof packet,++token,op,vgBase,handle,b);
        }
        uint32_t result=0;
        int rc=vgExchange(packet,n,op,0,result);
        if (rc==kUncertain) r[4]=1;
        if (op==AR_OP_MEM_MAP) { r[1]=rc; if (!rc) { handle=result; r[2]=1; } }
        else if (op==AR_OP_MEM_UNMAP) { r[3]=rc; if (!rc) r[2]=0; }
        else if (op==AR_OP_GRAPH_CLOSE) { stat[2]=rc; if (!rc) r[5]=0; }
        else {
            stat[0]=parts?int(vgParts[i].mid):1; stat[1]=rc;
            if (!rc) r[5]=int(i+1);
            if (rc>=0) {
                __asm__ volatile("dsb sy" ::: "memory");
                // Use only immutable, host-validated lengths for walking headers.
                for (unsigned p=0,index=1;p+16<=t.length;++index) {
                    const auto *src=source+p;
                    const unsigned len=word(src+8);
                    if (len>t.length-p-16) break;
                    const uint32_t error=uint32_t(region[(tx.offset+p+8)/8]>>32);
                    if (error) {
                        stat[3]=int(index);
                        if (!parts) { stat[4]=int(word(src+4)); stat[5]=int(error); }
                        break;
                    }
                    p+=16+((len+7)&~7u);
                }
            }
        }
        return rc;
    };
    const bool passed=isolateTx(send,parts?unsigned(sizeof(vgParts)/sizeof(*vgParts)):0);
    r[0]=passed?3:2;
    snapshotSmmu(); r[7]=int(marble_audio_smmu[0]);
}
#if MARBLE_VOICE_ALTERNATES
// Run each complete, unmodified Forte handset topology in isolation. The
// return value is permission to reuse the DMA area, not graph acceptance.
static bool vgForte(const uint8_t (&input)[marble_voice::kDualBytes],
                    volatile uint64_t *region,volatile int32_t *r,volatile uint32_t *audit,
                    volatile int32_t *prepare=nullptr,marble_voice::Media *media=nullptr,
                    volatile int32_t *hardware=nullptr) {
    using namespace marble_voice;
    Pack pack={};
    if (r[0] || !up || stopping || !unpack(input,sizeof input,pack)) return false;
    r[0]=1;
    snapshotSmmu();
    if (audit) audit[0]=marble_audio_smmu[0];
    if (dmaFaults(marble_audio_smmu[0])) return false;
    for (unsigned i=0;i<sizeof input;i+=8) {
        uint64_t u;
        memcpy(&u,input+i,8);
        region[i/8]=u;
    }
    const unsigned sub=media?media->sub:0;
    if (sub>1) return false;
    const uint32_t vsid[]={4,0x080011bc,4,0,sub?kSecondaryVsid:kPrimaryVsid,0};
    constexpr unsigned scratch=kDualBytes-512;
    for (unsigned i=0;i<sizeof vsid;i+=8) {
        uint64_t u;
        memcpy(&u,reinterpret_cast<const uint8_t *>(vsid)+i,8);
        region[(scratch+i)/8]=u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    uint8_t packet[160]={};
    uint32_t handle=0;
    unsigned stage=0;
    const bool slots=audit && PE_parse_boot_argn("marble-ipa-stage",&stage,sizeof stage) &&
                     stage>=57 && stage<=kLastIpaStage;
    auto send=[&](unsigned step,uint32_t op,unsigned item) -> int {
        r[1]=int(step);
        unsigned bytes=0;
        if (slots && step==38 && op==AR_OP_SET_CFG) {
            bytes=slotRoute(packet,sizeof packet,++token);
        } else if (hardware && step>=35 && step<=37) {
            const auto *list=input+pack.blobs[4].offset;
            if (pack.blobs[4].bytes!=40 || word(list+16)!=5 || word(list+20)!=0xb0000002) return kNotSent;
            bytes=ar_graph_command(packet,sizeof packet,kPort,++token,op,word(list+20));
        } else if (audit && step>=kEndpointFirst && step<=kEndpointLast && op==AR_OP_SET_CFG)
            bytes=endpoint(packet,sizeof packet,++token,step,true,sub);
        else if (op==AR_OP_MEM_MAP) bytes=ar_map(packet,sizeof packet,kPort,++token,vgBase,kDualBytes);
        else if (op==AR_OP_MEM_UNMAP) bytes=ar_unmap(packet,sizeof packet,kPort,++token,handle);
        else if (item<=11) {
            const Blob b=item==11?Blob{scratch,sizeof vsid}:pack.blobs[item];
            // APM can put its error code in an OOB parameter. Restore the
            // immutable, host-validated list before sending a second command.
            if ((prepare || media) && (item==4 || item==5)) {
                for (unsigned j=0;j<b.bytes;j+=8) {
                    uint64_t u;
                    memcpy(&u,input+b.offset+j,8);
                    region[(b.offset+j)/8]=u;
                }
                __asm__ volatile("dsb sy" ::: "memory");
            }
            bytes=oob(packet,sizeof packet,++token,op,vgBase,handle,b,kDualBytes);
        }
        uint32_t result=0;
        const int rc=vgExchange(packet,bytes,op,0,result);
        if (slots && step==38) {
            auto *route=native_xigua_slots;
            const unsigned index=media?2u:hardware?1u:0u;
            route[0]=route[0]|(1<<index);
            route[2+index]=rc;
            if (!rc) route[1]=route[1]|(1<<index);
            route[5+index]=int(bytes);
        }
        if (audit && step>=kEndpointFirst && step<=kEndpointLast) {
            audit[2+step-kEndpointFirst]=uint32_t(rc);
            if (!rc) audit[7]=audit[7]+1;
        }
        if (!rc && op==AR_OP_MEM_MAP) handle=result;
        if (hardware && step>=35 && step<=37) {
            hardware[2+step-35]=rc;
            if (!rc) hardware[1]=hardware[1]|(1<<(step-35));
            if (step==36 && !rc) {
                IOSleep(3);
                for (unsigned i=0;i<2;++i) {
                    const unsigned addr=(121u+i*2u)*4096+4;
                    unsigned last=tlmm.read(addr)&1,edges=0;
                    for (unsigned j=0;j<2048;++j) {
                        const auto line=tlmm.read(addr)&1;
                        edges+=line!=last;last=line;
                    }
                    hardware[5+i]=int(edges);
                }
            }
        } else if (prepare && (step==27 || step==28)) {
            const unsigned i=step-27;
            prepare[0]=prepare[0]|(1<<i);
            prepare[2+i]=rc;
            if (!rc) prepare[1]=prepare[1]|(1<<i);
        } else if (media && step>=27 && step<=32) {
            native_xigua_handset[10+step-27]=rc;
            if (!rc) native_xigua_handset[9]=native_xigua_handset[9]|(1<<(step-27));
        } else if (!rc && step<31) r[2]=r[2]|(1<<step);
        return rc;
    };
    Lifecycle life={};
    r[3]=life.run(send,audit!=nullptr,prepare!=nullptr,media,hardware!=nullptr,slots);
    r[4]=int(life.failed);r[5]=life.error;r[6]=int(life.cleanup);r[7]=life.uncertain;
    r[8]=life.mapped;r[9]=life.rx;r[10]=life.tx;r[11]=int(life.registered);r[12]=life.configured;
    snapshotSmmu();r[13]=int(dmaFaults(marble_audio_smmu[0]));
    if (audit) audit[1]=marble_audio_smmu[0];
    r[14]=!life.mapped && !life.rx && !life.tx && !life.registered &&
          !life.uncertain && !life.cleanup && !r[13] && (!audit || audit[0]==audit[1]);
    if (prepare) {
        prepare[4]=life.failed;
        prepare[5]=life.uncertain;
        prepare[6]=r[14];
        prepare[7]=r[3] && r[14] && prepare[0]==3 && prepare[1]==3;
    }
    r[0]=2;
    return r[14];
}
#endif
static void vgProbe() {
    using namespace marble_voice;
    uint32_t level=0;
    if (!PE_parse_boot_argn("marble-ipa-stage",&level,sizeof level) || level<38 || level>kLastIpaStage) return;
    auto *v=native_xigua_graph;
    v[0]=1;
    Pack pack={};
    if (memoryHandle || playing || inFlight || graphsReady || marble_audio_stats[40]!=8 ||
        !marble_audio_dma_virtual || !unpack(vgData,sizeof vgData,pack)) { v[7]=1; return; }
    auto *region=reinterpret_cast<volatile uint64_t *>(marble_audio_dma_virtual+vgOffset);
    if (level==39 || level==40) { vgTxProbe(pack,region,level==40); return; }
    if (level>=41 && level<=51 && !vgCheckModules(level)) return;
#if MARBLE_VOICE_ALTERNATES
    if (level>=50 && !vgForte(vgDual,region,native_xigua_forte,level>=51?native_xigua_dual:nullptr,
                              level>=53?native_xigua_prepare:nullptr)) return;
    if ((level==50 || level==51) && !vgForte(vgRve,region,native_xigua_forte+16,
                                              level==51?native_xigua_dual+8:nullptr)) return;
    if (level>=51) {
        if (native_xigua_forte[3] && native_xigua_dual[7]==5) vgPowerProbe(level);
        return;
    }
#else
    if (level>=50) return;
#endif
    uint8_t packet[GPR_MAX_PACKET]={};
    const uint32_t modules[]={0x0700100e,0x07001024,0x10013d01,0x1000ff51};
    for (unsigned i=0;level==38 && i<4;++i) {
        uint32_t value=0;
        const unsigned n=xigua_amdb_query(packet,sizeof packet,kPort,++token,modules[i]);
        const int rc=vgExchange(packet,n,kGet,modules[i],value);
        v[16+i]=rc?((rc>0)?-100-rc:rc):int(value);
    }
    for (unsigned i=0;i<sizeof(vgData);i+=8) {
        uint64_t word64;
        memcpy(&word64,vgData+i,8);
        region[i/8]=word64;
    }
    if (level>=41 && native_xigua_amdb[10]!=0) {
        if (sizeof vgDiagnosticTx>pack.blobs[1].bytes) return;
        for (unsigned i=0;i<sizeof vgDiagnosticTx;i+=8) {
            uint64_t val;
            memcpy(&val,vgDiagnosticTx+i,8);
            region[(pack.blobs[1].offset+i)/8]=val;
        }
        pack.blobs[1].bytes=sizeof vgDiagnosticTx;
        native_xigua_amdb[3]=1;
    }
    const uint32_t vsid[]={4,0x080011bc,4,0,kPrimaryVsid,0};
    for (unsigned i=0;i<sizeof(vsid);i+=8) {
        uint64_t word64;
        memcpy(&word64,reinterpret_cast<const uint8_t *>(vsid)+i,8);
        region[(kScratch+i)/8]=word64;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t handle=0;
    auto send=[&](unsigned step,uint32_t opcode,unsigned item) -> int {
        v[1]=int(step);
        unsigned bytes=0;
        if (step>=kEndpointFirst && step<=kEndpointLast && opcode==AR_OP_SET_CFG) {
            native_xigua_endpoints[0]=int(step-kEndpointFirst+1);
            bytes=endpoint(packet,sizeof packet,++token,step);
        } else if (opcode==AR_OP_MEM_MAP) bytes=ar_map(packet,sizeof packet,kPort,++token,vgBase,kBytes);
        else if (opcode==AR_OP_MEM_UNMAP) bytes=ar_unmap(packet,sizeof packet,kPort,++token,handle);
        else {
            const Blob b=item==11?Blob{kScratch,sizeof vsid}:pack.blobs[item];
            bytes=oob(packet,sizeof packet,++token,opcode,vgBase,handle,b);
        }
        uint32_t result=0;
        const int rc=vgExchange(packet,bytes,opcode,0,result);
        if (step>=kEndpointFirst && step<=kEndpointLast) {
            native_xigua_endpoints[1+step-kEndpointFirst]=rc;
            if (!rc) native_xigua_endpoints[6]=native_xigua_endpoints[6]+1;
        }
        if (!rc && opcode==AR_OP_MEM_MAP) handle=result;
        if (!rc) v[6]=v[6]|(1<<step);
        return rc;
    };
    Lifecycle state={};
    const bool passed=state.run(send,level>=43);
    if (level>=43) {
        native_xigua_endpoints[7]=passed && native_xigua_endpoints[6]==5;
        native_xigua_endpoints[8]=native_xigua_amdb[3];
    }
    v[1]=int(state.step); v[7]=int(state.failed); v[8]=state.error; v[9]=int(state.cleanup);
    v[10]=state.uncertain; v[11]=state.mapped; v[12]=state.rx; v[13]=state.tx;
    v[14]=int(state.registered); v[15]=state.configured;
    v[20]=passed && !native_xigua_amdb[3]; v[22]=passed && native_xigua_amdb[3];
    if (passed && level>=45) vgPowerProbe(level);
    snapshotSmmu(); v[21]=int(marble_audio_smmu[0]);
}
