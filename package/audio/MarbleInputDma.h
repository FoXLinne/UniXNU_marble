// SPDX-License-Identifier: BSD-2-Clause-Patent
// One writer (ADSP worker). Keep xigua's four outstanding periods in issue
// order even if GLINK completes out of order. DMA slots are never tokens.
#pragma once
#include "ShengGpr.h"
#include "ShengAudioReach.h"
#include "MarbleInputAbi.h"
namespace marble_input {
constexpr unsigned kSlots=4,kFrames=MARBLE_INPUT_RATE/100,kStride=sizeof(int16_t);
constexpr unsigned kBytes=kFrames*kStride,kMap=8192;
static_assert(kSlots*kBytes<=kMap, "capture map too small");
// xigua captureMic's first-period writeback check. The primed period is
// discarded in its entirety and scrubbed before the slot can be reissued.
constexpr uint64_t kMarker=0xa6ce59d3e817172bULL;
static_assert(kBytes%8==0);
static inline bool prime(volatile uint64_t *dst) {
    for (unsigned i=0;i<kBytes/8;++i) dst[i]=kMarker;
    return dst[0]==kMarker && dst[kBytes/8-1]==kMarker;
}
static inline bool written(volatile uint64_t *dst,unsigned offset,unsigned bytes,volatile uint32_t *d) {
    if (offset>=kBytes || !bytes || bytes>kBytes-offset || (offset|bytes)%kStride) return false;
    unsigned untouched=0,zero=0;
    for (unsigned i=offset;i<offset+bytes;i+=kStride) {
        const unsigned shift=(i&6)*8;
        const uint16_t word=uint16_t(dst[i/8]>>shift);
        untouched+=word==uint16_t(kMarker>>shift);
        zero+=word==0;
    }
    for (unsigned i=0;i<kBytes/8;++i) dst[i]=0;
    d[1]=bytes/kStride;d[2]=untouched;d[3]=zero;
    return untouched<bytes/kStride;
}
struct Slot {
    uint32_t token,offset,bytes;
    bool done;
};
struct Queue {
    uint64_t base;
    uint32_t handle,port;
    Slot slots[kSlots]={};
    unsigned first=0,count=0;
    unsigned next() const {return (first+count)%kSlots;}
    uint64_t address(unsigned i) const {return base+uint64_t(i)*kBytes;}
    bool issue(uint32_t token) {
        if (!handle || !port || !token || count==kSlots) return false;
        for (auto &s:slots) if (token==s.token) return false;
        slots[next()]={token,0,0,false};++count;
        return true;
    }
    // 0 unrelated, 1 matched, -1 invalid current transaction.
    int complete(const uint8_t *packet,unsigned bytes,uint32_t &status,bool draining=false) {
        GprPacket g={};
        if (!packet || gpr_decode(packet,bytes,&g)!=GprOk || !g.token) return 0;
        for (unsigned i=0;i<kSlots;++i) {
            Slot &s=slots[i];
            if (s.token!=g.token) continue;
            ArAnswer a={};
            if (s.done || g.size!=bytes || g.src_domain!=GPR_DOMAIN_ADSP ||
                g.dst_domain!=GPR_DOMAIN_APPS || g.src_port!=AR_IID_CAP_SHMEM ||
                g.dst_port!=port) return -1;
            int kind=ar_parse(packet,bytes,&a);
            status=a.status;
            // Accept the existing compact replies and the two complete SPF
            // layouts. Empty slots may only be retired after muting.
            const unsigned n=g.payload_bytes;
            if (kind!=ArReadDone || (n!=24 && n!=32 && n!=56 && n!=60) ||
                a.status || a.handle!=handle || a.address!=address(i) ||
                (!draining && !a.data_bytes) || a.offset>=kBytes ||
                a.data_bytes>kBytes-a.offset || (a.offset|a.data_bytes)%kStride) return -1;
            s.offset=a.offset;s.bytes=a.data_bytes;s.done=true;
            return 1;
        }
        return 0;
    }
    bool ready() const {return count && slots[first].done;}
    void retire() {
        if (!ready()) return;
        slots[first]={};first=(first+1)%kSlots;--count;
    }
};
// A short bounded FIFO absorbs the difference between HAL quanta and
// 10 ms periods. Never return previously consumed or stale session data.
struct Ring {
    static constexpr unsigned capacity=8192;
    int16_t pcm[capacity];
    unsigned first,count;
    void reset() {__builtin_memset(pcm,0,sizeof pcm);first=count=0;}
    bool push(int16_t sample) {
        const bool full=count==capacity;
        if (full) {first=(first+1)%capacity;--count;}
        pcm[(first+count)%capacity]=sample;++count;
        return full;
    }
    unsigned take(int16_t *out,unsigned frames) {
        unsigned n=frames<count?frames:count;
        for (unsigned i=0;i<n;++i) {
            out[i]=pcm[first];pcm[first]=0;first=(first+1)%capacity;
        }
        count-=n;
        return n;
    }
};
}
