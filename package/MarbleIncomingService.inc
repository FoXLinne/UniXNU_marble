// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in MarbleTelephony.inc. Only the serialized VOICE owner sends
// commands, and only after an explicit operation on an already offered epoch.
using VoicePickup=marble_call::Pickup;
extern "C" bool marble_pickup_retire(uint32_t);
static VoicePickup mtPickup;
static void mtIncomingRecord(unsigned now) {
    auto *p=native_xigua_pickup;
    auto &a=mtPickup;
    if (!p[0]) return;
    p[4]=a.phase;p[7]=a.last;p[10]=a.active;p[13]=a.terminal;p[14]=a.offered;
    p[19]=a.ack;p[21]=a.empty;
    if (a.active && a.phase==VoicePickup::Ended && !p[18]) p[18]=now-a.connected;
    if (a.phase==VoicePickup::Uncertain && !p[5]) p[5]=EPROTO;
    __atomic_store_n(p+1,a.offer(),__ATOMIC_RELEASE);
    // The audio side may open the microphone only for an acknowledged
    // incoming test, never for an unsolicited modem state on its own.
    const auto active=(a.phase==VoicePickup::Connected && a.active && a.ack && !a.disconnecting)?a.call.epoch:0;
    const auto previous=__atomic_exchange_n(p+22,active,__ATOMIC_ACQ_REL);
    if (previous && !active) mtPublishVoice(0);
}
static void mtIncomingInvalid(unsigned now) {
    auto *p=native_xigua_pickup;
    if (!p[0]) return;
    if (mtPickup.phase>VoicePickup::Ringing && mtPickup.phase<VoicePickup::Ended) p[20]=1;
    mtPickup.invalidate();mtIncomingRecord(now);
}
static void mtIncomingList(const MarbleTelClient &c,int count,unsigned now,bool indication) {
    auto *p=native_xigua_pickup;
    if (!p[0]) return;
    if (mtPickup.next(mtLive(c),mtTable,count,indication) && marble_pickup_retire(mtPickup.call.epoch))
        mtPickup={};
    p[6]=p[6]+1;
    mtPickup.observe(mtLive(c),mtTable,count,now,indication);
    if (mtPickup.phase>=VoicePickup::Answering && mtPickup.last<=9)
        p[23]=p[23]|(1u<<mtPickup.last);
    mtIncomingRecord(now);
}
static bool mtIncomingResponse(const MarbleTelClient &c,const uint8_t *buf,unsigned n,unsigned now) {
    auto *p=native_xigua_pickup;
    if (!p[0] || !__atomic_load_n(p+2,__ATOMIC_ACQUIRE) || buf[0]!=2) return false;
    auto &a=mtPickup;
    const unsigned op=cbd_rd16(buf+3);
    if (op!=0x22 && op!=0x21) return false;
    if (cbd_rd16(buf+1)!=a.txn || !a.txn) return true;
    const auto *result=mwds_unique(buf,n)?mwds_field(buf,n,2,4):nullptr;
    if (result) p[op==0x22?9:12]=1u+cbd_rd16(result+2);
    if (a.phase<VoicePickup::Ended && !a.response(mtLive(c),buf,n,now)) mtIncomingInvalid(now);
    mtIncomingRecord(now);
    mtPublishVoice(native_xigua_voice[24]);
    return true;
}
static bool mtIncomingPoll(MarbleTelClient &c,unsigned now) {
    auto *p=native_xigua_pickup;
    if (!p[0]) return false;
    const unsigned ticket=__atomic_load_n(p+2,__ATOMIC_ACQUIRE);
    auto &a=mtPickup;
    if (!ticket) {
        if (a.phase==VoicePickup::Ringing && now-a.offered>40000) mtIncomingInvalid(now);
        return false;
    }
    if (p[5] || a.phase>=VoicePickup::Ended) return false;
    const auto live=mtLive(c);
    const auto stop=__atomic_load_n(p+3,__ATOMIC_ACQUIRE);
    const int count=native_xigua_voice[24];
    const uint16_t seq=uint16_t(c.txn+1);
    uint8_t req[16]={};
    unsigned bytes=0;
    const bool first=!p[8];
    if (first) {
        if (stop || now-p[15]>3500 || p[16]!=uint32_t(native_xigua_service[2]) ||
            p[17]!=uint32_t(marble_system_sleep[2]) || !native_xigua_service[1] ||
            !bb_cellular_has_time(now,30000) || c.txn>UINT16_MAX-3 ||
            __atomic_load_n(native_xigua_dial+1,__ATOMIC_ACQUIRE)) {
            p[5]=stop?ECANCELED:ESTALE;mtIncomingInvalid(now);return true;
        }
        bytes=a.request(live,mtTable,count,ticket,now,seq,req,sizeof req);
        if (!bytes) {p[5]=EBUSY;mtIncomingInvalid(now);return true;}
    } else {
        bytes=a.poll(live,mtTable,count,now,stop,seq,req,sizeof req);
    }
    if (bytes) {
        c.txn=seq;
        if (!bb_queue_tx(CBQ_PORT_BASE+c.slot,c.node,c.port,req,bytes)) {
            p[5]=ENOSPC;mtIncomingInvalid(now);return true;
        }
        p[first?8:11]=1;
    }
    mtIncomingRecord(now);
    // Do not interleave a new list request with Answer or End. The
    // subscribed, full 0x2e snapshots remain authoritative during this call.
    return bytes || (a.phase>VoicePickup::Ringing && a.phase<VoicePickup::Ended);
}
