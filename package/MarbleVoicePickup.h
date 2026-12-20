// SPDX-License-Identifier: BSD-2-Clause-Patent
// User-confirmed, primary IMS incoming call. The token is xigua's
// per-boot epoch. No address or modem call ID crosses the local ABI.
#pragma once
#include "MarbleVoiceAttempt.h"
namespace marble_call {
struct Pickup {
    enum Phase : unsigned {Idle,Ringing,Answering,Accepted,Connected,Ending,Confirming,Ended,Rejected,Uncertain};
    Phase phase;
    XiguaVoiceCall call;
    uint64_t binding;
    unsigned generation,offered,answered,connected,deadline;
    uint16_t txn;
    uint8_t last;
    bool active,ack,terminal,empty,disconnecting;
    bool peer(const Readiness &live) const {
        return binding==live.binding && generation==live.generation && live.subscribed;
    }
    static bool single(const XiguaVoiceCallTable &table,int count,XiguaVoiceCall &current) {
        if (count!=1 || table.overflow) return false;
        bool seen=false;
        for (auto v:table.calls) if (v) {
            if (seen) return false;
            current=xigua_voice_unpack(v);seen=true;
        }
        return seen && current.epoch && current.id && !current.sub && current.direction==2;
    }
    bool same(const XiguaVoiceCall &c) const {
        return c.epoch==call.epoch && c.id==call.id && c.direction==2 && !c.sub;
    }
    bool next(const Readiness &live,const XiguaVoiceCallTable &table,int count,bool indication) const {
        XiguaVoiceCall c={};
        return phase==Ended && (terminal || empty) && indication && live.signalling() &&
               single(table,count,c) && c.state==2 && c.epoch!=call.epoch;
    }
    void invalidate() {
        if (phase<=Ringing) *this={};
        else if (phase<Ended) phase=Uncertain;
    }
    void observe(const Readiness &live,const XiguaVoiceCallTable &table,int count,unsigned now,
                 bool indication) {
        if (phase>=Ended) return;
        XiguaVoiceCall c={};
        const bool valid=single(table,count,c);
        if (phase<=Ringing) {
            if (!valid || c.state!=2 || !live.signalling()) {invalidate();return;}
            if (phase==Ringing && same(c) && peer(live)) return;
            invalidate();
            // A status poll alone cannot create a new invitation.
            if (!indication) return;
            call=c;binding=live.binding;generation=live.generation;
            offered=now;last=2;phase=Ringing;
            return;
        }
        if (!peer(live)) {invalidate();return;}
        if (!count) {empty=true;phase=Ended;return;}
        if (!valid || !same(c)) {invalidate();return;}
        last=c.state;
        if (last==9) {terminal=true;phase=Ended;return;}
        if (last==8) {disconnecting=true;deadline=now+4000;return;}
        if (disconnecting || (last!=2 && last!=3) || (active && last==2)) {invalidate();return;}
        if (last==3 && !active) {
            active=true;connected=now;
            if (phase==Accepted) phase=Connected;
        }
    }
    unsigned offer() const {return phase==Ringing?call.epoch:0;}
    unsigned request(const Readiness &live,const XiguaVoiceCallTable &table,int count,
                     unsigned ticket,unsigned now,uint16_t seq,uint8_t *out,unsigned cap) {
        XiguaVoiceCall c={};
        if (!ticket || ticket!=offer() || !live.signalling() || !peer(live) || now-offered>40000 ||
            !single(table,count,c) || !same(c) || c.state!=2 || !seq || !out || cap<11) return 0;
        const auto bytes=cbd_tlv(out+7,cap-7,1,&c.id,1);
        if (bytes!=4) return 0;
        txn=seq;answered=now;deadline=now+4000;phase=Answering;
        return cbd_request(out,txn,0x22,bytes);
    }
    bool response(const Readiness &live,const uint8_t *p,unsigned n,unsigned now) {
        if ((phase!=Answering && phase!=Ending) || !p || n<7 || p[0]!=2 ||
            cbd_rd16(p+1)!=txn || cbd_rd16(p+3)!=(phase==Answering?0x22:0x21)) return false;
        if (!peer(live) || int32_t(now-deadline)>=0 || !mwds_unique(p,n)) {invalidate();return false;}
        const auto *result=mwds_field(p,n,2,4);
        if (!result || cbd_rd16(result)>1 || !!cbd_rd16(result)!=!!cbd_rd16(result+2)) {
            invalidate();return false;
        }
        if (cbd_rd16(result)) {phase=phase==Answering && !active?Rejected:Uncertain;return true;}
        uint32_t bytes=0;
        const auto *id=cbd_find(p,n,0x10,&bytes);
        if ((!id && phase==Answering) || (id && (bytes!=1 || id[0]!=call.id))) {
            invalidate();return false;
        }
        if (phase==Answering) {
            ack=true;phase=active?Connected:Accepted;
            deadline=now+4000;
        } else {phase=Confirming;deadline=now+4000;}
        return true;
    }
    unsigned poll(const Readiness &live,const XiguaVoiceCallTable &table,int count,unsigned now,
                  bool stop,uint16_t seq,uint8_t *out,unsigned cap) {
        if (phase<=Ringing || phase>=Ended) return 0;
        if (!peer(live)) {invalidate();return 0;}
        if (disconnecting || phase!=Connected) {
            if (int32_t(now-deadline)>=0) invalidate();
            return 0;
        }
        if (!stop && now-connected<22000 && live.signalling()) return 0;
        XiguaVoiceCall c={};
        if (!ack || !active || !single(table,count,c) || !same(c) || c.state!=3 ||
            !seq || seq==txn || !out || cap<11) {invalidate();return 0;}
        const auto bytes=cbd_tlv(out+7,cap-7,1,&c.id,1);
        if (bytes!=4) {invalidate();return 0;}
        txn=seq;deadline=now+4000;phase=Ending;
        return cbd_request(out,txn,0x21,bytes);
    }
};
}
