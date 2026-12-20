// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <cstring>
#include "MarbleNativeCall.h"
#include "audio/MarbleVoiceGraph.h"
#include "audio/MarbleRingback.h"
#include "coachz_bb_qmux.h"
#include "xigua/XiguaBasebandControlContext.h"
static cbq_bridge bb_qmux;
static XiguaBasebandControlContext bb_native_control={1,10000,1};
static unsigned bb_now_ms() {return 100;}
extern "C" {
volatile uint32_t native_xigua_voice_host[2][12],native_xigua_carrier[16];
volatile int32_t native_xigua_voice2[40]={1};
volatile uint64_t native_xigua_socket_cookie[2];
}
static unsigned routes[2];
static unsigned mtRoute(unsigned s) {return routes[s];}
static XiguaVoiceCallTable lines[2];
static auto &mtCallsFor(unsigned s) {return lines[s];}
static bool mtLineBusy(const XiguaVoiceCallTable &t) {
    for (auto x:t.calls) if (x && !xigua_voice_terminal(xigua_voice_unpack(x).state)) return true;
    return false;
}
static int mt[2][4];
struct Live {bool signalling() const {return true;}};
static Live mtLive(int,unsigned) {return {};}
static volatile int32_t *mtStats(unsigned) {return native_xigua_voice2;}
static void mtPublishVoice(int) {}
static void (*marble_voice_demand)(uint64_t);
#include "MarbleVoiceBindings.inc"
static void testBinding(unsigned sub) {
    cbq_init(&bb_qmux);
    bb_qmux.server[0]={9,2,0,7,21,1};
    int index=cbq_client_alloc(&bb_qmux,sub,9);
    assert(index>=0);
    unsigned slot=unsigned(index),route=0x101u*(sub+1);
    routes[sub]=route;
    native_xigua_socket_cookie[sub]=(1ull<<32)|route;
    native_xigua_carrier[3]=1u<<sub;
    cbq_result r={CBQ_TO_MODEM,11,7,21,CBQ_PORT_BASE+slot,uint8_t(sub),9,bb_qmux.client[slot].cid};
    const uint8_t bind[]={0,1,0,0x44,0,4,0,1,1,0,uint8_t(sub)};
    uint8_t reply[]={2,1,0,0x44,0,7,0,2,4,0,0,0,0,0};
    auto &b=bb_voice_bindings[slot];
    bb_voice_bind_sent(r,bind,bind);
    assert(b.state==VoiceBindingState::Pending);
    native_xigua_socket_cookie[sub]=(2ull<<32)|route;
    bb_voice_status_reply(r,7,21,reply,sizeof reply);
    assert(b.state==VoiceBindingState::Unbound);
    bb_voice_bind_sent(r,bind,bind);
    bb_voice_status_reply(r,7,21,reply,sizeof reply);
    assert(b.state==VoiceBindingState::Confirmed && b.route==route);
    uint8_t alert[]={4,1,0,0x2e,0,11,0,1,8,0,1,7,5,2,1,8,0,0};
    bb_voice_status_reply(r,7,21,alert,sizeof alert);
    assert(mvSource[sub]==slot+1 && mtLineBusy(mvHostTable));
    mvCall.operation=0x20;mvCall.sub=sub;mvEarly=123;
    routes[sub]=0;native_xigua_carrier[3]=0;native_xigua_socket_cookie[sub]=3ull<<32;
    mvPoll();
    assert(b.suspended && !b.route && !mvCall.operation && !mvEarly && !mvSource[sub] && !mtLineBusy(mvHostTable));
    routes[sub]=route;native_xigua_socket_cookie[sub]=(4ull<<32)|route;
    mvPoll();assert(b.suspended);
    native_xigua_carrier[3]=1u<<sub;mvPoll();
    assert(!b.suspended && b.route==route && !mvEarly && !mvSource[sub]);
    ++bb_qmux.generation[slot];mvPoll();
    assert(b.state==VoiceBindingState::Unbound);
    bb_voice_bind_sent(r,bind,bind);
    bb_voice_status_reply(r,7,21,reply,sizeof reply);
    assert(b.state==VoiceBindingState::Confirmed);
    ++bb_qmux.server[0].port;mvPoll();assert(b.state==VoiceBindingState::Unbound);
}
static void testLocalTone(unsigned sub) {
    auto &table=lines[sub];
    const uint32_t call[]={7|(sub<<8),5,1};
    assert(xigua_voice_calls_snapshot(table,call,1));
    mvCall.operation=0x20;mvCall.sub=sub;
    const auto word=xigua_voice_pack(mvOnly(table,sub));
    assert(word);
    for (bool ind:{true,false}) {
        uint8_t p[]={uint8_t(ind?4:2),1,0,uint8_t(ind?0x2e:0x2f),0,17,0,
            uint8_t(ind?1:0x10),8,0,1,7,5,2,1,8,0,0,uint8_t(ind?0x12:0x13),3,0,1,7,1,
            uint8_t(ind?0x14:0x18),4,0,1,7,146,0};
        mvNoteBoard(sub,p,24,1);
        assert(marble_voice_local_active(word) && !marble_voice_local_active(word^(1ull<<32)));
        p[23]=0;mvNoteBoard(sub,p,24,1);assert(!marble_voice_local_active(word));
        p[23]=1;p[22]=8;mvNoteBoard(sub,p,24,1);assert(!marble_voice_local_active(word));
        p[22]=7;p[5]=24;mvNoteBoard(sub,p,sizeof p,1);assert(!marble_voice_local_active(word));
        p[29]=149;mvNoteBoard(sub,p,sizeof p,1);assert(!marble_voice_local_active(word));
        p[28]=8;mvNoteBoard(sub,p,sizeof p,1);assert(marble_voice_local_active(word));
    }
    assert(native_xigua_end_reason[sub][0]==2 && native_xigua_end_reason[sub][1]==2);
    mvWithdraw();assert(!marble_voice_local_active(word));
    xigua_voice_calls_reset(table);
}
int main() {
    marble_voice::Ringback tone={};
    int32_t peak=0,previous=0;unsigned rises=0;
    for (unsigned i=0;i<480000;++i) {
        const int32_t value=tone.sample();
        assert(value>=-(1<<27) && value<=(1<<27));
        if (i>=96000 || !i) assert(value==0);
        if (value>peak) peak=value;
        if (previous<=0 && value>0) ++rises;
        previous=value;
    }
    assert(peak==(1<<27) && rises==450 && !tone.frame);
    testLocalTone(0);testLocalTone(1);
    puts("PASS local ringback cadence and level, UE/network handover, busy/rejected cause, wrong call and stale epoch");
    using namespace marble_voice;
    for (unsigned sub=0;sub<2;++sub) {
        testBinding(sub);
        marble_call::NativeCall c={};
        const uint8_t dial[]={0,1,0,0x20,0,4,0,1,1,0,42};
        const uint8_t ack[]={2,1,0,0x20,0,11,0,2,4,0,0,0,0,0,0x10,1,0,7};
        XiguaVoiceCall board={3,7,5,1,uint8_t(sub)},host={8,7,5,1,uint8_t(sub)};
        assert(c.request(1,0x101*(sub+1),9,12,dial,sizeof dial,0,sub));
        assert(!c.downlink(board,host,true));
        assert(c.response(9,12,ack,sizeof ack,100));
        assert(!c.downlink(board,host,false));
        for (unsigned wrong=0;wrong<5;++wrong) {
            auto h=host;
            if (!wrong) h.sub^=1;
            if (wrong==1) ++h.id;
            if (wrong==2) h.direction=2;
            if (wrong==3) h.state=9;
            if (wrong==4) h.epoch=0;
            assert(!c.downlink(board,h,true));
        }
        assert(c.downlink(board,host,true) && !c.connected);
        auto stale=host;++stale.epoch;
        assert(!c.downlink(board,stale,true));
        assert(!c.select(board,host,true) && !c.connected);
        board.state=3;
        assert(!c.downlink(board,host,true) && !c.select(board,host,true));
        host.state=3;
        assert(c.select(board,host,true) && c.connected);
        board.state=host.state=9;
        assert(!c.downlink(board,host,true) && !c.select(board,host,true) && !c.operation);
        for (bool early:{true,false}) {
            struct State { bool rx,tx,served,muted; } st={};
            auto send=[&](unsigned step,uint32_t,unsigned) {
                if (step==29) st.rx=true;
                if (step==28 || step==30 || step==32) assert(!early);
                if (step==30) st.tx=true;
                return 0;
            };
            Media m={&st,[](void *){return true;},
                [](void *ptr,bool up){auto &s=*static_cast<State *>(ptr);s.served=true;return s.rx && up==s.tx;},
                [](void *ptr){static_cast<State *>(ptr)->muted=true;},sub,early};
            Lifecycle l={};
            assert(l.run(send,true,false,&m,false,true));
            assert(st.served && st.muted && st.rx && st.tx!=early && !l.mapped && !l.registered);
        }
    }
    puts("PASS both SIMs: matching acknowledged outbound alert, DSP graph sequencing, duplex on answer, terminal and stale denial");
}
