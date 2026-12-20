// SPDX-License-Identifier: BSD-2-Clause-Patent
// The capture thread alone owns DMA and request state. GLINK callbacks only
// post messages. Terminal errors keep the DMA arena wired until RAM reset.
namespace SensorSession {
using namespace MarbleSensorRpc;
#include "MarbleSensorDma.inc"
#include "MarbleVendorData.inc"
static XiguaFastrpcQueue inbox;
static MarbleAdspChannel *channel;
static unsigned online, disconnected;
static const MarbleAdspClient callbacks = {
    [](void *,int up) {
        if (!up && __atomic_load_n(&online,__ATOMIC_ACQUIRE)) __atomic_store_n(&disconnected,1u,__ATOMIC_RELEASE);
        native_slpi_stats[2]=up?2:1;
        __atomic_store_n(&online,unsigned(up!=0),__ATOMIC_RELEASE);
    },
    [](void *,const uint8_t *data,uint32_t len) {xigua_fastrpc_push(inbox,data,len);}
};
struct Slot { Layout layout; Step pending; };
struct State {
    Slot slots[2];
    uint8_t stage[ListenerSize];
    MarbleSensorListener::Service service;
    bool registered;
    Step phase;
    unsigned seq,wait,trial,retryMask,capWritten,capNonzero,capCode;
    bool legacy,failed;
    uint32_t result,handle;
    void fail(uint32_t rc) {failed=true; result=rc;}
    bool copy(unsigned i,bool write) {
        if (!srRpcMemoryReady()) return false;
        if (i>=2) return false;
        unsigned bytes=slots[i].layout.mapped_bytes;
        if (!bytes || bytes%Page || bytes>(i?ListenerSize:Page)) return false;
        auto *p=srMapping+i*Page;
        __asm__ volatile("dsb sy" ::: "memory");
        if (write) memcpy(p,stage,bytes);
        // Invalidate only a private, page-aligned buffer after a final reply.
        // Before sending, clean it to PoC and remove all cached CPU lines.
        for (unsigned j=0;j<bytes;j+=64) {
            if (write) __asm__ volatile("dc civac, %0" :: "r"(p+j) : "memory");
            else __asm__ volatile("dc ivac, %0" :: "r"(p+j) : "memory");
        }
        __asm__ volatile("dsb sy" ::: "memory");
        if (!write) memcpy(stage,p,bytes);
        return true;
    }
    void send(Step op) {
        if (failed) return;
        phase=op; wait=0;
        unsigned i=op==Init || op==Next;
        auto &slot=slots[i];
        uint8_t msg[40]={};
        if (slot.pending || !prepare(op,unsigned(srSession),++seq,!legacy,handle,stage,slot.layout,msg,trial,op==Next?&service.response:nullptr) ||
            !copy(i,true)) {fail(-EIO);return;}
        slot.pending=op;
        if (marble_slpi_send(channel,msg,sizeof(msg))) fail(-ENOBUFS);
    }
    void receive(const VoiceRpcMessage &m) {
        for (unsigned i=0;i<2;i++) {
            auto &slot=slots[i];
            if (!slot.pending) continue;
            Result r={};
            Reply kind=reply(m.data,m.bytes,slot.layout.context,r);
            if (kind==Reply::Foreign) continue;
            if (kind==Reply::Malformed) {fail(-EINVAL);return;}
            if (kind!=Reply::Final) return;
            const Step op=slot.pending;
            slot.pending=Waiting;
            if (op==Capabilities) {
                if (!copy(i,false) || !metadata_intact(stage,i?ListenerSize:Page,slot.layout) ||
                    get32(stage+slot.layout.offset[0])!=CapabilityCount) {fail(-EIO);return;}
                for (unsigned k=0;k<CapabilityCount;k++) {
                    const uint32_t v=get32(stage+slot.layout.offset[1]+4*k);
                    if (v!=CapabilityMarker) {++capWritten;if (v) ++capNonzero;}
                }
                capCode=!r.status?1:uint32_t(r.status)==0x8000040eu?2:uint32_t(r.status)==0x80000600u?3:4;
                if (capCode==4) {fail(uint32_t(r.status));return;}
                send(Attach);return;
            }
            if (op==Attach && (!copy(i,false) || !metadata_intact(stage,i?ListenerSize:Page,slot.layout) ||
                get32(stage+slot.layout.offset[0])!=Client)) {fail(-EIO);return;}
            if (r.status) {
                if (op==Attach && (uint32_t(r.status)==0x80000600u || uint32_t(r.status)==0x8000040eu) && trial<1) {
                    // Each retired trial can only be ERPC (0) or EBADPARM (1).
                    // Report this history separately from the in-flight result.
                    if (uint32_t(r.status)==0x8000040eu) retryMask|=1u<<trial;
                    ++trial;
                    send(Attach);
                    return;
                }
                if (op==Init && !legacy && (uint32_t(r.status)==0x8000043eu || uint32_t(r.status)==0x80000600u)) {
                    legacy=true;send(Init);return;
                }
                phase=op;fail(uint32_t(r.status));return;
            }
            if (op==Attach) send(Init);
            else if (op==Init) {send(Next);send(Open);}
            else if (op==Register) {registered=true;phase=Listening;}
            else if (op==Open || op==Next) {
                if (!copy(i,false) || !metadata_intact(stage,i?ListenerSize:Page,slot.layout)) {fail(-EIO);return;}
                auto *out=stage+slot.layout.offset[2];
                if (op==Open) {
                    handle=get32(out);
                    if (get32(out+4) || !handle) {fail(get32(out+4)?get32(out+4):uint32_t(-ENOENT));return;}
                    send(Register);
                } else {
                    if (!service.dispatch(out,stage+slot.layout.offset[3],slot.layout.length[3])) {
                        fail(-EOVERFLOW);return;
                    }
                    send(Next);
                    if (!failed && registered) phase=Listening;
                }
            }
            return;
        }
    }
    void tick() {
        if (failed || phase==Request) return;
        if (__atomic_load_n(&disconnected,__ATOMIC_ACQUIRE) || __atomic_load_n(&inbox.overflow,__ATOMIC_ACQUIRE) ||
            __atomic_load_n(&dmaStats[6],__ATOMIC_ACQUIRE)) {fail(-EIO);return;}
        if (phase==Waiting) {
            phase=Preparing;
            if (!service.archive.open(vendorBytes,sizeof vendorBytes)) {fail(-EINVAL);return;}
            const int rc=srRpcPrepare();
            if (rc) {fail(rc);return;}
            send(Capabilities);return;
        }
        VoiceRpcMessage m={};
        while (!failed && phase!=Request && xigua_fastrpc_pop(inbox,m)) receive(m);
        if (!failed && phase!=Listening && phase!=Request && ++wait>125) fail(-ETIMEDOUT);
    }
};
static State *state;
}
extern "C" void marble_slpi_rpc_step(unsigned int *status) {
    using namespace SensorSession;
    const uint32_t pd=marble_slpi_pd_status();
    if (native_slpi_stats[0]==13) native_slpi_stats[15]=int32_t(pd);
    if (!state) {
        if ((pd&255)!=4 || native_slpi_stats[0]!=13 || !__atomic_load_n(&online,__ATOMIC_ACQUIRE) || !channel) return;
        void *memory=IOMallocZero(sizeof(State));
        if (memory) state=new (memory) State{};
        if (!state) {status[0]=0x80000001; status[1]=uint32_t(-ENOMEM);return;}
    }
    if (((pd&255)!=4 || native_slpi_stats[0]<0) && !state->failed) state->fail(-EIO);
    state->tick();
    if (native_slpi_stats[0]==13 && (pd&255)==4 && state->capCode)
        native_slpi_stats[15]=int32_t(0x54000000u | (state->capNonzero<<16) | (state->capWritten<<8) | 4);
    status[0]=0x40u|unsigned(state->phase)|(unsigned(dmaStats[0])<<8)|(unsigned(srSession)<<12)|
              (unsigned(dmaStats[3])<<16)|(unsigned(state->legacy)<<24)|(state->trial<<25)|
              (state->retryMask<<27)|(state->capCode<<28)|(unsigned(state->failed)<<31);
    status[1]=state->result;
    if (state->service.calls && !state->failed) {
        // Once ready, replace the fixed firmware size diagnostic with the
        // last name fingerprint and a saturating count of bytes served.
        unsigned bytes=state->service.bytesRead;
        native_slpi_stats[7]=int32_t((state->service.pathTag<<16)|(bytes<65535?bytes:65535));
        status[0]|=0x20;
        status[1]=state->service.diagnostic;
    }
}

extern "C" void marble_slpi_rpc_detail(unsigned int *detail) {
    using namespace SensorSession;
    if (!state) return;
    if (native_slpi_stats[0]<0 && !strncmp(native_adsp_text,"SLPI: ",6)) {
        detail[0]=0x3143534d; // MSC1
        for (unsigned i=0;i<28 && native_adsp_text[i+6];++i)
            reinterpret_cast<uint8_t *>(detail+1)[i]=uint8_t(native_adsp_text[i+6]);
        return;
    }
    const auto &s=state->service;
    detail[0]=0x3152534d; // MSR1
    detail[1]=s.ram.created;
    detail[2]=s.ram.written;
    detail[3]=s.bytesRead;
    detail[4]=s.jsonOpens;
    detail[5]=s.dirEntries;
    detail[6]=s.lastError;
    detail[7]=(s.errors<<16)|s.calls;
}
