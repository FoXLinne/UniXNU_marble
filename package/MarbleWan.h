// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "MarbleGsi.h"
#include "QcomModemWdsSession.h"
#include "coachz_ipa_modem_proto.h"

// IPA 5.1, non-APQ, rmnet_ipa without aggregation or checksum offload.
// Ring layout shared with MarbleGsi. Reserve a full 16-bit transfer per
// downlink slot, plus one guard byte outside the advertised descriptor.
enum { MwTxCount=8, MwRxCount=16, MwTxBase=0x10000, MwRxBase=0x20000,
       MwTxStride=2048, MwRxStride=65536, MwRxBytes=65535, MwGuard=0xa5,
       MwArena=MwRxBase+MwRxCount*MwRxStride, MwIova=0x20000000, MwMtu=1500 };
static_assert(MwTxBase+MwTxCount*MwTxStride<=MwRxBase && MwArena<=0x200000,"WAN layout");
struct MwRegister { unsigned offset, value; };
static constexpr MwRegister mwProducer[] = {
    {8,0},{12,0},{16,0x44},{20,1},{32,0},{36,0},{52,0},{56,0},{60,4},{64,0}
};
static constexpr MwRegister mwConsumer[] = {
    {8,0},{16,0x2800c4},{20,0xb},{24,0xff000000},{36,0},{44,0},{56,0},{64,0}
};
// IPA v5.1 vendor ipa_cfg_qtime and ipa3_cfg_ep_holb. The AP WAN
// consumer uses generator 1 (1 ms) with a 31 ms head-of-line timeout.
static constexpr unsigned MwTimestamp=14u|(1u<<7)|(14u<<8)|(24u<<16);
static constexpr unsigned MwGranularity=3u|(4u<<3)|(5u<<6)|(5u<<9);
static constexpr MwRegister mwHolb[]={{0x2c,0},{0x30,(1u<<8)|31u},{0x2c,1},{0x2c,1}};
static inline uint32_t mwDivider(uint32_t prior,bool enable) {
    return (prior&0x1ffu)|(enable?(1u<<31):0u);
}
static inline unsigned mwOffset(bool tx,uint64_t ordinal) {
    return tx ? MwTxBase+MwTxStride*(ordinal%MwTxCount) :
                MwRxBase+MwRxStride*(ordinal%MwRxCount);
}
static inline unsigned mwRing(unsigned base,uint64_t ordinal) {
    return base+16*(ordinal%256);
}
static inline bool mwReady(const volatile uint32_t *v) {
    // Max Size from WDA is recorded separately. A one-frame transfer is
    // physically bounded even when the modem returns a smaller limit.
    return v && v[10] && !v[2] && !v[3] && !v[9] && v[12]==0x1ef &&
        v[4]==2 && v[5]==5 && v[6]==5 && v[7]==1 && v[8]==v[17] &&
        v[13]==2 && v[14]==5 && v[15]==5 && v[16]==1 && v[17] && v[17]<=MwRxBytes &&
        v[18]==1 && v[19]>=MwMtu+4 && v[19]<=MwTxStride;
}
static inline bool mwCompletion(const MarbleGsiRing &r,const uint32_t *ev,uint64_t next) {
    return ev && ev[0]==mwRing(r.transfer[2],next) && !ev[1] &&
        (ev[2]>>24)==2 && (ev[3]>>24)==r.channel &&
        (r.tx || (ev[2]&0xffff));
}
static inline unsigned qm_ip_packet_family(const uint8_t *ip,size_t n) {
    if (!ip || n<20 || n>MwMtu) return 0;
    unsigned v=ip[0]>>4;
    if (v==4 && (ip[0]&15)>=5 && size_t(ip[0]&15)*4<=n &&
        ((size_t(ip[2])<<8)|ip[3])==n) return 4;
    if (v==6 && n>=40 && ((size_t(ip[4])<<8)|ip[5])+40==n) return 6;
    return 0;
}
struct QmQmapFrame { unsigned command,mux; const uint8_t *data; size_t bytes; unsigned family; };
// DCM's dedicated IMS bearer is owned by MPSS. Never count a frame as an
// ordinary PDP delivery. A mux number alone is insufficient to identify it.
template<class Pdp> static inline bool mwDedicatedIms(const QmQmapFrame &f,const Pdp &p,
        uint64_t wanEpoch,uint64_t imsEpoch,unsigned local,unsigned node,unsigned port) {
    const auto &s=p.wds;
    const auto &net=s.settings;
    constexpr unsigned needed=QmWdsIpFamily|QmWdsV6Address|QmWdsMtu;
    return f.mux==5 && !f.command && f.family==6 && f.data && f.bytes<=net.mtu &&
        qm_ip_packet_family(f.data,f.bytes)==6 && net.mtu>=1280 && net.mtu<=MwMtu &&
        wanEpoch && wanEpoch==imsEpoch && imsEpoch==s.epoch &&
        p.accepted && p.indicated && !p.failure && !p.closing && !p.completed &&
        !p.slot_index && p.ip_family==6 && p.requester_node==node &&
        local && port && s.local==local && s.node==node && s.port==port &&
        s.config.mux_id==5 && s.config.subscription==1 && s.bound==1 &&
        s.config.ip_family==6 && s.config.endpoint_type==4 && s.config.interface_number==1 &&
        s.phase==QmWdsSessionActive && s.ready && s.started && s.handle && s.handle!=UINT32_MAX &&
        s.connection==2 && !s.result && !s.failed && !s.uncertain && !s.pending &&
        !s.stop_attempted && !s.stopped && net.family==6 && (net.present&needed)==needed;
}
enum { QmQmapDone=1 };
static inline int qm_qmap_next(const uint8_t *p,size_t n,size_t *off,QmQmapFrame *f) {
    if (!p || !off || !f || n>MwRxBytes || *off>n) return -1;
    if (*off==n) return QmQmapDone;
    const auto *q=p+*off;
    const auto pkt=cim_ingress_next(q,(uint32_t)(n-*off),0);
    if (!pkt.consumed || (q[0]&0x40) || !pkt.ip_len) return -1;
    const auto *ip=q+pkt.ip_offset;
    const unsigned family=qm_ip_packet_family(ip,pkt.ip_len);
    if (!pkt.command && !family) return -1;
    *f={(unsigned)pkt.command,pkt.mux_id,ip,pkt.ip_len,family};
    *off+=pkt.consumed;
    return 0;
}
static inline size_t qm_qmap_encode(uint8_t mux,const uint8_t *ip,size_t n,uint8_t *p,size_t cap) {
    if (!mux || mux>4 || !p || !qm_ip_packet_family(ip,n) || cap>MwRxBytes) return 0;
    return cim_egress(p,(uint32_t)cap,ip,(uint32_t)n,mux,0);
}
