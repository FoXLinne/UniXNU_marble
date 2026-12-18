// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile against the exact private build copy prepared for the device.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <vector>
#include "MarbleDataPort.h"
#include "coachz_bb_qmux.h"
#include "MarbleHostFrames.h"
#include "MarbleNasDelivery.h"
#include "xigua/XiguaBasebandControlContext.h"
extern "C" {
volatile uint32_t native_xigua_nas_starting,native_xigua_carrier[16];
volatile uint64_t native_xigua_socket_cookie[2],native_xigua_confirmed_empty[2];
volatile int32_t native_xigua_nas[16]={1},native_xigua_nas2[16]={1};
volatile int32_t native_xigua_voice[40]={1},native_xigua_voice2[40]={1},native_xigua_nas_routes[2][12];
}
static XiguaBasebandControlContext bb_native_control={1,2592000000u,1};
static cbq_bridge bb_qmux;
enum {CBH_QMUX1=4,CBH_QMUX2=5};
static uint8_t bb_out[65536];
static uint32_t tick=100;
static unsigned bb_now_ms() { return tick; }
struct Message {
    unsigned port;
    std::vector<uint8_t> sdu;
};
static std::vector<Message> pending,delivered;
static bool bb_queue_tx(unsigned local,unsigned node,unsigned port,const uint8_t *sdu,unsigned n) {
    assert(node==7 && port==21 && n>=7);
    pending.push_back({local,{sdu,sdu+n}});
    return true;
}
static void bb_push(unsigned ch,const uint8_t *p,unsigned n) {
    assert(marbleHostFrame(p,n));
    assert(cbq_rd16(p+1)+1u==n && cbq_rd16(p+CBQ_HDR+5)+CBQ_HDR+CBQ_SDU_HDR==n);
    delivered.push_back({ch,{p,p+n}});
}
static bool rejectAllocation=true;
static void *IOMallocData(size_t n) {
    alignas(16) static unsigned char memory[32*1024];
    assert(n<=sizeof memory);
    if (rejectAllocation) return nullptr;
    memset(memory,0xa5,sizeof memory);
    return memory;
}
static bool cellularVoice[2];
static bool mtCellularVoice(unsigned sub,unsigned) { return cellularVoice[sub]; }
#define printf(...) ((void)0)
#include "MarbleNasBridge.inc"
#undef printf
static cbq_result client(unsigned sub) {
    const int slot=cbq_client_alloc(&bb_qmux,sub,3);
    assert(slot>=0);
    return {CBQ_TO_MODEM,0,7,21,CBQ_PORT_BASE+unsigned(slot),uint8_t(sub),3,bb_qmux.client[slot].cid};
}
static void host(cbq_result r,unsigned message,std::vector<uint8_t> tlvs) {
    uint8_t sdu[64]={0,0x31,0,uint8_t(message),0,uint8_t(tlvs.size()),0};
    assert(sizeof sdu>=tlvs.size()+7);
    if (!tlvs.empty()) memcpy(sdu+7,tlvs.data(),tlvs.size());
    r.len=7+unsigned(tlvs.size());
    assert(marbleNasHost(r,sdu));
}
static Message take(unsigned sub,unsigned msg) {
    const auto &o=bb_nas_state.owners[sub];
    for (auto it=pending.begin();it!=pending.end();++it) {
        if (it->port!=o.client.local_port || it->sdu[3]!=msg) continue;
        const auto m=*it;pending.erase(it);
        return m;
    }
    assert(false);return {};
}
static void reply(const Message &m,std::vector<uint8_t> tlvs={},unsigned error=0,unsigned peer=21) {
    const auto &q=m.sdu;
    uint8_t sdu[256]={2,q[1],q[2],q[3],0,uint8_t(7+tlvs.size()),0,2,4,0,
                      uint8_t(!!error),0,uint8_t(error),0};
    if (!tlvs.empty()) memcpy(sdu+14,tlvs.data(),tlvs.size());
    cbq_result r={CBQ_TO_HOST,0,0,0,m.port,CBQ_INTERNAL,3,0};
    assert(bb_nas_state_reply(r,7,peer,sdu,unsigned(14+tlvs.size())));
}
static void setup(unsigned sub) {
    const auto bind=take(sub,QmNasBind);
    assert(bind.sdu.size()==11 && bind.sdu[10]==sub);
    reply(bind,{},0,22);
    assert(!bb_nas_state.owners[sub].client.bound);
    reply(bind);marbleNasPoll();
    const auto reg=take(sub,3);
    assert(reg.sdu.size()==23);
    if (sub) {
        reply(reg,{},94);marbleNasPoll();
        const auto retry=take(sub,3);
        assert(retry.sdu.size()==19);reply(retry);
    } else reply(reg);
    marbleNasPoll();
    auto sys=take(sub,0x4d);
    std::vector<uint8_t> fields={0x14,3,0,2,2,0,0x19,29,0};
    fields.resize(38);
    fields[9]=1;fields[10]=2;fields[28]=1;
    memcpy(fields.data()+29,sub?"00102\xff":"00101\xff",6);
    reply(sys,fields);marbleNasPoll();
    const auto sig=take(sub,0x4f);
    reply(sig,{0x14,6,0,0,0,uint8_t(-80-int(sub)*20),255,0,0});
    marbleNasPoll();
    const auto name=take(sub,0x44);
    assert(name.sdu.size()==26 && name.sdu[12]==sub+1);
    reply(name,{0x10,11,0,0,1,uint8_t('A'+sub),0,0,0,0,0,0,0,0});
    marbleNasPoll();
    assert(mnStats(sub)[3] && mnStats(sub)[9] && mnStats(sub)[14]);
    assert(mnStats(sub)[10]==-80-int(sub)*20 && !mnStats(sub)[11]);
}
int main() {
    uint8_t control[32]={};
    const unsigned n=cbq_ctl_answer(control,sizeof control,1,CBQ_CTL_SYNC,0,nullptr,0);
    assert(marbleHostFrame(control,n));
    assert(!marbleHostFrame(nullptr,n) && !marbleHostFrame(control,n-1));
    control[1]--;assert(!marbleHostFrame(control,n-1));
    control[1]++;control[3]=0;assert(!marbleHostFrame(control,n));
    {
        uint32_t output[20]={};
        uint8_t f[CBQ_HDR+19]={};
        cbq_frame_header(f,19,3,1);
        const uint8_t nr[]={4,1,0,0x51,0,12,0,0x17,4,0,0xaf,0xff,80,0,0x18,2,0,0xf5,0xff};
        memcpy(f+CBQ_HDR,nr,sizeof nr);
        marbleNasDelivery(f,sizeof f,output);
        assert(output[1]==1 && !output[0] && !output[5] && output[6]==1);
        assert(int32_t(output[7])==-81 && output[8]==80 && int32_t(output[10])==-11);
        f[CBQ_HDR+8]=22;
        marbleNasDelivery(f,sizeof f,output);
        assert(output[11]==1 && output[1]==1);
        f[4]=9;marbleNasDelivery(f,sizeof f,output);
        assert(output[11]==1 && output[1]==1);
    }
    cbq_init(&bb_qmux);
    assert(!mnAllocate());
    marbleNasPoll();
    marbleNasServiceGone(3,7,21);
    assert(pending.empty());
    rejectAllocation=false;
    assert(mnAllocate() && bb_nas_state.relay_serial==kNasRelayBase);
    bb_nas_state.relay_serial++;
    assert(mnAllocate() && bb_nas_state.relay_serial==kNasRelayBase+1);
    bb_qmux.server[0]={3,1,0,7,21,1};
    marbleNasPoll();assert(pending.empty());
    native_xigua_nas_routes[0][0]=0x101;marbleNasPoll();
    assert(pending.size()==1);setup(0);assert(pending.empty());
    auto h0=client(0),h1=client(1);
    host(h1,0x45,{1,1,0,1});
    assert(cbd_error(delivered.back().sdu.data()+CBQ_HDR,14)==74);
    host(h1,0x4f,{});host(h1,3,{0x19,1,0,1});
    assert(delivered.size()==3 && native_xigua_signal_ui[7]==2 && pending.empty());
    for (const auto &f:delivered) assert(cbd_error(f.sdu.data()+CBQ_HDR,14)==74);
    assert(!bb_nas_state.hosts[h1.local_port-CBQ_PORT_BASE].signal_client);
    const auto &empty=native_xigua_signal_routes[1];
    const auto &primary=native_xigua_signal_routes[0];
    assert(empty[0]==1 && empty[1]==1 && empty[4]==1 && empty[9]==1 && !empty[7]);
    assert(!primary[0] && !primary[1] && !primary[4] && !primary[9]);
    host(h0,3,{0xff,1,0,1});
    assert(primary[5]==1 && !primary[6] && !primary[7]);
    host(h0,0x4f,{});
    assert(bb_nas_state.hosts[h0.local_port-CBQ_PORT_BASE].signal_client);
    assert(native_xigua_signal_ui[2]==1 && !native_xigua_signal_ui[3]);
    host(h0,3,{0x19,1,0,0});
    assert(!bb_nas_state.hosts[h0.local_port-CBQ_PORT_BASE].signal_client);
    assert(primary[0]==1 && !primary[1] && !primary[2] && primary[8]==1);
    delivered.clear();
    native_xigua_nas_starting=1;
    host(h1,0x45,{1,1,0,1});host(h1,0x45,{1,1,0,1});
    assert(delivered.empty() && bb_nas_state.waitingCount==1);
    tick+=kNasReadTimeout;marbleNasPoll();
    assert(!bb_nas_state.waitingCount && delivered.size()==1 && cbd_error(delivered.back().sdu.data()+CBQ_HDR,14)==74);
    delivered.clear();host(h1,0x45,{1,1,0,1});
    native_xigua_nas_starting=0;marbleNasPoll();
    assert(!bb_nas_state.waitingCount && delivered.size()==1 && cbd_error(delivered.back().sdu.data()+CBQ_HDR,14)==74);
    delivered.clear();native_xigua_nas_starting=1;host(h1,0x45,{1,1,0,1});
    ++bb_qmux.generation[h1.local_port-CBQ_PORT_BASE];marbleNasPoll();
    assert(!bb_nas_state.waitingCount && delivered.empty());
    host(h1,0x45,{1,1,0,1});assert(bb_nas_state.waitingCount==1);
    native_xigua_nas_routes[1][0]=0x202;marbleNasPoll();
    assert(pending.size()==1);setup(1);
    assert(!bb_nas_state.waitingCount && delivered.size()==1 && !cbd_error(delivered[0].sdu.data()+CBQ_HDR,14));
    assert(native_xigua_nas_wait[1]==1 && native_xigua_nas_wait[2]==2 && native_xigua_nas_wait[3]==1);
    assert(bb_nas_state.hosts[h1.local_port-CBQ_PORT_BASE].explicit_bind);
    for (unsigned sub=0;sub<2;++sub) {
        const auto &h=sub?h1:h0;
        delivered.clear();
        host(h,0x45,{1,1,0,uint8_t(sub)});
        assert(delivered.size()==1 && !cbd_error(delivered.back().sdu.data()+CBQ_HDR,14));
        host(h,3,{0x19,1,0,1,0x1e,1,0,1});
        assert(delivered.size()==4);
        for (const auto &f:delivered) assert(f.port==CBH_QMUX1+sub);
        assert(delivered[2].sdu[CBQ_HDR+3]==0x51 && delivered[3].sdu[CBQ_HDR+3]==0x40);
        assert(delivered[2].sdu[CBQ_HDR+12]==uint8_t(-80-int(sub)*20));
        assert(delivered[3].sdu.back()==uint8_t('A'+sub));
        for (auto &m:delivered) mnQueued(sub,m.sdu.data(),unsigned(m.sdu.size()));
        assert(native_xigua_nas_delivery[sub][2]==1 && native_xigua_nas_delivery[sub][3]==1);
        marbleNasPoll();assert(delivered.size()==4);
        host(h,0x4f,{});
        assert(delivered.size()==5 && delivered.back().sdu[CBQ_HDR+1]==0x31);
    }
    // Simulate the Apple client staying open after an empty-slot bind.
    // A real, newly published owner may deliver fresh events but must
    // never replay the rejected transaction or leak the sibling's signal.
    for (unsigned sub=0;sub<2;++sub) {
        auto a=client(sub),other=client(sub),cancel=client(sub);
        const unsigned i=a.local_port-CBQ_PORT_BASE,j=other.local_port-CBQ_PORT_BASE;
        const unsigned k=cancel.local_port-CBQ_PORT_BASE;
        auto &owner=bb_nas_state.owners[sub];
        const unsigned route=mnRoute(sub);
        native_xigua_nas_routes[sub][0]=0;native_xigua_socket_cookie[sub]=0;
        native_xigua_nas_starting=0;
        for (const auto &c:{a,other,cancel}) {
            host(c,QmNasBind,{1,1,0,uint8_t(sub)});
            host(c,3,{0x19,1,0,1});
            assert(cbd_error(delivered.back().sdu.data()+CBQ_HDR,14)==74);
        }
        host(cancel,3,{0x19,1,0,0});
        ++bb_qmux.generation[j];
        delivered.clear();
        native_xigua_nas_routes[sub][0]=route;
        native_xigua_socket_cookie[sub]=(3ull<<32)|route;
        native_xigua_carrier[3]=1u<<(sub^1);mnResumeEvents();
        assert(mnBindUnavailable[i] && !mnInterest[j].epoch);
        native_xigua_carrier[3]=3;owner.registered=false;mnResumeEvents();
        assert(mnBindUnavailable[i]);owner.registered=true;
        mnResumeEvents();assert(delivered.empty());
        assert(!mnBindUnavailable[i] && mnBindUnavailable[j] && mnBindUnavailable[k]);
        assert(!bb_nas_state.hosts[i].explicit_bind && bb_nas_state.hosts[i].signal_client);
        bb_nas_ack_consumers();
        assert(delivered.size()==1 && delivered[0].port==CBH_QMUX1+sub);
        const auto *f=delivered[0].sdu.data();
        assert(f[5]==a.cid && f[CBQ_HDR]==4 && f[CBQ_HDR+3]==0x51 &&
               f[CBQ_HDR+12]==uint8_t(-80-int(sub)*20));
        mnResumeEvents();bb_nas_ack_consumers();assert(delivered.size()==1);
        for (unsigned x:{i,j,k}) {
            cbq_client_free(&bb_qmux,x);
            assert(cbq_next_release(&bb_qmux)==CBQ_PORT_BASE+x);
        }
        native_xigua_carrier[3]=0;native_xigua_socket_cookie[sub]=0;
        delivered.clear();
    }
    puts("PASS empty socket NAS event recovery, real signal only, no duplicate replies, cancellation and client reuse");
    // A System Info reply may synchronously publish an IMS preference
    // indication. Both messages must retain their original header and body.
    for (unsigned sub=0;sub<2;++sub) {
        const auto &h=sub?h1:h0;
        host(h,3,{XIGUA_NAS_REG_IMS_PREF_TLV,1,0,1});
        delivered.clear();
        host(h,QmNasSystemInfo,{});
        const auto sys=take(sub,QmNasSystemInfo);
        std::vector<uint8_t> fields={0x14,3,0,2,2,0,0x19,29,0};
        fields.resize(38);
        fields[9]=1;fields[10]=2;fields[28]=1;
        memcpy(fields.data()+29,sub?"00102\xff":"00101\xff",6);
        reply(sys,fields);
        assert(delivered.size()==2);
        unsigned answers=0,notifications=0;
        for (const auto &frame:delivered) {
            const auto *sdu=frame.sdu.data()+CBQ_HDR;
            assert(frame.port==CBH_QMUX1+sub && frame.sdu[5]==h.cid);
            if (sdu[0]==CBQ_QMI_RESPONSE) {
                ++answers;
                assert(cbd_rd16(sdu+1)==0x31 && cbd_rd16(sdu+3)==QmNasSystemInfo);
                assert(frame.sdu.size()==CBQ_HDR+14+fields.size() && !memcmp(sdu+14,fields.data(),fields.size()));
            } else {
                ++notifications;
                assert(sdu[0]==CBQ_QMI_INDICATION && cbd_rd16(sdu+3)==XIGUA_NAS_IMS_PREF_IND);
            }
        }
        assert(answers==1 && notifications==1);
    }
    for (unsigned sub=0;sub<2;++sub) {
        const auto &h=sub?h1:h0;
        delivered.clear();
        std::vector<uint8_t> event={1,4,0,0,0,0,0,0x10,8,0,1,0,0,0,0,0,0,0};
        host(h,0xa1,event);assert(delivered.empty());
        const auto q=take(sub,0xa1);
        assert(!memcmp(q.sdu.data()+7,event.data(),event.size()));
        reply(q,{},sub?94:0);
        assert(delivered.size()==1 && delivered[0].sdu[5]==h.cid);
        assert(cbd_error(delivered[0].sdu.data()+CBQ_HDR,14)==(sub?94:0));
        event[10]=8;host(h,0xa1,event);
        assert(delivered.size()==2 && cbd_error(delivered[1].sdu.data()+CBQ_HDR,14));
        assert(native_xigua_call_nas[sub][0]==1);
    }
    puts("PASS NAS call progress per bound client, preserves modem errors, excludes emergency calls");
    // Both 0x4d responses and 0x4e notifications use the owning SIM.
    // No service, no VoPS or no current voice registration stays PS-only.
    for (unsigned sub=0;sub<2;++sub) {
        auto h=sub?h1:h0;
        native_xigua_socket_cookie[sub]=(3ull<<32)|mnRoute(sub);
        // SM7475 NR SA reports 2/0. Also retain coverage of 2/2 replies.
        for (uint8_t second:{0,2}) for (bool ind:{false,true}) {
            uint8_t frame[CBQ_HDR+64]={};
            auto *p=frame+CBQ_HDR;
            p[0]=ind?4:2;p[3]=ind?0x4e:0x4d;
            const unsigned off=ind?0x4c:0x4a;
            unsigned n=7;
            const uint8_t result[]={0,0,0,0},status[]={2,second,0},info[29]={1,2,1,2},vops[]={1};
            if (!ind) n+=cbd_tlv(p+n,64-n,2,result,4);
            const unsigned service=n+3;
            n+=cbd_tlv(p+n,64-n,off,status,3);
            const unsigned domain=n+3;
            n+=cbd_tlv(p+n,64-n,off+1,info,sizeof info);
            n+=cbd_tlv(p+n,64-n,off+14,vops,1);
            cbq_wr16(p+5,n-7);cbq_frame_header(frame,n,3,h.cid);
            if (ind) assert(xigua_nas_control_indication_valid(p,n));
            cellularVoice[sub]=false;cellularVoice[1-sub]=true;
            mnQueued(sub,frame,n+CBQ_HDR);
            assert(!memcmp(p+domain,info,4));
            cellularVoice[sub]=true;p[service]=1;
            mnQueued(sub,frame,n+CBQ_HDR);assert(!memcmp(p+domain,info,4));
            p[service]=2;p[n-1]=0;
            mnQueued(sub,frame,n+CBQ_HDR);assert(!memcmp(p+domain,info,4));
            p[n-1]=1;
            mnQueued(sub,frame,n+CBQ_HDR);
            assert(p[domain+1]==3 && p[domain+3]==3);
            // Periodic state refreshes carry status and domain only. Only
            // indications can inherit VoPS from the current NAS observation.
            auto &pref=bb_nas_state.owners[sub].ims_pref;
            const auto saved=pref;
            pref.nr_service=pref.nr_vops=1;
            memcpy(p+domain,info,4);
            cbq_wr16(p+5,n-11);cbq_frame_header(frame,n-4,3,h.cid);
            mnQueued(sub,frame,n-4+CBQ_HDR);
            assert(p[domain+1]==(ind?3:2) && p[domain+3]==(ind?3:2));
            memcpy(p+domain,info,4);pref.nr_vops=0;
            mnQueued(sub,frame,n-4+CBQ_HDR);assert(!memcmp(p+domain,info,4));
            pref=saved;
        }
    }
    // A physical removal applies once to the same NAS subscriber. Neither
    // a UIM refresh nor an old confirmation can withdraw the current RAT.
    for (unsigned sub=0;sub<2;++sub) {
        const auto h=sub?h1:h0;
        native_xigua_socket_cookie[sub]=(3ull<<32)|mnRoute(sub);
        const unsigned slot=h.local_port-CBQ_PORT_BASE;
        auto &client=bb_nas_state.hosts[slot];
        const auto saved=client;
        client.subscribed=true;
        const auto route=mnRoute(sub);
        const auto cookie=mnCookie(sub);
        assert(mnPresented[slot].cookie==cookie && uint32_t(cookie)==route);
        const uint64_t empty=((cookie>>32)+1)<<32;
        delivered.clear();
        native_xigua_nas_routes[sub][0]=0;
        mnWithdrawEmpty();assert(delivered.empty());
        native_xigua_socket_cookie[sub]=empty;
        native_xigua_confirmed_empty[sub]=empty-(1ull<<32);
        mnWithdrawEmpty();assert(delivered.empty());
        native_xigua_confirmed_empty[sub]=empty;
        const auto record=mnPresented[slot];
        ++mnPresented[slot].generation;mnWithdrawEmpty();assert(delivered.empty());
        mnPresented[slot]=record; ++mnPresented[slot].epoch;mnWithdrawEmpty();assert(delivered.empty());
        mnPresented[slot]=record; ++mnPresented[slot].port;mnWithdrawEmpty();assert(delivered.empty());
        mnPresented[slot]=record;mnWithdrawEmpty();mnWithdrawEmpty();
        assert(delivered.size()==1 && delivered[0].port==CBH_QMUX1+sub);
        const auto &f=delivered[0].sdu;
        const auto *loss=f.data()+CBQ_HDR;
        assert(f[5]==h.cid && xigua_nas_control_indication_valid(loss,f.size()-CBQ_HDR));
        assert(loss[3]==0x4e && loss[7]==0x14 && !loss[10] && loss[13]==0x4c && !loss[16]);
        assert(native_xigua_nas_withdraw[sub]==1);
        native_xigua_socket_cookie[sub]=cookie;
        native_xigua_nas_routes[sub][0]=route;
        native_xigua_confirmed_empty[sub]=0;
        client=saved;
    }
    puts("PASS physical removal withdraws LTE/NR once, matching peer, epoch, socket and live subscriber only");
    // Activation can complete after the initial name. Refresh the real
    // PLMN once, following the new service state and only on the live line.
    {
        auto &o=bb_nas_state.owners[0];
        const auto saved=o;
        o.ims_pref.nr_service=o.ims_pref.nr_vops=1;
        native_xigua_carrier[3]=1;cellularVoice[0]=true;
        o.signal_pending=true;o.due=tick+15000;
        mnUpdatePresentation(0,o,tick);
        assert(o.due==tick+15000 && mnPresentation[0].refreshSystem);
        o.signal_pending=false;mnUpdatePresentation(0,o,tick+50);
        assert(o.due==tick+50 && o.opname_queried);
        o.due=tick+15000;mnUpdatePresentation(0,o,tick+999);
        assert(o.opname_queried && o.due==tick+15000);
        mnUpdatePresentation(0,o,tick+1000);
        assert(!o.opname_queried && o.due==tick+1000 && !o.opname_attempts);
        o.opname_queried=true;mnUpdatePresentation(0,o,tick+5000);
        assert(o.opname_queried && !mnPresentation[1].refreshName);
        o=saved;native_xigua_carrier[3]=0;mnPresentation[0]={};
    }
    // Both host clients may reopen before the shared owners are subscribed.
    // No early success, no cross-slot wakeup, no reuse after card replacement.
    delivered.clear();
    for (unsigned sub=0;sub<2;++sub) {
        native_xigua_socket_cookie[sub]=(1ull<<32)|mnRoute(sub);
        bb_nas_state.owners[sub].registered=false;
        host(sub?h1:h0,0x45,{1,1,0,uint8_t(sub)});
    }
    mnFinishBinds();
    assert(delivered.empty() && bb_nas_state.waitingCount==2);
    bb_nas_state.owners[0].registered=true;
    mnFinishBinds();
    assert(delivered.size()==1 && delivered.back().port==CBH_QMUX1 &&
           !cbd_error(delivered.back().sdu.data()+CBQ_HDR,14));
    assert(bb_nas_state.waitingCount==1 && bb_nas_state.hosts[h0.local_port-CBQ_PORT_BASE].sub==0);
    native_xigua_socket_cookie[1]+=1ull<<32;
    bb_nas_state.owners[1].registered=true;
    mnFinishBinds();
    assert(!bb_nas_state.waitingCount && delivered.size()==2 && delivered.back().port==CBH_QMUX2 &&
           cbd_error(delivered.back().sdu.data()+CBQ_HDR,14)==74);
    host(h1,0x45,{1,1,0,1});assert(!cbd_error(delivered.back().sdu.data()+CBQ_HDR,14));
    tick+=10001;
    delivered.clear();host(h1,0x4f,{});
    const auto old=take(1,0x4f);assert(delivered.empty());
    cbq_client_free(&bb_qmux,h1.local_port-CBQ_PORT_BASE);
    assert(cbq_next_release(&bb_qmux)==h1.local_port);
    auto fresh=client(1);assert(fresh.local_port==h1.local_port);
    reply(old);assert(delivered.empty());
    native_xigua_nas_routes[1][0]=0;marbleNasPoll();
    assert(!native_xigua_nas2[3] && !native_xigua_nas2[10] && !native_xigua_nas2[14]);
    assert(native_xigua_nas[3] && native_xigua_nas[14]);
    tick+=20000;marbleNasPoll();
    assert(!native_xigua_nas[10] && !native_xigua_nas[14]);
    marbleNasServiceGone(3,7,21);
    assert(!native_xigua_nas[3] && !native_xigua_nas_routes[0][3]);
    puts("PASS two xigua NAS owners, subscriptions, operator/signal isolation, expiry and client reuse");
}
