// SPDX-License-Identifier: BSD-2-Clause-Patent
// The ADSP transport thread only enqueues bounded replies. Ordinary GPR
// messages stay in their own queue through both control transactions.
static MarbleAdspChannel *vgRpcChannel;
static XiguaFastrpcQueue vgRpcInbox;
static bool vgRpcPending;
alignas(8) static uint8_t vgStage[marble_rpc::Page];
static bool vgRpcCopy(bool write) {
    if (!vgRpcMemoryReady()) return false;
    auto *p=reinterpret_cast<volatile uint64_t *>(vgMapping->getVirtualAddress());
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i=0;i<sizeof vgStage;i+=8) {
        uint64_t value;
        if (write) {
            memcpy(&value,vgStage+i,8);
            p[i/8]=value;
        } else {
            value=p[i/8];
            memcpy(vgStage+i,&value,8);
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (write) for (unsigned i=0;i<sizeof vgStage;i+=8) {
        uint64_t value;
        memcpy(&value,vgStage+i,8);
        if (value!=p[i/8]) return false;
    }
    return true;
}
static bool vgRpcConnected() {
    auto &ch=native_xigua_fastrpc;
    return vgRpcChannel && !stopping && __atomic_load_n(&ch.ready,__ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&ch.disconnected,__ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&ch.bad_bytes,__ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&vgRpcInbox.overflow,__ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&native_xigua_rpc[6],__ATOMIC_ACQUIRE);
}
// The ordinary audio thread owns the page from submission through receipt
// of a terminal reply. Never touch DSP-provided argument addresses.
static bool vgRpcCapabilities(uint32_t worker,unsigned attempt) {
    using namespace marble_rpc;
    auto *v=native_xigua_rpc+24;
    if (attempt>1) return false;
    auto *trial=native_xigua_rpc_layout+attempt*8;
    uint8_t msg[40]={};
    Layout layout={};
    if (!capabilities(unsigned(vgSession),worker,vgStage,layout,msg,attempt) || !vgRpcCopy(true)) return false;
    trial[0]=1;
    v[1]=0;v[2]=0;v[3]=0;
    __atomic_store_n(&vgRpcPending,true,__ATOMIC_RELEASE);
    if (marble_adsp_send(vgRpcChannel,msg,sizeof msg)) {
        __atomic_store_n(&vgRpcPending,false,__ATOMIC_RELEASE);
        return false;
    }
    v[0]=1;
    uint64_t limit;
    clock_interval_to_deadline(2000,kMillisecondScale,&limit);
    bool complete=false;
    while (vgRpcConnected() && mach_absolute_time()<limit) {
        VoiceRpcMessage incoming={};
        if (!xigua_fastrpc_pop(vgRpcInbox,incoming)) {IOSleep(1);continue;}
        Result answer={};
        const Reply kind=reply(incoming.data,incoming.bytes,layout.context,answer);
        if (kind==Reply::Early || kind==Reply::Signal || kind==Reply::Foreign) continue;
        if (kind!=Reply::Final) break;
        trial[1]=answer.status;
        trial[2]=int(answer.flags);
        v[1]=answer.status;
        if (!vgRpcCopy(false)) break;
        v[2]=metadata_intact(vgStage,sizeof vgStage,layout);
        trial[3]=v[2];
        // Count changed words in the saved host layout. Do not log values
        // or follow any pointers written into shared memory by the DSP.
        trial[4]=get32(vgStage+layout.offset[0])==kCapabilities;
        for (unsigned i=40*layout.count;i+4<=layout.metadata_bytes;i+=4)
            if (get32(vgStage+i)) trial[5]=trial[5]+1;
        for (unsigned i=0;i<kCapabilities;++i)
            if (get32(vgStage+layout.offset[1]+4*i)) trial[6]=trial[6]+1;
        for (unsigned i=layout.used_bytes;i<Page;++i)
            if (vgStage[i]) trial[7]=trial[7]+1;
        if (!answer.status) v[3]=trial[6];
        trial[0]=2;
        v[0]=2;
        complete=trial[4] && !trial[7];
        break;
    }
    __atomic_store_n(&vgRpcPending,false,__ATOMIC_RELEASE);
    if (!complete) native_xigua_rpc[21]=1;
    return complete;
}
static void vgRpcProbe(unsigned level) {
    using namespace marble_rpc;
    auto *s=native_xigua_rpc;
    if (s[0]!=7 || s[9] || !vgRpcConnected() ||
        __atomic_load_n(&native_xigua_fastrpc.messages,__ATOMIC_ACQUIRE)) return;
    const uint64_t tid=level>=43 ? thread_tid(current_thread()) : kClient;
    if (!tid || tid>0x3fffffff) {s[9]=-1;return;}
    unsigned previous=0;
    if (level>=43) {
        if (!vgRpcCapabilities(uint32_t(tid),0)) return;
        previous=1;
        if (level>=44 && s[25]==kBadParameter && s[26] && vgRpcConnected()) {
            if (!vgRpcCapabilities(uint32_t(tid),1)) return;
            previous=2;
        }
    }
    Root root={};
    for (unsigned method=0;method<2;++method) {
        s[9]=int(method)+1;
        uint8_t msg[40]={};
        if (!vgRpcConnected() || !root.prepare(unsigned(vgSession),vgStage,msg,uint32_t(tid),previous)) break;
        if (!vgRpcCopy(true)) {root.abandon(false);break;}
        s[10]=s[10]+1;
        __atomic_store_n(&vgRpcPending,true,__ATOMIC_RELEASE);
        if (marble_adsp_send(vgRpcChannel,msg,sizeof msg)) {
            __atomic_store_n(&vgRpcPending,false,__ATOMIC_RELEASE);
            root.abandon(false); break;
        }
        uint64_t limit;
        clock_interval_to_deadline(2000,kMillisecondScale,&limit);
        while (root.pending && vgRpcConnected() && mach_absolute_time()<limit) {
            VoiceRpcMessage incoming={};
            if (!xigua_fastrpc_pop(vgRpcInbox,incoming)) {IOSleep(1);continue;}
            const Reply kind=root.receive(incoming.data,incoming.bytes);
            if (kind==Reply::Final) {
                s[11+method]=root.status;
                if (vgRpcCopy(false) && metadata_intact(vgStage,sizeof vgStage,root.layout))
                    s[13+method]=1;
            }
        }
        __atomic_store_n(&vgRpcPending,false,__ATOMIC_RELEASE);
        if (root.pending) {root.abandon(true);s[15]=1;}
        if (root.finished || !root.held) break;
    }
    s[16]=int(root.sent);s[17]=int(root.finals);s[18]=int(root.early);s[19]=int(root.other);
    s[20]=root.held;s[21]=root.uncertain;
    s[22]=__atomic_load_n(&vgRpcInbox.overflow,__ATOMIC_ACQUIRE);
    s[23]=root.passed() && vgRpcConnected() && vgRpcMemoryReady();
    s[9]=3;
}
