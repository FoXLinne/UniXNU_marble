// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include "MarbleNas.h"
#include <initializer_list>
#include <cerrno>
#include <cstring>
#include <cstdint>
#include "MarbleSimSlots.h"
#include "xigua/XiguaModemUimPolicy.h"

constexpr uint32_t kRadioPort=0x4200,QCOM_QRTR_DATA=1;
static int32_t native_xigua_sim_slots[40]={1},native_xigua_uim[11]={};
static int32_t native_xigua_nas2[16]={1},native_xigua_nas_routes[2][12];
struct Peer {uint32_t node,port;};
static Peer radioPeers[4]={{},{7,21}};
static uint32_t gRemoteNode=7,gTxCount,ticks;
static uint64_t xiguaEpoch=1;
static unsigned emitted,sendError;
static uint32_t mft_ms() {return ticks;}
static int qrtrEmit(unsigned type,unsigned src,unsigned node,unsigned port,const uint8_t *p,unsigned n) {
    assert(type==1 && src==0x4205 && node==7 && port==21);
    assert(n==7 && !p[0] && marble_radio_u16(p+1) && p[3]==0x47 && !p[4] && !p[5] && !p[6]);
    ++emitted;
    return sendError;
}
extern "C" void marble_carrier_slot(uint64_t,unsigned,unsigned,uint64_t,const uint8_t *,bool) {}
#include "MarbleSimSlots.inc"

