// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single outgoing VOICE transaction under the same serialized client that
// owns the unmodified, primary-subscription XiguaVoiceCallTable. No number
// or raw SDU is retained in this object.
#pragma once
#include "MarbleTelephony.h"

namespace marble_call {
struct Readiness {
    uint64_t binding;
    unsigned generation;
    bool subscribed,registered,voiceAvailable,rxReady=false,txReady=false;
    bool signalling() const {return binding && generation && subscribed && registered && voiceAvailable;}
    bool usable() const {return signalling() && rxReady && txReady;}
};
struct Attempt {
    enum Phase : unsigned {Idle,Dialing,Waiting,Owned,Ending,Confirming,Ended,Rejected,Uncertain};
    Phase phase;
    uint64_t binding;
    unsigned generation,started,deadline,connected,initialEpoch;
    uint16_t transaction;
    uint8_t returned;
    bool conversation,serviceTest;
    XiguaVoiceCall selected;
    bool expired(unsigned now) const {return int32_t(now-deadline)>=0;}
    bool samePeer(const Readiness &live) const {
        return binding==live.binding && generation==live.generation && live.subscribed;
    }
    static bool number(const uint8_t *s,unsigned n) {
        if (!s || n<9 || n>16 || s[0]!='+' || s[1]=='0') return false;
        for (unsigned i=1;i<n;++i) if (s[i]<'0' || s[i]>'9') return false;
        return true;
    }
    unsigned begin(const Readiness &live,const XiguaVoiceCallTable &table,int count,unsigned age,
                   uint16_t txn,unsigned now,const uint8_t *digits,unsigned len,uint8_t *out,unsigned cap) {
        if (!live.usable() || count!=0 || age>2000 || !number(digits,len)) return 0;
        return issue(live,table,txn,now,digits,len,out,cap,false);
    }
    // For this fixed service only, accept the modem's successful result-only
    // response to an immediate list query, with no conflicting indication.
    // Keep the caller's unknown count and media readiness unchanged.
    unsigned service(const Readiness &live,const XiguaVoiceCallTable &table,int count,bool resultOnly,
                     unsigned age,uint16_t txn,unsigned now,uint8_t *out,unsigned cap) {
        static constexpr uint8_t digits[]={'1','0','0','0','0'};
        if (!live.signalling() || age>2000 || (resultOnly?count!=-1:count!=0)) return 0;
        return issue(live,table,txn,now,digits,sizeof digits,out,cap,true);
    }
private:
    unsigned issue(const Readiness &live,const XiguaVoiceCallTable &table,uint16_t txn,unsigned now,
                   const uint8_t *digits,unsigned len,uint8_t *out,unsigned cap,bool serviceOnly) {
        if (phase!=Idle || !txn || !out || cap<10+len || table.overflow || table.epoch==UINT32_MAX) return 0;
        for (const auto &entry:table.calls) if (entry) return 0;
        const auto bytes=cbd_tlv(out+7,cap-7,1,digits,len);
        if (bytes!=len+3) return 0;
        binding=live.binding;generation=live.generation;started=now;deadline=now+4000;
        transaction=txn;initialEpoch=table.epoch;phase=Dialing;serviceTest=serviceOnly;
        return cbd_request(out,txn,0x20,bytes);
    }
public:
    bool response(const Readiness &live,const uint8_t *p,unsigned n,unsigned now) {
        if ((phase!=Dialing && phase!=Ending) || !p || n<7 || p[0]!=2 ||
            cbd_rd16(p+1)!=transaction || cbd_rd16(p+3)!=(phase==Dialing?0x20:0x21)) return false;
        if (!samePeer(live) || expired(now) || !mwds_unique(p,n)) {phase=Uncertain;return false;}
        const auto *result=mwds_field(p,n,2,4);
        if (!result || cbd_rd16(result)>1 || !!cbd_rd16(result)!=!!cbd_rd16(result+2)) {
            phase=Uncertain;return false;
        }
        if (cbd_rd16(result)) {
            phase=phase==Dialing?Rejected:Uncertain;return true;
        }
        uint32_t bytes=0;
        const auto *id=cbd_find(p,n,0x10,&bytes);
        if ((id && (bytes!=1 || !id[0])) || (!id && phase==Dialing)) {phase=Uncertain;return false;}
        if (phase==Dialing) {
            returned=id[0];
            if (selected.epoch && returned!=selected.id) {phase=Uncertain;return false;}
            phase=selected.epoch?Owned:Waiting;
            deadline=selected.epoch?started+18000:now+4000;
            if (conversation && int32_t(deadline-(connected+6000))>0) deadline=connected+6000;
        } else {
            if (id && id[0]!=returned) {phase=Uncertain;return false;}
            phase=Confirming;deadline=now+4000;
        }
        return true;
    }
    // Events may precede the Dial response. Require both independent ID
    // sources before enabling any End operation. Never follow a recycled ID.
    void observe(const Readiness &live,const XiguaVoiceCallTable &table,int count,unsigned now) {
        if (phase==Idle || phase>=Ended) return;
        if (!samePeer(live) || table.overflow || count<0 || count>1) {phase=Uncertain;return;}
        if (!count) {
            if (selected.epoch) phase=Ended;
            return;
        }
        XiguaVoiceCall current={};
        unsigned found=0;
        for (const auto &v:table.calls) if (v) {++found;current=xigua_voice_unpack(v);}
        if (found!=1 || !current.id || current.direction!=1 || current.sub || current.epoch<=initialEpoch ||
            (selected.epoch && (current.id!=selected.id || current.epoch!=selected.epoch)) ||
            (returned && returned!=current.id)) {phase=Uncertain;return;}
        if (xigua_voice_terminal(current.state)) {phase=Ended;return;}
        if (!selected.epoch && (phase!=Dialing && phase!=Waiting)) {phase=Uncertain;return;}
        if (phase==Dialing || phase==Waiting) {
            if (expired(now)) {phase=Uncertain;return;}
            if (phase==Waiting) {phase=Owned;deadline=started+18000;}
        }
        selected=current;
        if (current.state==3 && !conversation) {
            connected=now;conversation=true;
            if (phase==Owned && int32_t(deadline-(now+6000))>0) deadline=now+6000;
        }
    }
    unsigned finish(const Readiness &live,const XiguaVoiceCallTable &table,int count,unsigned now,
                    bool stop,uint16_t txn,uint8_t *out,unsigned cap) {
        if (phase==Idle || phase>=Ended) return 0;
        if (!samePeer(live) || (phase!=Owned && expired(now))) {phase=Uncertain;return 0;}
        if (phase!=Owned || (!stop && !expired(now) && (serviceTest?live.signalling():live.usable()))) return 0;
        if (!txn || txn==transaction || !out || cap<11) return 0;
        observe(live,table,count,now);
        if (phase!=Owned || !returned || returned!=selected.id) return 0;
        const unsigned bytes=cbd_tlv(out+7,cap-7,1,&returned,1);
        if (bytes!=4) return 0;
        transaction=txn;phase=Ending;deadline=now+4000;
        return cbd_request(out,txn,0x21,bytes);
    }
};
}
