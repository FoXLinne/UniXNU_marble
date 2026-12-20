/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Included after the existing IPA/WDS/ifnet definitions. No second firmware,
 * IRQ, SMMU or GSI owner is created. Only the MPSS polling worker calls it. */
#include "BasebandOwnerPolicy.h"
#include "XiguaBasebandQrtr.h"
#include "QcomModemQmap.h"
#include "XiguaBasebandTx.h"
#ifndef XIGUA_MODEM_UIM_ANY_READY
#define XIGUA_MODEM_UIM_ANY_READY 1
static inline int xigua_modem_uim_any_ready(const QmStatus *u, unsigned sample) {
    if (!u || !u->cards || u->cards > 5) return 0;
    unsigned present = 0, ready = 0;
    const unsigned slots = u->cards < 2 ? u->cards : 2;
    for (unsigned s = 0; s < slots; ++s) {
        if (u->card_state[s] != 1) continue;
        ++present;
        if (!u->application_count[s] || u->application_count[s] > 8) continue;
        unsigned gw = u->provisioning_index[s == 0 ? 0 : 2], app = gw & 0xff;
        if ((gw >> 8) == s && app < u->application_count[s] &&
            u->application_state[s][app] == 7) ++ready;
    }
    if (present) return ready == present || sample >= 6;
    return sample >= 2;
}
#endif
using XiguaBasebandReceiver=void (*)(uint32_t,const uint8_t *,uint32_t,uint32_t);
#if defined(XIGUA_COMMCENTER_EMBEDDED_BEARER)
extern "C" void xigua_baseband_embedded_context(uint64_t,unsigned,uint64_t);
#include "XiguaBasebandControlContext.h"
#endif
static struct {
    unsigned selected,initialized,published,busy,uim_ready,uim_samples;
    int error;
    uint64_t epoch,last_report,next_uim,tx_packets,rx_packets,rx_bad,qmi_tx,qmi_rx,tx_deadline,tx_completed;
    XiguaBasebandQrtr qrtr;
    XiguaBasebandReceiver receiver;
    unsigned servers;
    struct {uint32_t service,instance,node,port;} server[QM_ROUTER_QRTR_MAX_REMOTE];
    uint8_t tx_frames[XiguaBasebandTxBatch][2048];
} baseband;

static int baseband_word(const char *key){
    DTEntry chosen;const void *p=nullptr;unsigned n=0;uint32_t v=0;
    if(SecureDTLookupEntry(nullptr,"/chosen",&chosen)!=kSuccess||SecureDTGetProperty(chosen,key,&p,&n)!=kSuccess)return 0;
    if(!p||n!=4)return -1;memcpy(&v,p,4);return v<=1?(int)v:-1;
}
static int baseband_selected(){return baseband_word("xigua-modem-baseband");}
static int baseband_selection(){
    XiguaBasebandSelection s={};s.enabled=(unsigned)baseband_selected();s.stage=selected_stage;
    s.ipa=(unsigned)baseband_word("xigua-modem-ipa-handshake");s.owned_rx16=(unsigned)baseband_word("xigua-modem-owned-rx16");
    s.wds=(unsigned)baseband_word("xigua-modem-wds");s.cellular=(unsigned)baseband_word("xigua-modem-cellular");
    s.agent=(unsigned)baseband_word("xigua-modem-cellular-network");s.dds=(unsigned)baseband_word("xigua-modem-dds-normal");s.pdc=(unsigned)baseband_word("xigua-modem-pdc");
    return xigua_baseband_selection_valid(&s);
}
static XiguaBasebandOwner baseband_owner(){
    XiguaBasebandOwner s={};s.epoch=baseband.epoch;s.live_epoch=ipa_scm_epoch;
    s.selection_valid=baseband_selection();s.glink=!!glink_up;s.hello=!!router.hello_received;
    s.firmware=!!(auth_ok[0]&&auth_ok[1]);s.lease=!!(ipa_lease_attempted&&!ipa_lease_error);
    s.contexts=!!(ipa_context_attempted&&!ipa_context_error);s.streams=!!(ipa_streams.complete&&ipa_streams.active&&!ipa_streams.error&&!ipa_streams.retired);
    s.gsi=!!(ipa_live.controller.active&&!ipa_live.controller.error&&!ipa_live.controller.closing);
    s.ipa_qmi=!!(ipa_handshake.qmi.ready&&!ipa_handshake.error);s.filters=!!(ipa_filters.notify_complete&&!ipa_filters.error);
    s.private_wds_active=!!(wds.requested||wds.began);s.private_ifnet_attached=!!cellular.attached;
    s.private_agent_started=!!baseband_word("xigua-modem-cellular-network");s.closing=!!stopping();s.failed=!!baseband.error;
    s.independent_wda_readback=!!xigua_baseband_data_format_ready();s.rx_geometry_verified=!!data_port.rx_verified;
    return s;
}
static int baseband_admit(unsigned packets){
    int rc=ipa_handshake_admit(nullptr);if(rc)return rc;
    auto state=baseband_owner();
    if(!xigua_baseband_control_ready(&state))return EAUTH;
    const auto &tx=ipa_live.controller.pipes[3].config,&rx=ipa_live.controller.pipes[2].config;
    if(ipa_live.controller.count!=4||tx.channel!=11||tx.event!=3||!tx.to_gsi||tx.immediate||
       tx.buffers!=8||tx.buffer_bytes!=2048||tx.buffer_iova!=kIpaDmaIova+0x28000||
       rx.channel!=1||rx.event!=2||rx.to_gsi||rx.buffers!=16||rx.buffer_bytes!=2048||rx.buffer_iova!=kIpaDmaIova+0x20000)return EAUTH;
    if(packets&&!xigua_baseband_packet_ready(&state))return EAGAIN;
    return 0;
}
static void baseband_servers();
static void baseband_receive(void *,QmQrtr *,uint32_t local,uint32_t node,uint32_t peer,const uint8_t *body,uint32_t bytes){
    if(!baseband.initialized||baseband.error||baseband_admit(0))return;
    /* A DEL/NEW_SERVER may precede DATA in the same GLINK poll batch. */
    baseband_servers();
    ++baseband.qmi_rx;(void)coachz_baseband_qrtr(local,node,peer,body,bytes);
}
static bool baseband_nas_trace_enabled()
{
    return baseband_word("xigua-nas-wire-trace") == 1;
}

