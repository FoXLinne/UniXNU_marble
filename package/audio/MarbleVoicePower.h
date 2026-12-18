// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7475 marble_live.dts: lpass-cdc, tx_core_clk and va_core_clk.
// PRM ordering follows sheng AudioProbe::micPrm. The two clock paths
// share a mux, so each is checked separately with both block votes held.
#pragma once
#include "MarbleVoiceGraph.h"
namespace marble_voice {
enum Resource : unsigned { Macro, Codec, TxClock, VaClock, ResourceCount };
constexpr uint32_t kPrmRate=19200000;
constexpr uint32_t kResourceId[]={AR_HW_MACRO, AR_HW_DCODEC, AR_CLK_TX_CORE_MCLK, AR_CLK_VA_CORE_MCLK};
constexpr unsigned kCoreParam=0x08001032, kClockParam=0x0800102c;
static inline unsigned resourcePacket(uint8_t *out,unsigned cap,unsigned txn,unsigned item,bool acquire) {
    if (!out || cap<80 || !txn || item>=ResourceCount) return 0;
    if (item<TxClock) return ar_prm_vote(out,cap,AR_PRM_IID,txn,kResourceId[item],acquire);
    return ar_prm_clock(out,cap,AR_PRM_IID,txn,kResourceId[item],acquire?kPrmRate:0);
}
// The stock audio_prm_callback returns a parameter ID followed by status.
// A basic success alone cannot establish ownership of the resource.
static inline bool resourceReply(const uint8_t *p,unsigned n,unsigned txn,unsigned op,
                                 unsigned item,int &rc,uint32_t &detail) {
    GprPacket g={};
    if (!p || !txn || item>=ResourceCount || (op!=AR_OP_PRM_REQUEST && op!=AR_OP_PRM_RELEASE) ||
        gpr_decode(p,n,&g)!=GprOk || g.size!=n || g.token!=txn ||
        g.src_domain!=GPR_DOMAIN_ADSP || g.dst_domain!=GPR_DOMAIN_APPS ||
        g.src_port!=AR_PRM_IID || g.dst_port!=AR_PRM_IID || g.payload_bytes<8) return false;
    auto *d=g.payload;
    const unsigned status=word(d+4);
    const unsigned expected=op==AR_OP_PRM_REQUEST?AR_OP_PRM_REQUEST_DONE:AR_OP_PRM_RELEASE_DONE;
    detail=0;
    if (g.opcode==GPR_OP_BASIC_RESULT) {
        if (word(d)!=op || !status || g.payload_bytes!=8) return false;
    } else {
        if (g.opcode!=expected || word(d)!=(item<TxClock?kCoreParam:kClockParam)) return false;
        if (g.payload_bytes!=8) {
            if (item<TxClock || g.payload_bytes<12) return false;
            const unsigned failures=word(d+8);
            if (failures>1 || g.payload_bytes!=12+8*failures || (failures && !status)) return false;
            if (failures) {
                if (word(d+12)!=kResourceId[item]) return false;
                detail=word(d+16);
            }
        }
    }
    rc=status>0x7fffffffu?0x7fffffff:int(status);
    return true;
}
struct ResourceProbe {
    unsigned tried,granted,releaseTried,released,held;
    bool uncertain;
    int request[ResourceCount],release[ResourceCount];
    template<class Send> bool run(Send &send) {
        if (tried || held || uncertain) return false;
        auto issue=[&](unsigned item,bool acquire) {
            const unsigned bit=1u<<item;
            if (uncertain || (acquire?bool(tried&bit):(!(held&bit) || (releaseTried&bit)))) return false;
            (acquire?tried:releaseTried)|=bit;
            int rc=send(item,acquire);
            (acquire?request:release)[item]=rc;
            if (rc==kUncertain) uncertain=true;
            if (rc) return false;
            if (acquire) { granted|=bit;held|=bit; }
            else { released|=bit;held&=~bit; }
            return true;
        };
        if (issue(Macro,true) && issue(Codec,true)) {
            for (unsigned i=TxClock;i<=VaClock && !uncertain;++i) {
                if (issue(i,true) && !issue(i,false)) break;
            }
        }
        // A parent block cannot be released under an outstanding child.
        if (!(held&~3u) && (held&2)) issue(Codec,false);
        if (!(held&~1u) && (held&1)) issue(Macro,false);
        return granted==15 && released==15 && !held && !uncertain;
    }
};
}
