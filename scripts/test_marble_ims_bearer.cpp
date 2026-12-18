// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include <cstring>
#include "xigua/XiguaImsDcmActivation.h"
#include "QcomModemWdsSession.h"

static uint32_t now=100;
static uint32_t mft_ms() {return now;}
constexpr uint32_t QCOM_QRTR_DATA=1,QCOM_QRTR_PORT_CTRL=0xfffffffe,
    QCOM_QRTR_NODE_BROADCAST=0xffffffff,kTftpPort=0x4300,MftSessions=4,kFatal=0x100;
static unsigned gRemoteNode=0,gSlave,closed;
static int32_t native_xigua_dcm[20]={1,1},native_xigua_ims[36]={1},native_xigua_wds[32]={1,1},
    native_xigua_uim[11]={1,0,1,1,0,1,2,7},native_xigua_wan[30]={};
static uint64_t native_xigua_socket_cookie[2];
static int32_t native_xigua_nas_routes[2][12];
static bool xiguaAdmitted=true;
static uint64_t xiguaEpoch=1;
static struct Peer {unsigned node,port;} radioPeers[4]={{},{},{},{0,62}};
static struct {unsigned src,dst,n;uint8_t data[180];} wire;
static void basebandQrtrDelClient(uint32_t local) { assert(local>=0x4311);++closed; }
static int qrtrEmit(unsigned type,unsigned local,unsigned node,unsigned port,const void *p,unsigned n) {
    assert(type==1 && node==gRemoteNode && n<=sizeof wire.data);
    wire={local,port,n,{}};memcpy(wire.data,p,n);
    assert(mwds_unique(wire.data,n));return 0;
}
#include "MarbleImsDcm.inc"
#include "MarbleWan.h"
static void request(unsigned sub=0,unsigned profile=7,unsigned seq=9,unsigned family=1) {
    uint8_t p[128]={0,0x12,0,0x20,0};
    uint8_t b[]={3,'i','m','s',0,0,0,0,2,0,0,0,uint8_t(family),0,0,0,uint8_t(profile),0,255,255};
    unsigned n=7+cbd_tlv(p+7,121,1,b,sizeof b);
    const unsigned f[]={seq,sub,sub+1,1};
    for (unsigned i=0;i<4;++i) n+=cbd_tlv_u32(p+n,128-n,0x10+i,f[i]);
    cbd_wr16(p+5,n-7);
    marbleImsDcmReceive(0,48,p,n);
    assert(wire.src==kImsDcmPort && wire.dst==48 && wire.data[0]==2);
}
static void answer(unsigned msg,unsigned sub=0) {
    assert(wire.dst==62 && wire.src>=marbleIms::firstPort && wire.data[0]==0);
    assert(cbd_rd16(wire.data+3)==msg);
    if (msg==QmWdsBindMux) assert(*mwds_field(wire.data,wire.n,0x11,1)==5+sub);
    if (msg==QmWdsStart) {
        assert(*mwds_field(wire.data,wire.n,0x19,1)==6);
        assert(*mwds_field(wire.data,wire.n,0x31,1)==7);
    }
    uint8_t p[128]={};memcpy(p,wire.data,5);p[0]=2;
    unsigned n=7+cbd_tlv_u32(p+7,121,2,0);
    const auto &s=marbleIms::imsdcm_pdp[sub].wds;
    assert(wire.src==s.local && s.config.subscription==sub+1);
    if (msg==QmWdsBindSubscription) assert(cbd_rd32(mwds_field(wire.data,wire.n,1,4))==sub+1);
    if (msg==QmWdsGetSubscription) n+=cbd_tlv_u32(p+n,128-n,0x10,sub+1);
    if (msg==QmWdsStatus) {
        uint8_t state=s.handle?2:1;n+=cbd_tlv(p+n,128-n,1,&state,1);
    }
    if (msg==QmWdsStart) n+=cbd_tlv_u32(p+n,128-n,1,10);
    if (msg==QmWdsSettings) {
        uint8_t ip[17]={0x20,1,0x0d,0xb8};ip[15]=1;ip[16]=64;
        uint8_t family=6;n+=cbd_tlv(p+n,128-n,0x2b,&family,1);
        n+=cbd_tlv(p+n,128-n,0x25,ip,17);cbd_wr16(p+5,n-7);
        n+=cbd_tlv_u32(p+n,128-n,0x29,1432);cbd_wr16(p+5,n-7);
        QmWdsNetwork v={};assert(mwds_ims_settings(p,n,6,&v) && v.ipv6[15]==1 && v.prefix==64 && v.mtu==1432);
        assert(!mwds_ims_settings(p,n,4,&v));
        for (unsigned i=0;i<n;++i) assert(!mwds_ims_settings(p,i,6,&v));
        unsigned prefix_off=n-7-1;
        p[prefix_off]=129;assert(!mwds_ims_settings(p,n,6,&v));p[prefix_off]=64;
        p[prefix_off-16]=0xff;assert(!mwds_ims_settings(p,n,6,&v));p[prefix_off-16]=0x20;
    }
    cbd_wr16(p+5,n-7);
    marbleIms::receive(wire.src,0,63,p,n);assert(s.pending);
    marbleIms::receive(wire.src,0,62,p,n);assert(!s.pending && !s.failed);
}
static void setup() {
    const unsigned sequence[]={QmWdsBindMux,QmWdsBindSubscription,QmWdsGetSubscription,QmWdsFamily,QmWdsStatus};
    for (unsigned msg:sequence) {marbleIms::poll();answer(msg);}
    marbleIms::poll();assert(cbd_rd16(wire.data+3)==QmWdsStart);
}
static void dual() {
    using namespace marbleIms;
    native_xigua_ims2[0]=1;
    request(1);assert(native_xigua_ims2[2]==13 && native_xigua_dcm_slots[1][3]==1);
    native_xigua_uim[8]=1;native_xigua_uim[9]=2;native_xigua_uim[10]=7;
    native_xigua_socket_cookie[1]=0x100000202ull;
    native_xigua_nas_routes[1][0]=0x202;
    request();request(1);
    assert(imsdcm_pdp[0].accepted && imsdcm_pdp[1].accepted);
    const unsigned sequence[]={QmWdsBindMux,QmWdsBindSubscription,QmWdsGetSubscription,
        QmWdsFamily,QmWdsStatus,QmWdsStart,QmWdsStatus,QmWdsSettings};
    for (unsigned msg:sequence) {
        pollOne(0);const auto first=wire;pollOne(1);
        assert(first.src!=wire.src && cbd_rd16(first.data+1)+0x100==cbd_rd16(wire.data+1));
        uint8_t crossed[]={2,0,0,0,0,7,0,2,4,0,0,0,0,0};
        memcpy(crossed+1,wire.data+1,4);
        receive(first.src,0,62,crossed,sizeof crossed);
        assert(imsdcm_pdp[0].wds.pending && imsdcm_pdp[1].wds.pending);
        answer(msg,1);wire=first;answer(msg);
    }
    poll();assert(native_xigua_ims[23] && native_xigua_ims2[23] && native_xigua_ims2[29]==6);
    const unsigned primary=client(0).current,secondary=client(1).current;
    uint8_t stop[]={0,1,0,0x21,0,4,0,1,1,0,2};
    marbleImsDcmReceive(0,49,stop,sizeof stop);assert(!imsdcm_pdp[1].closing);
    marbleImsDcmReceive(0,48,stop,sizeof stop);poll();answer(QmWdsStop,1);poll();
    assert(closed==1 && native_xigua_ims[23] && !native_xigua_ims2[23] && !native_xigua_ims2[26]);
    request(1);poll();assert(client(1).current>secondary);
    answer(QmWdsBindMux,1);poll();answer(QmWdsBindSubscription,1);poll();
    uint8_t wrong[]={2,0,0,0,0,14,0,2,4,0,0,0,0,0,16,4,0,1,0,0,0};
    memcpy(wrong+1,wire.data+1,4);
    receive(wire.src,0,62,wrong,sizeof wrong);poll();
    assert(!imsdcm_pdp[1].accepted && native_xigua_ims2[28]==1);
    request(1);poll();native_xigua_socket_cookie[1]+=1ull<<32;poll();
    assert(!imsdcm_pdp[1].accepted && native_xigua_ims2[28]==1);
    assert(client(0).current==primary && native_xigua_ims[23] && !native_xigua_ims[26]);
    auto c=imsdcm_pdp[0].wds.config;QmWdsSession bad={};
    c.subscription=2;assert(qm_wds_session_begin(&bad,&c,1,1,0,62,1,0)==EINVAL);
    c.mux_id=1;c.ip_family=4;c.query_embedded_profile=1;c.profile_index=0;
    assert(qm_wds_session_begin(&bad,&c,1,1,0,62,1,0)==EINVAL);
    puts("PASS dual IMS, crossed replies, independent STOP, wrong subscription and SIM replacement");
}
int main(int argc,char **argv) {
    if (argc==2 && !strcmp(argv[1],"dual")) { dual();return 0; }
    const bool tray=argc==2 && !strcmp(argv[1],"tray");
    const bool verifyStop=argc>1;
    if (tray) native_xigua_socket_cookie[0]=0x100000101ull;
    request(1);assert(native_xigua_ims2[2]==94 && !native_xigua_ims[2]);
    request(0,255);assert(native_xigua_ims[2]==94);
    request(0,0);assert(native_xigua_ims[2]==94);
    request();assert(!native_xigua_ims[2]);request();assert(!native_xigua_ims[2]);
    request(0,7,10);assert(native_xigua_ims[2]==23);
    setup();answer(QmWdsStart);marbleIms::poll();answer(QmWdsStatus);
    marbleIms::poll();answer(QmWdsSettings);marbleIms::poll();
    assert(native_xigua_ims[28]==1 && native_xigua_ims[23] && native_xigua_ims[3]==1);
    uint8_t v6[1432]={0x60,0,0,0,5,0x70};
    QmQmapFrame f={0,5,v6,sizeof v6,6};
    assert(mwDedicatedIms(f,marbleIms::imsdcm_pdp[0],xiguaEpoch,marbleIms::imsdcm_packet_epoch(),marbleIms::tftp.ports.current,0,62));
    assert(!mwDedicatedIms(f,marbleIms::imsdcm_pdp[0],xiguaEpoch+1,marbleIms::imsdcm_packet_epoch(),marbleIms::tftp.ports.current,0,62));
    assert(!mwDedicatedIms(f,marbleIms::imsdcm_pdp[0],xiguaEpoch,marbleIms::imsdcm_packet_epoch(),marbleIms::tftp.ports.current,0,63));
    uint8_t v6_over[1433]={0x60,0,0,0,5,0x71};
    QmQmapFrame f_over={0,5,v6_over,sizeof v6_over,6};
    assert(!mwDedicatedIms(f_over,marbleIms::imsdcm_pdp[0],xiguaEpoch,marbleIms::imsdcm_packet_epoch(),marbleIms::tftp.ports.current,0,62));
    assert(wire.src==kImsDcmPort && wire.data[0]==4 && !cbd_rd32(wire.data+10));
    uint32_t len=0;const auto *a=cbd_find(wire.data,wire.n,0x11,&len);
    const char addr[]="2001:db8:0:0:0:0:0:1";
    assert(a && len==sizeof(addr)+4 && a[4]==sizeof(addr)-1 && !memcmp(a+5,addr,a[4]));
    uint8_t stop[]={0,1,0,0x21,0,4,0,1,1,0,1};
    marbleImsDcmReceive(0,49,stop,sizeof stop);assert(native_xigua_ims[2]==48);
    if (tray) {
        native_xigua_uim[3]=0;
        native_xigua_socket_cookie[0]=0x200000000ull;
        marbleIms::poll();
        assert(marbleIms::imsdcm_pdp[0].closing && !native_xigua_ims[26]);
        assert(native_xigua_ims[33] && !native_xigua_ims[34] && !closed);
    } else {
        marbleImsDcmReceive(0,48,stop,sizeof stop);assert(native_xigua_ims[27]==1);
    }
    assert(!mwDedicatedIms(f,marbleIms::imsdcm_pdp[0],xiguaEpoch,marbleIms::imsdcm_packet_epoch(),marbleIms::tftp.ports.current,0,62));
    if (!verifyStop) {
        marbleIms::poll();answer(QmWdsStop);marbleIms::poll();
    } else {
        // A carrier reload may already have dropped the bearer. Confirm that
        // the same client reports disconnected before permitting another START.
        marbleIms::poll();
        assert(cbd_rd16(wire.data+3)==QmWdsStop);
        const unsigned saved=wire.src;
        uint8_t err[]={2,0,0,0x21,0,7,0,2,4,0,1,0,26,0};
        cbd_wr16(err+1,cbd_rd16(wire.data+1));
        marbleIms::receive(saved,0,62,err,sizeof err);
        marbleIms::poll();marbleIms::poll();
        assert(wire.src==saved && cbd_rd16(wire.data+3)==QmWdsStatus && !closed);
        assert(!native_xigua_ims[23] && native_xigua_ims[17]);
        uint8_t off[]={2,0,0,0x22,0,11,0,2,4,0,0,0,0,0,1,1,0,1};
        cbd_wr16(off+1,cbd_rd16(wire.data+1));
        marbleIms::receive(saved,0,62,off,sizeof off);
        marbleIms::poll();
    }
    assert(closed==1 && !native_xigua_ims[26] && !native_xigua_ims[23]);
    if (tray) {
        const auto previous=marbleIms::tftp.issued;
        assert(marbleIms::retired[0].epoch==xiguaEpoch && !marbleIms::retired[1].epoch);
        marbleImsDcmReceive(0,49,stop,sizeof stop);assert(native_xigua_ims[2]==48);
        uint8_t explicitStop[]={0,2,0,0x21,0,11,0,1,1,0,1,0x10,4,0,2,0,0,0};
        marbleImsDcmReceive(0,48,explicitStop,sizeof explicitStop);assert(native_xigua_ims[2]==48);
        explicitStop[14]=1;
        marbleImsDcmReceive(0,48,explicitStop,sizeof explicitStop);
        assert(!native_xigua_ims[2] && native_xigua_ims[27]==1 && closed==1);
        marbleImsDcmReceive(0,48,stop,sizeof stop);
        assert(!native_xigua_ims[2] && native_xigua_ims[27]==2 && closed==1);
        assert(!marbleIms::imsdcm_pdp[0].accepted && !marbleIms::client(0).current);
        now+=30000;
        marbleImsDcmReceive(0,48,stop,sizeof stop);
        assert(native_xigua_ims[2]==48 && !marbleIms::retired[0].epoch);
        native_xigua_socket_cookie[0]=0x300000101ull;
        native_xigua_uim[3]=1;
        request(0,7,11);setup();answer(QmWdsStart);marbleIms::poll();answer(QmWdsStatus);
        marbleIms::poll();answer(QmWdsSettings);marbleIms::poll();
        assert(native_xigua_ims[23] && !native_xigua_ims[26] && native_xigua_ims[28]==2);
        assert(marbleIms::tftp.issued==previous+1 && !native_xigua_ims2[28]);
        // A real peer loss must still quarantine a possibly live handle.
        ++xiguaEpoch;marbleIms::poll();
        assert(native_xigua_ims[26] && native_xigua_ims[34]);
        request(0,7,12);assert(!native_xigua_ims[26] && !native_xigua_ims[2]);
        puts("PASS tray: STOP, NO_EFFECT, disconnected readback, late deactivation, fresh IMS, real peer loss");
        return 0;
    }
    request(0,7,11);setup();now+=60000;marbleIms::poll();
    assert(closed==2 && native_xigua_ims[26] && native_xigua_ims[34] && native_xigua_ims[4]);
    request(0,7,12);assert(native_xigua_ims[2]==23 && native_xigua_ims[28]==2);
    puts("PASS upstream IMS DCM IPv6, mux isolation, duplicate, release and ambiguous Start");
}