static QmStatus logical() {
    QmStatus u={};
    uint8_t raw[7+3+9+6+14+2+14+6]={2,7,0,0x2f,0,sizeof raw-7,0,0x10,sizeof raw-10,0};
    auto *p=raw+10;
    memset(p,0xff,8);
    p[0]=1; p[1]=0; p[8]=2;
    p[9]=1; p[14]=2;
    p[15]=4; p[16]=7; p[21]=2;
    p[31]=2; p[32]=7;
    p[45]=2; p[49]=3;
    assert(marble_uim_apps(raw,sizeof raw,&u));
    assert(u.card_error[1]==3);
    return u;
}
static uint8_t frame[]={
    2,1,0,0x47,0,0,0, 2,4,0,0,0,0,0,
    0x10,23,0,2, 2,0,0,0,1,0,0,0,1,2,0,0, 1,0,0,0,1,0,0,0,2,0,
    0x11,17,0,2, 1,0,0,0,2,2,0,0,0, 0,0,0,0,0,0,0,
    0x12,3,0,2,0,0
};
static void decode() {
    uint8_t req[7]={};
    assert(!msRequest(0,req,7) && !msRequest(5,req,6));
    assert(msRequest(0x8101,req,7)==7 && req[1]==1 && req[2]==0x81 && req[3]==0x47);
    frame[5]=sizeof frame-7;
    MarbleSockets s={};
    assert(msResponse(frame,sizeof frame,1,s)==0);
    assert(s.count==2 && s.slot[0].logical==1 && s.slot[1].presence==1);
    auto u=logical();
    auto c=msCards(u);
    assert(c.readyMask==1 && c.line[1].state==MsError);
    assert(msSocket(s,c,0).state==MsReady && msSocket(s,c,1).state==MsEmpty);
    u.card_state[1]=1;u.application_count[1]=1;u.application_type[1][0]=2;
    u.application_state[1][0]=2;
    assert(msCards(u).line[1].state==MsPin && !msCards(u).line[1].subscription);
    u.provisioning_index[2]=0x0100;
    s.slot[1].presence=2;
    assert(msCards(u).readyMask==1 && msSocket(s,msCards(u),1).state==MsPin);
    u.application_state[1][0]=3;assert(msCards(u).line[1].state==MsPuk);
    u.application_state[1][0]=5;assert(msCards(u).line[1].state==MsBlocked);
    u.application_state[1][0]=7;c=msCards(u);
    assert(c.readyMask==3 && msSocket(s,c,1).subscription==2);
    s.slot[0].logical=2;s.slot[1].logical=1;
    assert(msSocket(s,c,0).subscription==2 && msSocket(s,c,1).subscription==1);
    assert(msRoute(s,c,0)==0x201 && msRoute(s,c,1)==0x102 && !msRoute(s,c,2));
    u.provisioning_index[0]=0x0100;u.provisioning_index[2]=1;
    assert(msCards(u).readyMask==3 && msSocket(s,msCards(u),0).subscription==1);
    u.provisioning_index[2]=0x0100;
    assert(!msCards(u).readyMask);
    u.provisioning_index[2]=0xffff;u.card_state[0]=0;
    assert(msCards(u).readyMask==1 && msCards(u).line[1].subscription==1);
    s.slot[0].active=0;
    assert(msSocket(s,c,0).state==MsInactive);
    s.slot[0].presence=0;
    assert(msSocket(s,c,0).state==MsUnknown);
    for (unsigned n=0;n<sizeof frame;++n) {
        assert(msResponse(frame,n,1,s)<0);
        if (n>=7 && n!=40 && n!=60) {
            frame[5]=uint8_t(n-7);assert(msResponse(frame,n,1,s)<0);frame[5]=sizeof frame-7;
        }
    }
    for (const unsigned off : {15u,17u,18u,22u,26u,27u,39u,49u,64u}) {
        auto old=frame[off];frame[off]=0xff;
        assert(msResponse(frame,sizeof frame,1,s)==-1);frame[off]=old;
    }
    frame[38]=1;assert(msResponse(frame,sizeof frame,1,s)==-1);frame[38]=2;
    frame[10]=1;frame[12]=94;assert(msResponse(frame,sizeof frame,1,s)==94);
    frame[10]=0;frame[12]=0;
    assert(msResponse(frame,sizeof frame,2,s)==-2);
}
static void lifetime() {
    auto *v=native_xigua_sim_slots;
    msObserve(msCards(logical()));msPoll();
    assert(emitted==1 && ms.waiting);
    msReply(7,22,frame,sizeof frame);
    assert(ms.waiting && v[5]==1 && !v[7]);
    msReply(7,21,frame,sizeof frame);
    assert(!ms.waiting && v[7]==2 && v[10]==1 && v[11]==1 && v[26]==MsEmpty);
    assert(native_xigua_nas_routes[0][0]==0x101 && !native_xigua_nas_routes[1][0]);
    auto change=logical();change.card_state[1]=1;
    msObserve(msCards(change));
    assert(native_xigua_nas_routes[0][0]==0x101 && !native_xigua_nas_routes[1][0]);
    ticks=10000;msPoll();assert(ms.waiting);
    msReply(7,21,frame,sizeof frame);assert(ms.waiting && v[5]==2);
    ticks+=3000;msPoll();
    assert(!ms.waiting && !v[7] && v[4]==1 && v[3]==-ETIMEDOUT);
    ticks+=30000;msPoll();frame[1]=uint8_t(ms.txn);frame[27]=0xff;
    msReply(7,21,frame,sizeof frame);
    assert(v[3]==-1 && !v[7]);frame[27]=2;
    ticks+=30000;msPoll();frame[1]=uint8_t(ms.txn);
    ++xiguaEpoch;msReply(7,21,frame,sizeof frame);msPoll();
    assert(!v[7] && !v[8] && !v[9]);
    radioPeers[1].port=0;msPoll();assert(!ms.waiting && !ms.port);
    radioPeers[1].port=21;sendError=1;msPoll();assert(v[6]==1 && !ms.waiting);
    msReset();ms.txn=0xffff;sendError=0;ticks=UINT32_MAX-10;msPoll();
    assert(ms.waiting && ms.txn==1);
    ticks=20;msPoll();assert(ms.waiting);
    ticks=3000;msPoll();assert(!ms.waiting);
}
static void secondStartup() {
    msReset();
    auto u=logical();
    u.card_state[1]=1;u.application_count[1]=1;u.application_type[1][0]=2;
    u.application_state[1][0]=1;
    ms.cards=msCards(u);ms.sockets={2,{{2,1,1},{2,1,2}}};msPublish();
    assert(native_xigua_nas_starting && !native_xigua_nas_routes[1][0]);
    ms.sockets.slot[1].presence=1;msPublish();assert(!native_xigua_nas_starting);
    ms.sockets.slot[1].presence=2;
    u.application_state[1][0]=2;ms.cards=msCards(u);msPublish();
    assert(!native_xigua_nas_starting);
    u.application_state[1][0]=1;ms.cards=msCards(u);msPublish();
    u.application_state[1][0]=7;u.provisioning_index[2]=0x0100;msObserve(msCards(u));
    assert(native_xigua_nas_starting && !native_xigua_nas_routes[1][0]);
    ms.sockets.slot[1]={2,1,2};msPublish();
    assert(!native_xigua_nas_starting && native_xigua_nas_routes[1][0]==0x202);
    msReset();
}
static void personalization() {
    secondStartup();
    msReset();
    auto *v=native_xigua_uim;
    auto u=logical();
    v[0]=3;
    msSample(u);
    assert(v[0]==4 && v[2] && v[3] && !msTransition());
    ms.sockets={2,{{2,1,1},{1,1,2}}};
    msPublish();
    assert(native_xigua_nas_routes[0][0]==0x101);
    const auto cookie=native_xigua_socket_cookie[0];
    assert(uint32_t(cookie)==0x101);
    u.application_state[0][1]=4;
    msSample(u);
    assert(v[0]==5 && v[2] && !v[3] && msTransition());
    assert(!native_xigua_nas_routes[0][0] && !native_xigua_sim_slots[11]);
    u.application_state[0][1]=7;
    msSample(u);
    assert(v[2] && v[3] && !msTransition() && !native_xigua_nas_routes[0][0]);
    assert(native_xigua_socket_cookie[0]==cookie);
    u.application_state[0][1]=2;
    msSample(u);
    assert(v[2] && !v[3] && !msTransition());
    assert(!uint32_t(native_xigua_socket_cookie[0]) && native_xigua_socket_cookie[0]!=cookie);
    u.card_state[0]=0;
    msSample(u);
    assert(v[2] && !v[3] && !msTransition());
    msReset();
    assert(!v[2] && !v[3] && !native_xigua_nas_routes[0][0]);
}
static void soleSecondary() {
    int32_t d[8]={0,1,0,1},u[8]={0,1},sim[11]={0,0,0,0,1,0,0,0,1,2,7};
    uint32_t ctrl[20]={0,1,3,0,1,1,0,0,0,0,1},fs[10]={15,3,1};
    MarbleSockets sockets={2,{{1,1,1},{2,1,2}}};
    QmStatus sample={};sample.cards=2;sample.card_state[0]=2;
    sample.card_error[0]=3;sample.card_state[1]=1;
    for (auto &gw:sample.provisioning_index) gw=0xffff;
    sample.provisioning_index[2]=0x100;sample.application_count[1]=1;
    sample.application_type[1][0]=2;sample.application_state[1][0]=7;
    auto cards=msCards(sample);
    assert(msSecondaryOnly(sockets,cards,sim,true));
    assert(!msSecondaryOnly(sockets,cards,sim,false));
    sockets.slot[0].presence=0;assert(!msSecondaryOnly(sockets,cards,sim,true));
    sockets.slot[0].presence=1;sockets.slot[1].logical=1;
    assert(!msSecondaryOnly(sockets,cards,sim,true));
    sockets.slot[1].logical=2;
    cards.line[1].error=3;assert(!msSecondaryOnly(sockets,cards,sim,true));
    cards.line[1].error=0;sim[10]=2;assert(!msSecondaryOnly(sockets,cards,sim,true));
    sim[10]=7;cards.readyMask=0;assert(!msSecondaryOnly(sockets,cards,sim,true));
    assert(!marble_trial_allowed(d,u,sim,ctrl,fs,1));
    assert(marble_trial_allowed(d,u,sim,ctrl,fs,1,true));
    assert(!marble_trial_allowed(d,u,sim,ctrl,fs,0,true));
    sim[10]=2;assert(!marble_trial_allowed(d,u,sim,ctrl,fs,1,true));
    sim[10]=7;sim[4]=0;assert(!marble_trial_allowed(d,u,sim,ctrl,fs,1,true));
    sim[4]=1;ctrl[11]=1;assert(!marble_trial_allowed(d,u,sim,ctrl,fs,1,true));
}
int main() {
    decode();lifetime();personalization();soleSecondary();
    puts("PASS slot decoding, refresh continuity, sole secondary WAN and online gates, PIN and missing NAS refusal");
}
