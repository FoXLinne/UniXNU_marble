// SPDX-License-Identifier: BSD-2-Clause-Patent
#if defined(MARBLE_VOICE_DIAGNOSTICS) && MARBLE_VOICE_DIAGNOSTICS
// Diagnostic state is compiled for offline verification only. The iOS 27
// service never registers either manual request handler.
using VoiceTry=marble_call::Attempt;
static struct {
    VoiceTry call;
    XiguaVoiceCallTable table;
    unsigned checked,next,events,malformed,queryDeadline;
    uint16_t query;
    int count;
    bool verified,resultOnly,blocked;
} mtTest;
using MarbleVoiceReadiness=marble_call::Readiness;
#else
// Only CommCenter may originate, answer or end a call.
struct MarbleVoiceReadiness {
    uint64_t binding;
    unsigned generation;
    bool subscribed, registered, voiceAvailable;
    bool signalling() const {
        return binding && generation && subscribed && registered && voiceAvailable;
    }
};
#endif
extern "C" { extern volatile int32_t native_xigua_ims2[36]; }
static MarbleVoiceReadiness mtLive(const MarbleTelClient &c,unsigned sub=0) {
    const auto *v=mtStats(sub),*b=sub?native_xigua_ims2:native_xigua_ims;
    return {c.epoch,c.generation,c.allocated && c.bound && c.kind==MTCalls &&
              v[38] && !v[37] && !v[9],
            v[15]==2 && !v[11] && b[15]==int(sub+1) && b[16]==2 && b[23] && b[29]==int(5+sub) &&
              (!sub || (b[0] && c.route==0x202 && b[7] && !b[8])) &&
              !b[26] && !b[34] && !b[35],
            v[18]==2 && v[21]==1};
}
// A packet-only NR domain can still carry ordinary calls. Only expose
// that capability while the same line has fresh cellular IMS voice service.
static bool mtCellularVoice(unsigned sub,unsigned now) {
    const auto &ims=mt[sub][0],&voice=mt[sub][2];
    const auto route=mtRoute(sub);
    return route && ims.route==route && voice.route==route &&
        ims.epoch==bb_native_control.epoch && voice.epoch==ims.epoch &&
        mtOwns(ims,mtQueries[MTAReg].service) && ims.bound &&
        mtOwns(voice,mtQueries[MTCalls].service) && mtStats(sub)[19]==1 &&
        int32_t(now-ims.next)<15000 && mtLive(voice,sub).signalling();
}
#if defined(MARBLE_VOICE_DIAGNOSTICS) && MARBLE_VOICE_DIAGNOSTICS
static void mtTestRecord(unsigned now) {
    const auto &a=mtTest.call;
    auto *d=native_xigua_dial;
    d[2]=a.phase;d[9]=a.returned!=0;d[10]=a.conversation && a.returned && a.returned==a.selected.id;
    if (d[10]) d[15]=a.connected-a.started;
    if (d[6] && !d[17] && a.phase>=VoiceTry::Ended) d[17]=now-a.started;
    if (d[10] && a.phase==VoiceTry::Ended && !d[16]) d[16]=now-a.connected;
}
static void mtTestAbort(unsigned why,unsigned now) {
    auto &t=mtTest;
    t.blocked=true;t.query=0;
    if (!native_xigua_dial[4]) native_xigua_dial[4]=why;
    if (t.call.phase>VoiceTry::Idle && t.call.phase<VoiceTry::Ended) t.call.phase=VoiceTry::Uncertain;
    mtTestRecord(now);
}
static void mtTestLost(unsigned now) {
    auto &a=mtTest.call;
    if (a.phase<VoiceTry::Ended && (mtTest.query || mtTest.verified || a.phase!=VoiceTry::Idle))
        mtTestAbort(ESTALE,now);
}
// mtCalls has already checked the SDU, list length, state and direction.
// The first report can still have an unspecified mode or ordinary voice type.
// Keep that evidence private to the single outgoing transaction. Only xigua's
// stricter IMS subset is ever exported for an audio handoff.
static void mtTestList(const MarbleTelClient &c,const uint8_t *p,unsigned n,int count,unsigned now) {
    auto &t=mtTest;
    auto &a=t.call;
    if (a.phase==VoiceTry::Idle || a.phase>VoiceTry::Ended) return;
    auto *d=native_xigua_dial;
    if (count<0 || count>1) {if (a.phase<VoiceTry::Ended) mtTestAbort(EBUSY,now);return;}
    uint32_t record[3]={};
    if (count) {
        auto *field=mwds_field(p,n,p[0]==4?1:0x10,8);
        if (!field || field[0]!=1) return;
        const auto *r=field+1;
        if (r[3]!=1 || (r[2]!=0 && r[2]!=2) || r[4]>8 || r[5]) {
            if (a.phase<VoiceTry::Ended) mtTestAbort(EPROTO,now);
            return;
        }
        if (a.phase==VoiceTry::Ended && (!a.returned || r[0]!=a.returned || !xigua_voice_terminal(r[1]))) return;
        record[0]=r[0];record[1]=r[1];record[2]=r[3];
        d[11]=d[11]|(1u<<r[1]);d[12]=d[12]|(1u<<r[4]);d[13]=d[13]|(1u<<r[2]);d[14]=r[1];
    } else if (a.selected.epoch) d[19]=1;
    if (a.phase==VoiceTry::Ended) return;
    if (!xigua_voice_calls_snapshot(t.table,record,unsigned(count))) {mtTestAbort(EPROTO,now);return;}
    t.count=count;
    a.observe(mtLive(c),t.table,t.count,now);
    mtTestRecord(now);
}
static bool mtTestResponse(MarbleTelClient &c,const uint8_t *p,unsigned n,unsigned now) {
    auto &t=mtTest;
    auto &a=t.call;
    auto *d=native_xigua_dial;
    if (p[0]!=2 || !d[0] || !__atomic_load_n(d+1,__ATOMIC_ACQUIRE)) return false;
    const uint16_t op=cbd_rd16(p+3),txn=cbd_rd16(p+1);
    if (op==0x20 || op==0x21) {
        if (txn!=a.transaction || !txn) return true;
        const auto *result=mwds_unique(p,n)?mwds_field(p,n,2,4):nullptr;
        if (result) d[op==0x20?7:18]=1u+cbd_rd16(result+2);
        if (a.phase<VoiceTry::Ended && !a.response(mtLive(c),p,n,now)) mtTestAbort(EPROTO,now);
        mtTestRecord(now);
        return true;
    }
    if (!t.query || txn!=t.query || op!=0x2f) return false;
    t.query=0;
    const bool before=a.phase==VoiceTry::Idle;
    const int rc=mtResponse(MTCalls,false,txn,p,n);
    if (rc || int32_t(now-t.queryDeadline)>=0) {
        if (before) mtTestAbort(rc?unsigned(rc<0?-rc:rc):ETIMEDOUT,now);
        return true;
    }
    int count=-1,state=-1,mode=-1;
    const int parsed=mtCalls(p,n,mtTable,count,state,mode);
    if (!parsed) {
        auto *v=native_xigua_voice;
        v[24]=count;v[25]=state;v[26]=mode;
        mtTestList(c,p,n,count,now);
        mtPublishVoice(count);
    }
    if (!before) return true;
    t.resultOnly=parsed==ENODATA && n==14;
    if ((!t.resultOnly && parsed) || count>0) {mtTestAbort(count>0?EBUSY:EPROTO,now);return true;}
    t.count=count;t.checked=now;t.verified=true;d[5]=t.resultOnly?2u:1u;
    return true;
}
static bool mtTestPoll(MarbleTelClient &c,unsigned now) {
    auto *d=native_xigua_dial;
    if (!d[0] || !__atomic_load_n(d+1,__ATOMIC_ACQUIRE)) return false;
    auto &t=mtTest;
    auto &a=t.call;
    if (t.blocked || a.phase>=VoiceTry::Ended) return false;
    const bool stop=__atomic_load_n(d+3,__ATOMIC_ACQUIRE);
    const auto live=mtLive(c);
    const bool before=a.phase==VoiceTry::Idle;
    const auto *e=native_xigua_voice_events;
    uint8_t request[24]={};
    if (before) {
        if (stop || now-d[20]>3500 || d[21]!=unsigned(native_xigua_service[2]) ||
            d[22]!=uint32_t(marble_system_sleep[2]) || !native_xigua_service[1] ||
            !live.signalling() || native_xigua_voice[24]>0 || !bb_cellular_has_time(now,30000) ||
            c.txn>UINT16_MAX-40 || ((t.query || t.verified) && (e[0]!=t.events || e[10]!=t.malformed))) {
            mtTestAbort(stop?ECANCELED:EBUSY,now);return true;
        }
        if (t.verified) {
            const unsigned bytes=a.service(live,t.table,t.count,t.resultOnly,now-t.checked,
                                           ++c.txn,now,request,sizeof request);
            if (!bytes || !bb_queue_tx(CBQ_PORT_BASE+c.slot,c.node,c.port,request,bytes)) {
                mtTestAbort(bytes?ENOSPC:EPROTO,now);return true;
            }
            d[6]=1;t.next=now+350;mtTestRecord(now);return true;
        }
    } else {
        const unsigned bytes=a.finish(live,t.table,t.count,now,stop,uint16_t(c.txn+1),request,sizeof request);
        if (bytes) {
            ++c.txn;
            if (!bb_queue_tx(CBQ_PORT_BASE+c.slot,c.node,c.port,request,bytes)) mtTestAbort(ENOSPC,now);
            else d[8]=1;
        }
        mtTestRecord(now);
        if (bytes || a.phase>=VoiceTry::Ended || a.phase==VoiceTry::Dialing || a.phase==VoiceTry::Ending) return true;
    }
    if (t.query) {
        if (int32_t(now-t.queryDeadline)<0) return true;
        t.query=0;
        if (before) {mtTestAbort(ETIMEDOUT,now);return true;}
    }
    if (!before && int32_t(now-t.next)<0) return true;
    if (before) {t.events=e[0];t.malformed=e[10];}
    const unsigned bytes=mtRequest(MTCalls,false,++c.txn,request,sizeof request);
    if (bytes && bb_queue_tx(CBQ_PORT_BASE+c.slot,c.node,c.port,request,bytes)) {
        t.query=c.txn;t.queryDeadline=now+1200;d[23]=d[23]+1;
    } else if (before) mtTestAbort(ENOSPC,now);
    t.next=now+(a.phase==VoiceTry::Owned?1500:650);
    return true;
}
#endif
