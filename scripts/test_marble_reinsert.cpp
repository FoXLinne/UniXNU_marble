// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstring>
#include <cerrno>
#include <cstdio>
#include "MarbleSimSlots.h"
#include "xigua/XiguaModemUimPolicy.h"
constexpr uint32_t kRadioPort=0x4200,QCOM_QRTR_DATA=1;
static int32_t native_xigua_sim_slots[40]={1},native_xigua_uim[11]={};
static int32_t native_xigua_nas2[16]={1},native_xigua_nas_routes[2][12];
static int32_t native_xigua_reinsert[16],native_radio_status[4][8]={{0,1,0,0}};
struct Peer {uint32_t node,port;bool waiting;};
static Peer radioPeers[4]={{},{7,21,false}};
static uint32_t gRemoteNode=7,gTxCount,ticks=100;
static uint64_t xiguaEpoch=1;
static unsigned sent,scans;
static uint8_t last[49];
static uint32_t mft_ms() {return ticks;}
static void queryRadio(bool only) {assert(only);++scans;}
static int qrtrEmit(unsigned type,unsigned src,unsigned node,unsigned port,const uint8_t *p,unsigned n) {
    assert(type==1 && src==0x4206 && node==7 && port==21 && n==22 && p[3]==0x38);
    assert(p[5]==n-7 && p[10]==2*(p[15]-1) && p[11]==1 && p[16]==5 && p[17]==0xa0);
    memcpy(last,p,n); ++sent; return 0;
}
static unsigned delivered,insertions,identity[2];
extern "C" void marble_carrier_slot(uint64_t epoch,unsigned sub,unsigned route,uint64_t cookie,const uint8_t *ef,bool inserted) {
    assert(epoch==xiguaEpoch && sub<2 && route==0x101u*(sub+1) && uint32_t(cookie)==route);
    assert(ef && ef[0]==0x98 && !(delivered&(1u<<sub)));
    delivered|=1u<<sub;
    if (inserted) insertions|=1u<<sub;
    identity[sub]=ef[1];
}
#include "MarbleSimSlots.inc"
#include "MarbleReinsert.inc"
// Exercise actual 0x47 decoding after the logical sample, including a
// stale transaction before each valid reply. Both identities are synthetic.
static void snapshot(unsigned mask,unsigned ready,bool swap=false) {
    QmStatus u={};u.cards=2;
    for (auto &x:u.provisioning_index) x=0xffff;
    uint8_t data[58]={2,0,0,0x47,0,0,0,2,4,0,0,0,0,0,0x10,0,0,2};
    unsigned n=18;
    for (unsigned i=0;i<2;++i) {
        const bool card=mask&(1u<<i);
        data[n]=card?2:1;data[n+4]=1;data[n+8]=i+1;data[n+9]=card?10:0;n+=10;
        if (!card) continue;
        data[n]=0x98;data[n+1]=(i^swap)?0x21:0x12;n+=10;
        u.card_state[i]=1;u.application_count[i]=1;u.application_type[i][0]=2;
        u.application_state[i][0]=(ready&(1u<<i))?7:2;
        u.provisioning_index[2*i]=i<<8;
    }
    data[5]=n-7;data[15]=n-17;
    msSample(u);
    delivered=insertions=0;
    ms.waiting=true;ms.deadline=ticks+3000;
    ++ms.txn;msReply(7,21,data,n);assert(ms.waiting && !delivered);
    data[1]=uint8_t(ms.txn);data[2]=ms.txn>>8;
    msReply(7,21,data,n);mrPhysical();
    assert(!ms.waiting && !native_xigua_sim_slots[3]);
    assert(native_xigua_sim_slots[10]==int(mask) && native_xigua_sim_slots[11]==int(ready));
    assert(delivered==ready);
    for (unsigned i=0;i<2;++i) {
        assert(bool(native_xigua_nas_routes[i][0])==bool(ready&(1u<<i)));
        if (ready&(1u<<i)) assert(identity[i]==((i^swap)?0x21:0x12));
    }
    ticks+=1000;
}
static void matrix() {
    for (unsigned start=0;start<4;++start) for (unsigned end=0;end<4;++end) {
        msReset();ms.node=7;ms.port=21;ms.epoch=xiguaEpoch;
        snapshot(start,start);assert(!insertions);
        const uint64_t old[]={native_xigua_socket_cookie[0],native_xigua_socket_cookie[1]};
        snapshot(0,0);assert(ms.emptyMask==3);
        snapshot(end,0,true);assert(!insertions); // PIN locked
        snapshot(end,end,true);assert(insertions==end);
        for (unsigned i=0;i<2;++i) if (end&(1u<<i))
            assert((native_xigua_socket_cookie[i]>>32)>(old[i]>>32));
        snapshot(end,end,true);assert(insertions==end);
    }
    // Same tray, same identities across repeated cycles, then exchange
    // the two cards. Both routes must be retired even though their numeric
    // physical/logical slot pairs are unchanged.
    msReset();ms.node=7;ms.port=21;ms.epoch=xiguaEpoch;
    snapshot(3,3);
    for (unsigned cycle=0;cycle<5;++cycle) {
        const uint64_t a=native_xigua_socket_cookie[0],b=native_xigua_socket_cookie[1];
        const unsigned first=(cycle&1)?2:1;
        snapshot(0,0);
        snapshot(3,first,cycle==4);assert(insertions==first);
        snapshot(3,3,cycle==4);assert(insertions==3);
        assert(native_xigua_socket_cookie[0]!=a && native_xigua_socket_cookie[1]!=b);
    }
    for (unsigned first=1;first<=2;++first) {
        msReset();ms.node=7;ms.port=21;ms.epoch=xiguaEpoch;
        snapshot(0,0);snapshot(first,first);
        const auto stable=native_xigua_socket_cookie[first-1];
        snapshot(3,first);snapshot(3,3);assert(insertions==3);
        snapshot(first,first);assert(native_xigua_socket_cookie[first-1]==stable);
        snapshot(3,3);assert(insertions==3 && native_xigua_socket_cookie[first-1]==stable);
    }
    puts("PASS 4x4 tray transitions, swapped identities, empty boot, each insertion order, PIN, stale replies and stable sibling");
}
int main() {
    ms.node=7;ms.port=21;ms.epoch=1;
    uint8_t raw[69]={2,1,0,0x2f,0,62,0,0x10,59,0};
    memset(raw+10,255,8);raw[18]=2;
    for(int i=0;i<2;++i) {
        auto *p=raw+19+25*i;p[0]=1;p[5]=1;p[6]=2;p[7]=1;p[12]=5;p[13]=0xa0;
    }
    QmStatus u={};MarbleUsimView view={};
    assert(marble_uim_view(raw,sizeof raw,&u,&view));
    assert(!marble_uim_view(raw,sizeof raw-1,&u,&view));
    auto sockets=[](){ms.sockets={2,{{2,1,1},{2,1,2}}};mrPhysical();};
    auto sample=[&](){msSample(u);sockets();mrSample(u,view);ticks+=3000;};
    sample();sample();assert(!sent); // no boot-time activation
    auto good=u;good.provisioning_index[0]=0;good.provisioning_index[2]=0x100;
    for(auto &row:good.application_state) row[0]=7;
    msSample(good);sockets();assert(ms.recovery.slot[0].healthy);
    uint8_t gone[31]={4,0,0,0x32,0,24,0,0x10,21,0};
    memset(gone+10,255,8);gone[18]=2;
    marble_uim_changed(gone,sizeof gone);assert(!ms.cards.readyMask && ms.recovery.slot[1].removed);
    mrPoll();assert(scans==1);
    view.pin[0]=1;view.count[1]=2;sample();sample();assert(!sent);
    view.pin[0]=0;view.count[1]=1;native_radio_status[0][3]=1;sample();sample();assert(!sent);
    native_radio_status[0][3]=0;sample();assert(sent==1 && last[15]==1);
    uint8_t reply[14]={2,last[1],last[2],0x38,0,7,0,2,4,0};
    mrReply(7,22,reply,sizeof reply);assert(ms.recovery.inflight==1);
    mrReply(7,21,reply,sizeof reply);assert(!ms.recovery.inflight && !ms.cards.readyMask);
    sample();assert(sent==2 && last[15]==2);
    mrReply(7,21,reply,sizeof reply);assert(ms.recovery.inflight==2);
    ticks+=5000;mrPoll();assert(native_xigua_reinsert[7]==-ETIMEDOUT);
    sample();assert(sent==2);
    msSample(good);sockets();assert(ms.cards.readyMask==3 && native_xigua_reinsert[10]==1);
    ms.sockets.slot[0].presence=1;mrPhysical();assert(!ms.cards.line[0].card);
    ms.sockets.slot[0]={2,1,2};mrPhysical();assert(!ms.recovery.slot[0].removed);
    msReset();assert(!mrPeer());
    // Neither socket has ever published a line. Only an observed empty
    // socket followed by an unbound USIM may request temporary activation.
    msReset();ms.node=7;ms.port=21;ms.epoch=xiguaEpoch;
    snapshot(0,0);assert(ms.recovery.vacantMask==3);
    auto before=sent;
    sample();assert(sent==before);
    sample();assert(sent==before+1 && last[15]==1);
    reply[1]=last[1];reply[2]=last[2];
    mrReply(7,21,reply,sizeof reply);
    sample();assert(sent==before+2 && last[15]==2);
    reply[1]=last[1];reply[2]=last[2];mrReply(7,21,reply,sizeof reply);
    sample();assert(sent==before+2);
    snapshot(3,3);assert(insertions==3 && ms.recovery.slot[0].healthy && ms.recovery.slot[1].healthy);
    matrix();
    puts("PASS reinsert: cold boot, removal, PIN, duplicate USIM, offline, DSDS, stale ACK, timeout, READY, remap, reset");
}
