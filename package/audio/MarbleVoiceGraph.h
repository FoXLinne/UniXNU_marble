// SPDX-License-Identifier: BSD-2-Clause-Patent
// The map/open/VSID/register/configure/close order follows unixnu-xigua
// cba129f, kernel/audio/XiguaVoiceGraphProbe.inc. The DSP topology is marble's.
#pragma once
#include "ShengAudioReach.h"
#include "ShengGpr.h"
namespace marble_voice {
constexpr unsigned kBytes=65536, kPort=0x3001, kScratch=kBytes-512;
constexpr unsigned kDualBytes=98304;
constexpr uint32_t kRegister=0x01001008, kDeregister=0x01001009, kPrimaryVsid=0x11c05000;
constexpr uint32_t kSecondaryVsid=0x11dc5000; // xigua VOICEMMODE2
constexpr uint32_t kGet=0x01001007, kGetDone=0x02001000, kVersion=0x080013d6;
constexpr int kUncertain=-1, kNotSent=-2;
struct Blob { uint32_t offset, bytes; };
struct Pack { uint8_t magic[8]; uint32_t count, size; Blob blobs[11]; };
static inline bool unpack(const uint8_t *p, unsigned bytes, Pack &pack) {
    if (!p || (bytes!=kBytes && bytes!=kDualBytes)) return false;
    __builtin_memcpy(&pack,p,sizeof pack);
    if (__builtin_memcmp(pack.magic,"MVOICE01",8) || pack.count!=11 || pack.size!=bytes) return false;
    const unsigned scratch=bytes-512;
    unsigned next=128;
    for (const auto &b : pack.blobs) {
        if ((b.offset&63) || b.offset<next || b.offset>=scratch ||
            !b.bytes || (b.bytes&7) || b.bytes>scratch-b.offset) return false;
        next=b.offset+b.bytes;
    }
    return true;
}
static inline uint32_t word(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1])<<8) | (uint32_t(p[2])<<16) | (uint32_t(p[3])<<24);
}
static inline unsigned encode(uint8_t *out, unsigned size, unsigned dst, unsigned txn,
                              uint32_t op, const void *payload, unsigned bytes) {
    if (!out || !dst || !txn) return 0;
    GprPacket p={};
    p.dst_domain=GPR_DOMAIN_ADSP; p.src_domain=GPR_DOMAIN_APPS;
    p.src_port=kPort; p.dst_port=dst; p.token=txn; p.opcode=op;
    return gpr_encode(out,size,&p,payload,bytes);
}
static inline unsigned oob(uint8_t *out, unsigned size, unsigned txn, uint32_t op,
                           uint64_t base, unsigned handle, Blob b, unsigned extent=kBytes) {
    if ((extent!=kBytes && extent!=kDualBytes) || !base || (base&4095) ||
        base>UINT64_MAX-extent || !handle || !b.bytes ||
        b.offset>=extent || b.bytes>extent-b.offset || ((b.offset|b.bytes)&7)) return 0;
    if (op!=AR_OP_GRAPH_OPEN && op!=AR_OP_GRAPH_CLOSE && op!=AR_OP_SET_CFG &&
        op!=AR_OP_GRAPH_PREPARE && op!=AR_OP_GRAPH_START && op!=AR_OP_GRAPH_STOP &&
        op!=kRegister && op!=kDeregister) return 0;
    const uint64_t addr=base+b.offset;
    const uint32_t header[]={uint32_t(addr),uint32_t(addr>>32),handle,b.bytes};
    return encode(out,size,AR_APM_IID,txn,op,header,sizeof header);
}
// Same read-only AMDB query as sheng's ar_amdb_module_version.
static inline unsigned version(uint8_t *out, unsigned size, unsigned txn, uint32_t mid) {
    if (!mid) return 0;
    const uint32_t data[18]={0,0,0,56,3,kVersion,40,0,GPR_DOMAIN_ADSP,1,mid};
    return encode(out,size,3,txn,kGet,data,sizeof data);
}
static inline bool reply(const uint8_t *p, unsigned bytes, unsigned txn, uint32_t op,
                         uint32_t mid, int &rc, uint32_t &value) {
    GprPacket g={};
    if (!p || !txn || gpr_decode(p,bytes,&g)!=GprOk || g.size!=bytes || g.token!=txn ||
        g.src_domain!=GPR_DOMAIN_ADSP || g.dst_domain!=GPR_DOMAIN_APPS ||
        g.src_port!=(mid?3u:AR_APM_IID) || g.dst_port!=kPort) return false;
    const auto *d=g.payload;
    value=0;
    if (g.opcode==GPR_OP_BASIC_RESULT && g.payload_bytes==8 && word(d)==op) {
        if (!word(d+4) && (op==AR_OP_MEM_MAP || op==kGet)) return false;
        rc=word(d+4)>0x7fffffff?0x7fffffff:int(word(d+4)); return true;
    }
    if (op==AR_OP_MEM_MAP && g.opcode==AR_OP_MEM_MAP_DONE && g.payload_bytes==4 && word(d)) {
        value=word(d); rc=0; return true;
    }
    if (op!=kGet || !mid || g.opcode!=kGetDone || g.payload_bytes<4) return false;
    if (word(d)) { rc=int(word(d)&0x7fffffff); if (!rc) rc=1; return true; }
    if (g.payload_bytes!=60 || word(d+4)!=3 || word(d+8)!=kVersion || word(d+12)!=40 ||
        word(d+20)!=GPR_DOMAIN_ADSP || word(d+24)!=1 || word(d+28)!=mid || word(d+36)>1) return false;
    rc=(word(d+16) || word(d+32))?1:0; value=rc?0:word(d+36); return true;
}