static void baseband_nas_wire(bool receive, const uint8_t *packet, unsigned bytes, int status)
{
    if (bytes < QM_ROUTER_QRTR_HEADER + 7 || xigua_bb_word(packet) != 1 ||
        xigua_bb_word(packet + 4) != QM_ROUTER_QRTR_DATA) return;
    const unsigned size = xigua_bb_word(packet + 20);
    if (size > bytes - QM_ROUTER_QRTR_HEADER || bytes - QM_ROUTER_QRTR_HEADER - size > 3) return;
    const unsigned local = xigua_bb_word(packet + (receive ? 28 : 12));
    if (!xigua_bb_port(local)) return;
    QmQrtrQmiMessage message = {};
    if (qm_router_qmi_parse(packet + QM_ROUTER_QRTR_HEADER, size, &message) ||
        message.type != (receive ? QM_ROUTER_QMI_RESPONSE : QM_ROUTER_QMI_REQUEST) ||
        (message.message != 0x34 && message.message != 0x45 && message.message != 0x20) ||
        !baseband_nas_trace_enabled()) return;

    const bool start = message.message == 0x20;
    if (start && (message.transaction < 0x7900 || message.transaction >= 0x8000)) return;

    const unsigned peer_node = xigua_bb_word(packet + (receive ? 8 : 24));
    const unsigned peer_port = xigua_bb_word(packet + (receive ? 12 : 28));
    for (unsigned i = 0; i < router.remote_count; ++i) {
        const auto &service = router.remote[i];
        if (service.service != (start ? 1u : 3u) || service.node != peer_node || service.port != peer_port) continue;
        static unsigned nas_reports, wds_reports;
        unsigned &reports = start ? wds_reports : nas_reports;
        if (reports++ < (start ? 8u : 64u)) {
            printf("XIGUA27 %s wire: %s msg=%x txn=%u local=%u peer=%u:%u instance=%x bytes=%u rc=%d time_ms=%llu\n",
                   start ? "WDS" : "NAS", receive ? "rx" : "tx", message.message, message.transaction, local,
                   peer_node, peer_port, service.instance, size, status, (unsigned long long)ms());
        }
        return;
    }
}
static int baseband_route(const uint8_t *packet,unsigned bytes){
    if(!baseband_selected()||!baseband.initialized)return 0;
    int rc=xigua_bb_qrtr_receive(&baseband.qrtr,ipa_scm_epoch,packet,bytes);
    baseband_nas_wire(true, packet, bytes, rc);
    if(rc<0&&!baseband.error)baseband.error=EPROTO;
    return rc!=0;
}
static void baseband_send(uint32_t local,uint32_t node,uint32_t peer,const void *body,uint32_t bytes){
    int rc=baseband_admit(0);if(!rc)rc=xigua_bb_qrtr_send(&baseband.qrtr,ipa_scm_epoch,local,node,peer,body,bytes);
    if(rc){if(!baseband.error)baseband.error=EIO;return;}++baseband.qmi_tx;
}
static void baseband_del_client(uint32_t local){
    int rc=baseband_admit(0);if(!rc)rc=xigua_bb_qrtr_del_client(&baseband.qrtr,ipa_scm_epoch,local);
    if(rc&&!baseband.error)baseband.error=EIO;
}
static void baseband_servers(){
    bool same=baseband.servers==router.remote_count;
    for(unsigned i=0;same&&i<router.remote_count;++i){const auto &a=baseband.server[i];const auto &b=router.remote[i];
        same=a.service==b.service&&a.instance==b.instance&&a.node==b.node&&a.port==b.port;}
    if(same)return;
    for(unsigned i=0;i<baseband.servers;++i){const auto &old=baseband.server[i];bool found=false;
        for(unsigned j=0;j<router.remote_count;++j){const auto &s=router.remote[j];
            if(old.service==s.service&&old.instance==s.instance&&old.node==s.node&&old.port==s.port){found=true;break;}}
        if(!found)coachz_baseband_del_server(old.service,old.node,old.port);
    }
    for(unsigned i=0;i<router.remote_count;++i){const auto &s=router.remote[i];
        coachz_baseband_new_server(s.service,s.instance,s.node,s.port);
        baseband.server[i]={s.service,s.instance,s.node,s.port};
    }baseband.servers=router.remote_count;
}
static int baseband_input(const uint8_t *data,unsigned bytes){
    if(!baseband.published||!baseband.receiver||baseband_admit(1))return 0;
    size_t offset=0;QmQmapFrame frame={};int rc;
    while((rc=qm_qmap_next(data,bytes,&offset,&frame))==0){
        if(frame.command){++baseband.rx_bad;baseband.error=ENOTSUP;return 0;}
        if(frame.mux<1||frame.mux>4||frame.bytes>1500){++baseband.rx_bad;continue;}
        baseband.receiver(frame.mux,frame.data,(uint32_t)frame.bytes,frame.family);++baseband.rx_packets;
    }
    if(rc!=QmQmapDone)++baseband.rx_bad;return 0;
}
extern "C" unsigned xigua_baseband_tx_capacity(void)
{
    if (!baseband.published || baseband_admit(1) || ipa_live.controller.polling) return 0;
    const auto &tx = ipa_live.controller.pipes[3];
    if (!tx.started || tx.produced < tx.reclaimed) return 0;
    const uint64_t pending = tx.produced - tx.reclaimed;
    if (pending >= tx.config.buffers) return 0;
    const unsigned free_slots = tx.config.buffers - static_cast<unsigned>(pending);
    return free_slots < XiguaBasebandTxBatch ? free_slots : XiguaBasebandTxBatch;
}
extern "C" int xigua_baseband_tx_batch(uint32_t mux, const XiguaBasebandTxPacket *packets, unsigned count)
{
    if (mux < 1 || mux > 4 || !packets || !count || count > XiguaBasebandTxBatch) return EINVAL;
    if (count > xigua_baseband_tx_capacity()) return EBUSY;
    QcomGsiDataPacket encoded[XiguaBasebandTxBatch] = {};
    for (unsigned i = 0; i < count; ++i) {
        const auto &packet = packets[i];
        if (!packet.ip || packet.bytes > 1500 || !qm_ip_packet_family(packet.ip, packet.bytes)) return EINVAL;
        auto &frame = baseband.tx_frames[i];
        const unsigned bytes = (unsigned)qm_qmap_encode((uint8_t)mux, packet.ip, packet.bytes, frame, sizeof frame);
        if (!bytes) return EMSGSIZE;
        encoded[i] = {frame, bytes};
    }
    auto io = ipa_live_io();
    uint64_t token = 0;
    const int status = qcom_gsi_controller_send_batch55(&io, &ipa_live.controller, 3, encoded, count, &token);
    if (status == QcomGsiControllerBusy) return EBUSY;
    if (status) { baseband.error = EIO; return EIO; }
    const auto &tx = ipa_live.controller.pipes[3];
    if (tx.produced - tx.reclaimed == count) baseband.tx_deadline = ms() + 3000;
    baseband.tx_packets += count;
    return 0;
}
static int baseband_send_packet(uint32_t mux, const uint8_t *ip, uint32_t bytes)
{
    const XiguaBasebandTxPacket packet = {ip, bytes};
    return xigua_baseband_tx_batch(mux, &packet, 1);
}
static void baseband_set_receiver(XiguaBasebandReceiver receiver){
    if(!receiver||baseband.receiver&&baseband.receiver!=receiver){baseband.error=EINVAL;return;}
    baseband.receiver=receiver;
}
static void baseband_poll(){
    if(!baseband_selected()||baseband.busy)return;
    baseband.busy=1;struct Scope {~Scope(){baseband.busy=0;}} scope;
    if(!baseband.epoch)baseband.epoch=ipa_scm_epoch;
    if(baseband_admit(0)){
#if defined(XIGUA_COMMCENTER_EMBEDDED_BEARER)
        xigua_baseband_embedded_context(baseband.epoch,0,deadline);
        xigua_baseband_control_context(baseband.epoch,0,deadline);
#endif
        return;
    }
#if defined(XIGUA_COMMCENTER_EMBEDDED_BEARER)
    xigua_baseband_control_context(baseband.epoch,1,deadline);
#endif
    if(!baseband.initialized){
        if(xigua_bb_qrtr_init(&baseband.qrtr,ipa_scm_epoch,router.local_node,router.remote_node,queue_packet,nullptr,baseband_receive,nullptr)){
            baseband.error=EINVAL;return;}
        baseband.initialized=1;
    }
    if(!baseband.uim_ready){
        if(ms()<baseband.next_uim)return;
        baseband.next_uim=ms()+2000;
        if(baseband.uim_samples>=16){baseband.error=ETIMEDOUT;return;}
        int rc=radio_exchange(2,QmUimCards,(uint16_t)(0x7b00+baseband.uim_samples++),0);
        if(rc){baseband.error=rc;return;}
        baseband.uim_ready=xigua_modem_uim_any_ready(&radio_commands[2].status,baseband.uim_samples);
        if(!baseband.uim_ready)return;
    }
    baseband_servers();
    if(!baseband.published){
        const QmStatus &uim=radio_commands[2].status;
#ifdef XIGUA_BASEBAND_SIM_ALIAS
        /* Direct 1:1 physical-to-logical slot mapping for 0, 1, or 2 SIMs and clean hotplug. */
        xigua_commcenter_set_sim_source(0);
#endif
        coachz_baseband_configure(baseband_send,baseband_del_client);baseband.published=1;
        printf("XIGUA baseband: exclusive CommCenter bridge published; UIM cards=%u states=%u/%u gw=%04x/%04x\n",
            uim.cards,uim.card_state[0],uim.card_state[1],uim.provisioning_index[0],uim.provisioning_index[2]);
    }
    const auto &tx=ipa_live.controller.pipes[3];
    if(tx.reclaimed!=baseband.tx_completed){baseband.tx_completed=tx.reclaimed;baseband.tx_deadline=ms()+3000;}
    if(tx.produced>tx.reclaimed&&ms()>=baseband.tx_deadline){baseband.error=ETIMEDOUT;return;}
    if(xigua_baseband_data_format_ready()&&!data_port.rx_verified){int rc=data_port_rx_guard();if(rc){baseband.error=rc;return;}}
    /* One bridge poll can send16 QMI frames plus16 DEL_CLIENT packets. */
    if(!tx_count){
#if defined(XIGUA_COMMCENTER_EMBEDDED_BEARER)
        xigua_baseband_embedded_context(baseband.epoch,baseband_admit(1)==0,deadline);
#endif
        coachz_baseband_poll();
    }
    xigua_baseband_tx_poll();
    if(ms()-baseband.last_report>=20000){
        coachz_baseband_report((unsigned)(ms()/1000));
        printf("XIGUA baseband: qmi=%llu/%llu packets=%llu/%llu RXbad=%llu format=%u geometry=%u error=%d\n",
            (unsigned long long)baseband.qmi_tx,(unsigned long long)baseband.qmi_rx,(unsigned long long)baseband.tx_packets,
            (unsigned long long)baseband.rx_packets,(unsigned long long)baseband.rx_bad,
            (unsigned)xigua_baseband_data_format_ready(),data_port.rx_verified,baseband.error);
        baseband.last_report=ms();
    }
}
