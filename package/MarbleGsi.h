#pragma once
#include <stdint.h>

// Marble AP EE0, GSI 3.0. Offsets relative to gsi-base (0x03e04000).
// dataipa gsihal_reg.c GSI_VER_3_0 and ipa_utils.c IPA_5_1, non-APQ.
enum { MGStatus=0x25000, MGChCmd=0x25008, MGEvCmd=0x25010,
       MGParam2=0x25040, MGParam4=0x25050, MGChClear=0x25098, MGEvClear=0x250a4 };
struct MarbleGsiRing {
    uint32_t channel, endpoint, event, tx;
    uint32_t ch_context, ev_context, ch_db, ev_db;
    uint32_t transfer[4], completion[4];
};
static inline int marble_gsi_ring(struct MarbleGsiRing *out, unsigned index,
                                  unsigned channels, unsigned events, uint32_t bytes)
{
    // Two 4 KiB rings per pipe, 256 sixteen-byte elements each.
    static const uint8_t pipes[4][3] = {{12,14,1},{13,16,0},{11,2,1},{1,23,0}};
    if (!out || index>=4 || channels>32 || events>32 || channels<=pipes[index][0] ||
        events<=index || bytes<0x8000) return -1;
    const unsigned ch=pipes[index][0], tx=pipes[index][2];
    const uint32_t base=0x20000000u+index*0x2000u;
    const struct MarbleGsiRing r = {
        ch,pipes[index][1],index,tx,
        0x14000+ch*128,0x1c000+index*128,0x24000+ch*8,0x24800+index*8,
        {0x10000002u|(tx<<7), (index<<24)|4096u,base,0},
        {0x10000082u,4096,base+4096,0}
    };
    *out=r;
    return 0;
}
static inline unsigned marble_gsi_state(uint32_t context) { return (context>>20)&15; }

// GSI 3.0 QOS: direct doorbell, byte addressing, single segment.
// Command and LAN use escape buffers. WAN uses smart prefetch, threshold 3.
// Do not copy the v4.2 firmware prefetch fields into GPI scratch.
static inline uint32_t marble_gsi_qos(const struct MarbleGsiRing *r)
{
    const uint32_t weight = r->channel==12 ? 15 : 1;
    const uint32_t prefetch = (r->channel==11 || r->channel==1)
        ? (2u<<10)|(3u<<16) : 1u<<10;
    return (1u<<24)|prefetch|weight;
}
static inline uint32_t marble_gsi_event_prime(const struct MarbleGsiRing *r)
{
    // Reserve one element to distinguish full from empty.
    return r->completion[2]+r->completion[1]-16;
}