// The pinned Forte TX topology has three complete subgraphs followed by
// the inter-subgraph connections. A probe must never close a graph owned
// by an unrelated client or carry on after an ambiguous transaction.
struct TxTrial {
    unsigned start, length, id;
};
constexpr TxTrial txTrials[]={{0,3440,0},{2784,408,0xb0000039},
                              {1360,1424,0xb000003e},{0,1360,0xb000003f}};
static inline bool txShape(const uint8_t *graph, unsigned bytes, TxTrial t) {
    return graph && bytes==txTrials[0].length && t.start<bytes && t.length>=24 &&
           t.length<=bytes-t.start && !((t.start|t.length)&7) &&
           word(graph+t.start)==1 && word(graph+t.start+4)==0x08001001 &&
           word(graph+t.start+16)==1 && word(graph+t.start+20)==(t.id?t.id:0xb000003f);
}
template<class Send> static inline bool isolateTx(Send &send, unsigned parts=0) {
    if (parts>20) return false;
    if (send(0,AR_OP_MEM_MAP)) return false;
    bool full=parts!=0;
    for (unsigned i=0;i<(parts?parts:4);++i) {
        const int rc=send(i,AR_OP_GRAPH_OPEN);
        if (rc==kUncertain) return false;
        if (!rc) {
            if (send(i,AR_OP_GRAPH_CLOSE)) return false;
            if (!i && !parts) { full=true; break; }
        } else if (parts) full=false;
    }
    return !send(0,AR_OP_MEM_UNMAP) && full;
}

