// SPDX-License-Identifier: BSD-2-Clause-Patent
// No device access. All SIM file bytes here are synthetic.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <vector>
#include "MarbleDataPort.h"
#include "coachz_bb_qmux.h"
#include "MarbleHostFrames.h"
#include "MarbleMfse.h"
#include "MarblePdc.h"
#include "xigua/XiguaBasebandControlContext.h"
enum {CBH_QMUX1=4,CBH_QMUX2=5};
static XiguaBasebandControlContext bb_native_control={1,1000000,1};
static cbq_bridge bb_qmux;
static uint8_t bb_out[65536],bb_act_known;
static unsigned bb_activations,tick=100,routes[2],registered;
static struct {bool freeze,route_failed;} bb_esim;
static unsigned bb_now_ms(){return tick;}
static unsigned mnRoute(unsigned sub){return routes[sub];}
static bool bb_nas_slot_registered(unsigned sub){return ((registered>>sub)&1)!=0;}
static std::vector<std::vector<uint8_t>> sent;
static void bb_push(unsigned channel,const uint8_t *p,unsigned n){
    assert(channel==CBH_QMUX2 && n>CBQ_HDR+7 && p[4]==CBD_SVC_BSP && p[6]==4);
    assert(cbd_rd16(p+9)==CBD_BSP_ACTIVATION_REGISTER);
    sent.emplace_back(p+CBQ_HDR,p+n);
}
volatile uint32_t native_xigua_frames[12];
extern "C" { volatile uint64_t native_xigua_socket_cookie[2]={0x101,0x202}; }
static int lockObject,*bb_lock=&lockObject;
static void IOLockLock(int *p) {assert(p && !*p);++*p;}
static void IOLockUnlock(int *p) {assert(p && *p==1);--*p;}
extern "C" void marble_uim_changed(const uint8_t *,unsigned) {}
#include "MarbleCarrier.inc"
#include "QcomModemWdsSession.h"
static unsigned reads[2];
static bool bb_queue_tx(unsigned local,unsigned node,unsigned port,const uint8_t *p,unsigned n) {
    assert(node==7 && port==21 && local>=CBQ_PORT_BASE && n==29 && mwds_unique(p,n));
    assert(cbd_uim_read_file(p,n)==CBD_EF_IMSI);
    const int sub=cbd_uim_read_slot(p,n);
    assert(sub>=0 && sub<=1 && p[10]==sub*2);
    ++reads[sub];return true;
}
#include "MarbleCarrierRead.inc"
static cbq_result client(unsigned channel,unsigned service) {
    const int i=cbq_client_alloc(&bb_qmux,channel,service);
    assert(i>=0);
    return {CBQ_TO_MODEM,0,7,111,CBQ_PORT_BASE+unsigned(i),uint8_t(channel),uint8_t(service),bb_qmux.client[i].cid};
}
static const uint8_t *field(unsigned tag,unsigned len=1) {
    const auto &sdu=sent.back();
    uint32_t n=0;auto *v=cbd_find(sdu.data(),unsigned(sdu.size()),tag,&n);
    assert(!v || n==len);return v;
}
static void expect(unsigned mask) {
    assert(field(1) && *field(1)==CBD_ACTIVATED);
    assert(bool(field(0x4f))==bool(mask) && bool(field(0x50))==bool(mask&1) && bool(field(0x51))==bool(mask&2));
    assert(bool(field(0x42,10))==bool(mask&1) && bool(field(0x46,10))==bool(mask&2));
    assert(*field(0x58)==0 && *field(0x59)==0 && native_xigua_carrier[3]==mask);
}
static void request(cbq_result r,unsigned txn,unsigned session,unsigned file=CBD_EF_ICCID) {
    const uint8_t req[]={0,uint8_t(txn),0,0x20,0,11,0,1,2,0,uint8_t(session),0,2,3,0,uint8_t(file),uint8_t(file>>8),0};
    r.len=sizeof req;bb_sim_request(r,req);
}
static void response(cbq_result r,unsigned txn,unsigned fill,bool imsi=false,bool bad=false) {
    uint8_t p[]={2,uint8_t(txn),0,0x20,0,22,0,2,4,0,0,0,0,0,0x11,12,0,10,0,0,0,0,0,0,0,0,0,0,0};
    memset(p+19,int(fill),10);
    if (imsi) {p[19]=8;p[20]=0x19;}
    if (bad) p[17]=11;
    bb_sim_answer(r,p,sizeof p);
}
static void card_view() {
    // Simulated two-socket card status: CSIM first, USIM second, empty slot 2.
    for (bool get:{false,true}) for (bool extended:{false,true}) {
        uint8_t raw[128]={uint8_t(get?2:4),3,0,uint8_t(get?0x2f:0x32),0};
        unsigned pos=7;
        if (get) {raw[7]=2;raw[8]=4;pos+=7;}
        raw[pos]=uint8_t(extended?(get?0x13:0x12):0x10);
        auto *p=raw+pos+3;
        if (extended) {
            p[0]=2;p[1]=1;p[3]=p[4]=0xff;p[5]=2;p[8]=p[9]=0xff;
        } else {p[0]=1;memset(p+4,0xff,4);}
        const unsigned h=extended?10:8;
        p[h]=2;
        auto *card=p+h+1;
        card[0]=1;card[5]=2;
        card[6]=4;card[7]=7;
        card[20]=2;card[21]=7;
        card[34]=2;card[38]=3;
        const unsigned len=h+1+40,n=pos+3+len;
        cbd_wr16(raw+pos+1,len);cbd_wr16(raw+5,n-7);
        const std::vector<uint8_t> original(raw,raw+n);
        uint8_t out[128]={};
        assert(mcUsimView(raw,n,out,sizeof out)==n-14);
        assert(!memcmp(raw,original.data(),n));
        const auto *v=out+pos+3;
        assert(!cbd_rd16(v+(extended?1:0)) && cbd_rd16(v+(extended?6:2))==0xffff);
        assert(v[h+6]==1 && v[h+7]==2 && v[h+8]==7 && v[h+21]==2);
        assert(!mcUsimView(raw,n,out,n-1));
        assert(!mcUsimView(raw,n-1,out,sizeof out));
        card[21]=2;assert(!mcUsimView(raw,n,out,sizeof out));
        card[21]=7;card[6]=5;assert(!mcUsimView(raw,n,out,sizeof out));
    }
    assert(native_xigua_usim_view[2]==2 && native_xigua_usim_view[3]==2);
}
static void mfse() {
    cbq_bridge mux={};cbq_init(&mux);
    uint8_t out[128]={};
    for (unsigned ch=0;ch<2;++ch) {
        uint8_t open[]={1,15,0,0,0,0,0,8,0x22,0,4,0,1,1,0,0x2c};
        auto c=cbq_from_host(&mux,ch,open,sizeof open,out,sizeof out);
        assert(c.kind==CBQ_TO_HOST && c.cid && c.service==0x2c && c.local_port>=CBQ_PORT_BASE);
        uint8_t frame[]={1,12,0,0,0x2c,c.cid,0,0x42,0x10,0x20,0,0,0};
        auto r=cbq_from_host(&mux,ch,frame,sizeof frame,out,sizeof out);
        assert(r.kind==CBQ_PRIVATE && r.channel==ch && r.len==7 && r.service==0x2c);
        auto *s=frame+CBQ_HDR;
        const auto n=marbleMfse(r,s,out,sizeof out);
        assert(marbleHostFrame(out,n) && n==27 && out[4]==0x2c && out[5]==c.cid);
        auto *reply=out+CBQ_HDR;
        assert(!memcmp(s+1,reply+1,4) && cbd_error(reply,n-CBQ_HDR)==0x1f);
        uint32_t len=0;const auto *v=cbd_find(reply,n-CBQ_HDR,0x11,&len);
        assert(v && len==4 && cbd_rd32(v)==0x1f);
        assert(!marbleMfse(r,s,out,n-1));
        s[3]=0;s[4]=8;
        const auto ok=marbleMfse(r,s,out,sizeof out);
        assert(marbleHostFrame(out,ok) && ok==20 && !cbd_error(reply,ok-CBQ_HDR));
        s[5]=1;assert(!marbleMfse(r,s,out,sizeof out));s[5]=0;
        s[3]=1;assert(!marbleMfse(r,s,out,sizeof out));
        cbq_client_free(&mux,c.local_port-CBQ_PORT_BASE);
        assert(!cbq_next_release(&mux));
        assert(cbq_from_host(&mux,ch,frame,sizeof frame,out,sizeof out).kind==CBQ_DROP);
    }
}
static void pdc() {
    uint8_t req[]={0,0x15,0x20,0x27,0,7,0,1,4,0,1,0,0,0},out[32]={};
    for (uint8_t ch=0;ch<2;++ch) {
        cbq_result r={CBQ_TO_MODEM,sizeof req,7,111,CBQ_PORT_BASE,ch,0x24,3};
        assert(marblePdcActivate(r,req));
        const auto n=cbq_private_unsupported(req,r.service,r.cid,out,sizeof out);
        assert(marbleHostFrame(out,n) && out[4]==r.service && out[5]==r.cid);
        assert(!memcmp(req+1,out+CBQ_HDR+1,4) && cbd_error(out+CBQ_HDR,n-CBQ_HDR)==CBQ_ERR_NOT_SUPPORTED);
        req[3]=0x22;assert(!marblePdcActivate(r,req));req[3]=0x27;
        req[0]=4;assert(!marblePdcActivate(r,req));req[0]=0;
        r.service=0xb;assert(!marblePdcActivate(r,req));r.service=0x24;
        r.channel=CBQ_INTERNAL;assert(!marblePdcActivate(r,req));r.channel=ch;
        r.len=6;assert(!marblePdcActivate(r,req));assert(!marblePdcActivate(r,nullptr));
    }
}
static void confirmedRefresh() {
    using namespace marble_pdc;
    Client a={1,7,111,CBQ_PORT_BASE,9,0,1};
    const cbq_result r={CBQ_TO_MODEM,21,7,111,CBQ_PORT_BASE,0,0x24,1};
    uint8_t req[]={0,7,0,0x27,0,14,0,1,4,0,1,0,0,0,0x10,4,0,8,0,0,0};
    uint8_t ack[]={2,7,0,0x27,0,7,0,2,4,0,0,0,0,0};
    uint8_t ind[]={4,0,0,0x27,0,12,0,1,2,0,0,0,0x10,4,0,8,0,0,0};
    Message q={},other={};
    assert(q.decode(req,sizeof req));
    req[17]=9;assert(other.decode(req,sizeof req) && q.same(other));
    Cache cache={};assert(cache.record(a,q,7,10));
    assert(cache.observe(a,ack,sizeof ack,11)==Cache::Accepted && !cache.match(a,q,11));
    auto stale=a;stale.generation++;
    assert(cache.observe(stale,ind,sizeof ind,12)==Cache::Ignored);
    ind[15]=9;assert(cache.observe(a,ind,sizeof ind,13)==Cache::Ignored);
    ind[15]=8;assert(cache.observe(a,ind,sizeof ind,14)==Cache::Confirmed);
    auto *e=cache.match(a,other,15);assert(e);
    uint8_t out[80]={};
    auto n=e->ack.frame(r,other,2,99,out,sizeof out);
    assert(marbleHostFrame(out,n) && cbd_rd16(out+CBQ_HDR+1)==99 && !cbd_error(out+CBQ_HDR,n-CBQ_HDR));
    n=e->done.frame(r,other,4,0,out,sizeof out);
    assert(marbleHostFrame(out,n) && out[CBQ_HDR]==4 && out[CBQ_HDR+15]==9 && ind[15]==8);
    assert(!e->done.frame(r,other,4,0,out,n-1));
    req[10]=2;assert(other.decode(req,sizeof req) && !cache.match(a,other,16));
    assert(!cache.match(a,q,14+kRepeatMs));
    assert(cache.record(a,q,7,20000));
    ind[10]=1;assert(cache.observe(a,ind,sizeof ind,20001)==Cache::Invalid);
    assert(!cache.match(a,q,20002));ind[10]=0;
    assert(cache.record(a,q,7,21000));
    assert(cache.observe(a,ind,sizeof ind,21001)==Cache::Accepted);
    ack[10]=1;assert(cache.observe(a,ack,sizeof ack,21002)==Cache::Invalid);
    assert(!cache.match(a,q,21003));ack[10]=0;
    assert(cache.record(a,q,7,22000));
    assert(cache.observe(a,ind,sizeof ind,22001)==Cache::Accepted);
    assert(cache.observe(a,ack,sizeof ack,22002)==Cache::Confirmed);
    stale=a;stale.epoch++;
    assert(!cache.match(stale,q,22003));
    assert(cache.record(a,q,7,23000));
    assert(!cache.record(a,q,7,23001) && !cache.match(a,q,23002));
    assert(!other.decode(req,sizeof req-1));
    puts("PASS PDC activation requires real response and indication, matching token, epoch and operation");
}
int main(){
    confirmedRefresh();
    pdc();
    mfse();
    card_view();
    cbq_init(&bb_qmux);
    auto bsp=client(1,CBD_SVC_BSP),u=client(0,CBD_SVC_UIM),u2=client(1,CBD_SVC_UIM);
    routes[0]=0x101;
    mcRegister(CBH_QMUX2,bsp);assert(sent.size()==1);expect(0);
    request(u,1,7);response(u,1,0x99);assert(!bb_iccid_known[0] && !bb_iccid_known[1]);
    request(u,2,0);response(u,2,0x12);assert(sent.size()==1);
    tick+=3999;mcPoll();assert(sent.size()==1);
    registered=1;mcPoll();expect(1);assert(*field(0x42,10)==0x21);
    request(u,3,0,CBD_EF_IMSI);response(u,3,0x33,true);assert(field(0x43,8));
    routes[1]=0x202;mcPoll();
    request(u2,4,2);response(u2,4,0x45);expect(1);
    tick+=4000;mcPoll();expect(3);assert(*field(0x46,10)==0x54);
    size_t n=sent.size();mcRegister(CBH_QMUX2,bsp);
    assert(bb_activations==2 && sent.size()==n+2 && sent[n].size()==35);expect(3);
    // A same-cookie refresh blocks reads, but must not signal a tray removal.
    n=sent.size();request(u,13,0);routes[0]=0;mcPoll();expect(3);assert(sent.size()==n);
    assert(!mcCurrent(0) && mcCurrent(1));
    routes[0]=0x101;mcPoll();expect(3);assert(sent.size()==n);
    response(u,13,0x66);assert(*field(0x42,10)==0x21);
    native_xigua_socket_cookie[0]=0;
    request(u,5,0);routes[0]=0;mcPoll();response(u,5,0x66);
    expect(2);assert(!bb_iccid_known[0] && !bb_imsi_known[0] && !field(0x43,8));
    request(u2,6,2);++bb_qmux.generation[u2.local_port-CBQ_PORT_BASE];response(u2,6,0x98);
    assert(*field(0x46,10)==0x54);
    request(u2,7,2);tick+=10000;response(u2,7,0x98);assert(*field(0x46,10)==0x54);
    native_xigua_socket_cookie[1]=0x201;native_xigua_socket_cookie[0]=0x102;
    routes[1]=0x201;routes[0]=0x102;mcPoll();expect(0);
    registered=3;request(u,8,6);request(u2,8,7);response(u,8,0x18);expect(2);
    response(u2,8,0x23);expect(3);assert(*field(0x42,10)==0x32 && *field(0x46,10)==0x81);
    request(u,9,0);response(u,9,0x22,false,true);assert(*field(0x42,10)==0x32);
    request(u,10,99);response(u,10,0x99);assert(*field(0x42,10)==0x32);
    mcUimGone();expect(0);mcPoll();
    request(u,11,0);bb_esim.freeze=true;response(u,11,0x77);bb_esim.freeze=false;expect(0);
    n=sent.size();cbq_client_free(&bb_qmux,bsp.local_port-CBQ_PORT_BASE);
    request(u,12,0);response(u,12,0x32);assert(sent.size()==n && !bb_act_known);
    ++bb_native_control.epoch;mcPoll();assert(!bb_iccid_known[0] && !bb_iccid_known[1]);
    // Both cards leave the tray. The phone reads the reinserted primary
    // before the route exists. Only a fresh snapshot can provision it.
    bsp=client(1,CBD_SVC_BSP);
    routes[0]=0x101;routes[1]=0x202;
    native_xigua_socket_cookie[0]=0x101;native_xigua_socket_cookie[1]=0x202;
    mcRegister(CBH_QMUX2,bsp);
    request(u,20,0);response(u,20,0x12);
    request(u2,21,2);response(u2,21,0x34);expect(3);
    routes[0]=routes[1]=0;
    native_xigua_socket_cookie[0]=native_xigua_socket_cookie[1]=1ULL<<32;
    mcPoll();expect(0);
    request(u,22,0);response(u,22,0x12);expect(0);
    routes[0]=0x101;const uint64_t fresh=(2ULL<<32)|0x101;
    native_xigua_socket_cookie[0]=fresh;registered=0;
    uint8_t ef[10]={0x98,0x21,0x43,0x65,0x87,0x09,0x21,0x43,0x65,0xf7};
    marble_carrier_slot(2,0,0x101,0x101,ef,false);assert(!bb_iccid_known[0]);
    marble_carrier_slot(1,0,0x101,fresh,ef,false);assert(!bb_iccid_known[0]);
    marble_carrier_slot(2,1,0x101,fresh,ef,false);assert(!bb_iccid_known[1]);
    ef[1]=0xff;marble_carrier_slot(2,0,0x101,fresh,ef,false);assert(!bb_iccid_known[0]);ef[1]=0x21;
    marble_carrier_slot(2,0,0x101,fresh,ef,false);expect(0);
    registered=1;mcPoll();expect(1);assert(*field(0x42,10)==0x89 && !field(0x43,8));
    n=sent.size();marble_carrier_slot(2,0,0x101,fresh,ef,false);assert(sent.size()==n);
    puts("PASS dual tray removal, early host read, single SIM reactivation and stale identity rejection");
    // Cold slot 2 never had a published identity. Move a single SIM
    // from slot 1 to 2 and back without a host EF read on the new slot.
    ++bb_native_control.epoch;mcPoll();mcRegister(CBH_QMUX2,bsp);
    registered=1;request(u,30,0);response(u,30,0x12);expect(1);
    routes[0]=0;native_xigua_socket_cookie[0]=3ULL<<32;mcPoll();expect(0);
    routes[1]=0x202;native_xigua_socket_cookie[1]=(2ULL<<32)|0x202;
    registered=2;mcPoll();expect(0);
    const auto second=native_xigua_socket_cookie[1];
    marble_carrier_slot(3,1,0x202,second-(1ULL<<32),ef,false);expect(0);
    marble_carrier_slot(2,1,0x202,second,ef,true);expect(0);
    ef[1]=0xff;marble_carrier_slot(3,1,0x202,second,ef,true);expect(0);
    ef[1]=0x21;marble_carrier_slot(3,1,0x202,second,ef,true);expect(2);
    assert(!field(0x42,10) && !field(0x43,8) && *field(0x46,10)==0x89);
    assert(!mcReinsert[1]);
    routes[1]=0;native_xigua_socket_cookie[1]=3ULL<<32;mcPoll();expect(0);
    registered=1;routes[0]=0x101;native_xigua_socket_cookie[0]=(4ULL<<32)|0x101;
    marble_carrier_slot(3,0,0x101,native_xigua_socket_cookie[0],ef,false);expect(1);
    assert(!field(0x46,10) && !field(0x43,8) && *field(0x42,10)==0x89);
    puts("PASS one SIM across sockets 1 -> 2 -> 1, fresh EF only, obsolete generation refused");
    // Empty boot, staggered readiness, tray swap, then remove each
    // sibling while the remaining line keeps its own identity.
    ++bb_native_control.epoch;routes[0]=routes[1]=registered=0;
    native_xigua_socket_cookie[0]=native_xigua_socket_cookie[1]=5ULL<<32;
    mcPoll();mcRegister(CBH_QMUX2,bsp);expect(0);
    auto populate=[&](unsigned sub,unsigned generation,uint8_t marker) {
        routes[sub]=0x101u*(sub+1);
        native_xigua_socket_cookie[sub]=(uint64_t(generation)<<32)|routes[sub];
        registered|=1u<<sub;ef[1]=marker;
        marble_carrier_slot(4,sub,routes[sub],native_xigua_socket_cookie[sub],ef,true);
        mcPoll();
    };
    auto remove=[&](unsigned sub,unsigned generation) {
        routes[sub]=0;registered&=~(1u<<sub);
        native_xigua_socket_cookie[sub]=uint64_t(generation)<<32;
        mcPoll();assert(!bb_iccid_known[sub] && !bb_imsi_known[sub]);
    };
    populate(1,6,0x34);expect(2);populate(0,6,0x12);expect(3);
    assert(field(0x42,10)[1]==0x21 && field(0x46,10)[1]==0x43);
    remove(1,7);expect(1);remove(0,7);expect(0);
    populate(0,8,0x34);expect(1);populate(1,8,0x12);expect(3);
    assert(field(0x42,10)[1]==0x43 && field(0x46,10)[1]==0x21);
    remove(0,9);expect(2);assert(field(0x46,10)[1]==0x21);
    puts("PASS empty launch, secondary first, two fresh identities, exchanged slots and independent withdrawal");
    // Missed host EF reads, stale replies, no cross-slot delivery.
    bb_qmux.server[0]={CBD_SVC_UIM,1,0,7,21,1};
    remove(1,9);expect(0);
    ++bb_native_control.epoch;mcPoll();mcRegister(CBH_QMUX2,bsp);
    for (unsigned sub=0;sub<2;++sub) {
        routes[sub]=0x101u*(sub+1);
        native_xigua_socket_cookie[sub]=(10ull<<32)|routes[sub];
        const auto current=native_xigua_socket_cookie[sub];
        registered=0;marble_carrier_slot(5,sub,routes[sub],current,ef,false);expect(0);
        registered=1u<<sub;
        marble_carrier_slot(5,sub,routes[sub],current,ef,false);expect(1u<<sub);
        mcReadPoll();assert(!reads[sub]);
        tick+=2000;mcReadPoll();assert(reads[sub]==1);
        const auto q=mcReads[sub];
        assert(q.pending && mcOwnsRead(q));
        uint8_t ans[]={2,uint8_t(q.txn),uint8_t(q.txn>>8),0x20,0,21,0,2,4,0,0,0,0,0,
                       0x11,11,0,9,0,8,0x19,0x32,0x54,0x76,0x98,0x10,0x32,0x54};
        cbq_result r={CBQ_TO_HOST,0,7,21,CBQ_PORT_BASE+q.owner-1,CBQ_INTERNAL,CBD_SVC_UIM,1};
        assert(mcReadReply(r,7,22,ans,sizeof ans) && !bb_imsi_known[sub]);
        ++ans[1];assert(mcReadReply(r,7,21,ans,sizeof ans) && !bb_imsi_known[sub]);--ans[1];
        assert(mcReadReply(r,7,21,ans,sizeof ans) && bb_imsi_known[sub]);
        assert(field(sub?0x47:0x43,8) && !field(sub?0x43:0x47,8));
        mcReadPoll();assert(reads[sub]==1);
        remove(sub,11);expect(0);
        assert(!mcReadReply(r,7,21,ans,sizeof ans) && !bb_imsi_known[sub]);
    }
    puts("PASS missed cold reads, both verified GW sessions, current EF only, delayed and foreign replies refused");
    // Count the presence of a populated record without storing it.
    auto d=client(0,2);
    uint8_t get[]={0,9,0,0x24,0,0,0};
    uint8_t ans[]={2,9,0,0x24,0,11,0,2,4,0,0,0,0,0,1,1,0,'0'};
    d.len=sizeof get;bb_sim_request(d,get);bb_sim_answer(d,ans,sizeof ans);
    assert(native_xigua_frames[4]==1 && native_xigua_frames[5]==1);
    uint8_t record[]={0,7,0,0x21,0,6,0,2,3,0,0x40,0x6f,0};
    uint8_t value[33]={2,7,0,0x21,0,26,0,2,4,0,0,0,0,0,0x11,16,0,14,0};
    u.len=sizeof record;
    memset(value+19,0xff,14);
    bb_sim_request(u,record);bb_sim_answer(u,value,sizeof value);
    assert(native_xigua_frames[8]==1 && native_xigua_frames[10]==1);
    bb_sim_request(u,record);value[19]=2;value[21]=0x00;bb_sim_answer(u,value,sizeof value);
    assert(native_xigua_frames[9]==1);
    bb_sim_request(u,record);++bb_qmux.generation[u.local_port-CBQ_PORT_BASE];
    bb_sim_answer(u,value,sizeof value);assert(native_xigua_frames[9]==1);
    puts("PASS xigua carrier notifications, both sockets, crossed sessions, removal, timeout and stale replies");
}
