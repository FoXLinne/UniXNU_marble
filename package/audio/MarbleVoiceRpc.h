// SPDX-License-Identifier: BSD-2-Clause-Patent
// Root process control follows unixnu-xigua cba129f XiguaVoiceRpc.inc.
// Request memory is single-owner. Only terminal replies retire a generation.
#pragma once
#include "../xigua/XiguaFastrpcWire.h"
#include "../xigua/XiguaFastrpcQueue.h"

namespace marble_rpc {
using namespace XiguaFastrpcWire;
// SM7475 adsp compute CBs have an IOVA pool [0x80000000,0xf8000000).
// Keep the opaque argument cookie independent from the DMA address.
constexpr uint32_t kIova=0xf7ff0000;
constexpr uint64_t kCookie=0x80000000ULL, kWideCookie=0x180000000ULL;
static_assert(kIova>0x80000000 && kIova<=0xf8000000-Page && !(kIova&(Page-1)));
constexpr int32_t kBadParameter=int32_t(0x8000040eu);
constexpr uint32_t kClient=1;
constexpr unsigned kControlPage=Page;
constexpr unsigned kCapabilities=255;
static inline uint64_t dspAddress(unsigned session) {
    return session>=3 && session<=5 ? (uint64_t(session)<<32)|kIova : 0;
}
// SM8450 adsprpc.c fastrpc_get_info_from_dsp. A separate read-only request
// establishes whether the DSP can access both input and output arguments.
static inline bool capabilities(unsigned session,uint32_t worker,uint8_t *staging,
                                Layout &layout,uint8_t (&msg)[40],unsigned attempt=0) {
    const uint64_t dma=dspAddress(session);
    if (!dma || !worker || worker>0x3fffffffu || attempt>1) return false;
    const uint32_t count=kCapabilities;
    const Argument args[]={{reinterpret_cast<const uint8_t *>(&count),4},{nullptr,count*4}};
    return pack(staging,Page,attempt?kWideCookie:kCookie,dma,0,worker,context(1+attempt,0,0),
                2,scalars(0,1,1),args,2,layout,msg);
}
struct Root {
    Layout layout;
    unsigned sent, finals, early, other;
    bool pending, held, uncertain, finished;
    int32_t status;
    uint32_t owner;
    unsigned initialGeneration;
    bool prepare(unsigned session, uint8_t *staging, uint8_t (&message)[40],
                 uint32_t worker=kClient, unsigned previous=0) {
        const uint64_t dma=dspAddress(session);
        if (!dma || !worker || worker>0x3fffffffu || previous>UINT32_MAX-2 ||
            pending || uncertain || finished || sent>=2 || held!=(sent==1)) return false;
        if (sent && (worker!=owner || previous!=initialGeneration)) return false;
        const Argument arg={reinterpret_cast<const uint8_t *>(&worker),sizeof worker};
        // The ADSP only uses the page offset of this opaque address. It
        // never receives a CPU kernel VA. Never dereference returned args.
        if (!pack(staging,Page,previous==2?kWideCookie:kCookie,dma,held?worker:0,worker,context(previous+sent+1,0,0),1,
                  scalars(held?1:0,1,0),&arg,1,layout,message)) return false;
        owner=worker;
        initialGeneration=previous;
        pending=true;
        ++sent;
        return true;
    }
    void abandon(bool queued) {
        if (!pending) return;
        if (!queued) --sent;
        pending=false;
        uncertain=queued;
        finished=true;
    }
    Reply receive(const uint8_t *data, unsigned bytes) {
        if (!pending || uncertain) return Reply::Foreign;
        Result result={};
        const auto kind=reply(data,bytes,layout.context,result);
        if (kind==Reply::Early) ++early;
        else if (kind==Reply::Signal || kind==Reply::Foreign) ++other;
        else if (kind!=Reply::Final) abandon(true);
        else {
            pending=false;
            status=result.status;
            ++finals;
            if (!status) held=!held;
            finished=status || !held;
        }
        return kind;
    }
    bool passed() const {
        return finished && sent==2 && finals==2 && !status && !pending && !held && !uncertain;
    }
};
}