struct Media {
    void *context;
    bool (*current)(void *);
    bool (*serve)(void *,bool);
    void (*mute)(void *);
    unsigned sub=0;
    bool receiveOnly=false;
};
struct Lifecycle {
    bool mapped, rx, tx, configured, uncertain;
    unsigned registered, step, failed, cleanup;
    int error;
    template<class Send> bool run(Send &send, bool endpoints=false, bool prepare=false,Media *media=nullptr,
                                  bool deviceOnly=false, bool slots=false) {
        if (mapped || rx || tx || registered || uncertain || step || (prepare && !endpoints) ||
            (slots && !endpoints) || (deviceOnly && (!endpoints || prepare || media)) ||
            (media && (!endpoints || prepare || !media->current || !media->serve || !media->mute ||
                       !media->current(media->context)))) return false;
        auto issue=[&](unsigned stage, uint32_t op, unsigned item) -> bool {
            if (uncertain) return false;
            step=stage;
            const int rc=send(stage,op,item);
            if (!rc) return true;
            if (!failed) { failed=stage; error=rc; }
            if (stage>=13 && stage<=20) cleanup|=1u<<(stage-13);
            if (rc==kUncertain) uncertain=true;
            return false;
        };
        if (!(mapped=issue(2,AR_OP_MEM_MAP,0))) return false;
        rx=issue(3,AR_OP_GRAPH_OPEN,0);
        tx=rx && issue(4,AR_OP_GRAPH_OPEN,1);
        if (tx && issue(5,AR_OP_SET_CFG,11)) {
            for (unsigned i=0;i<5 && issue(6+i,kRegister,6+i);++i) ++registered;
            configured=registered==5 && issue(11,AR_OP_SET_CFG,2) && issue(12,AR_OP_SET_CFG,3);
            if (configured && endpoints) {
                for (unsigned i=22;i<=26;++i)
                    if (!issue(i,AR_OP_SET_CFG,0)) {configured=false;break;}
                if (configured && slots) configured=issue(38,AR_OP_SET_CFG,0);
            }
            // APM permits PREPARE followed by CLOSE. STOP is only legal
            // after START. No media is started during cold qualification.
            if (configured && prepare && issue(27,AR_OP_GRAPH_PREPARE,4))
                issue(28,AR_OP_GRAPH_PREPARE,5);
            // Isolate just the physical RX device, with the amplifier off.
            // The modem-facing subgraphs remain stopped during this check.
            if (configured && deviceOnly && issue(35,AR_OP_GRAPH_PREPARE,4) &&
                issue(36,AR_OP_GRAPH_START,4) && !issue(37,AR_OP_GRAPH_STOP,4)) {
                cleanup|=256;
                return false;
            }
            // XiguaVoiceGraphProbe: perform each START immediately after
            // its PREPARE. Check the selected call again before unmuting.
            if (configured && media) {
                auto valid=[&](){return !uncertain && media->current(media->context);};
                const bool down=valid() && issue(27,AR_OP_GRAPH_PREPARE,4) &&
                                valid() && issue(29,AR_OP_GRAPH_START,4);
                const bool up=down && !media->receiveOnly && valid() && issue(28,AR_OP_GRAPH_PREPARE,5) &&
                              valid() && issue(30,AR_OP_GRAPH_START,5);
                if (down && valid() && !media->serve(media->context,up) && !failed) {
                    failed=33;error=kNotSent;
                }
                media->mute(media->context);
                const bool downStopped=!down || issue(31,AR_OP_GRAPH_STOP,4);
                const bool upStopped=!up || issue(32,AR_OP_GRAPH_STOP,5);
                if (!downStopped || !upStopped || uncertain) {
                    cleanup|=(!downStopped?256u:0u)|(!upStopped?512u:0u);
                    return false;
                }
                if ((!down || (!up && !media->receiveOnly)) && !failed) {failed=34;error=kNotSent;}
            }
        }
        // The DSP keeps references until explicit deregistration.
        const unsigned acquired=registered;
        for (unsigned i=0;i<acquired && !uncertain;++i)
            if (issue(13+i,kDeregister,6+i)) --registered;
        if (rx && issue(18,AR_OP_GRAPH_CLOSE,4)) rx=false;
        if (tx && issue(19,AR_OP_GRAPH_CLOSE,5)) tx=false;
        if (!registered && !rx && !tx && issue(20,AR_OP_MEM_UNMAP,0)) mapped=false;
        if (!failed && configured && !mapped) { step=21; return true; }
        return false;
    }
};
}
