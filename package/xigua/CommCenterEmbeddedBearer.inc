/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* One IPv4 bearer on the existing bridge and packet interface. */
#include "QcomModemCellularConfig.h"
#include "QcomModemWdsBearerQuery.h"
#include "QcomModemWdsSession.h"

namespace {
constexpr uint32_t kRatRetryDelayMs=3000;
constexpr unsigned kRatRetryLimit=2;
constexpr unsigned kQmiCallFailed=14;
constexpr unsigned kVerboseCm=3;
constexpr int kCmUeRatChange=1014;
struct EmbeddedBearer {
    QmWdsSession session;
    QmWdsBearerQuery bearer;
    uint64_t epoch;
    uint32_t last_publish;
    uint32_t retry_after;
    unsigned start_retries;
    bool admitted,closing,closed,published;
    int error;
};
EmbeddedBearer bb_embedded;
void bb_embedded_withdraw_ifnet();
bool bb_embedded_active();
bool bb_attach_before_bearer(uint32_t now);

bool bb_embedded_nr(uint32_t now)
{
    // This boot publishes at most one connected WDS session.
    return qm_wds_bearer_query_is_nr(&bb_embedded.bearer,bb_embedded.epoch,1,
        bb_embedded_active(),now);
}

bool bb_embedded_bearer_fresh(uint32_t now)
{
    const auto &q = bb_embedded.bearer;
    return !q.disabled && q.valid && q.epoch == bb_embedded.epoch && q.generation == 1 &&
        bb_embedded_active() && now >= q.last_ms && now >= q.verified_ms &&
        now - q.verified_ms < 10000 && q.current.network == 0 &&
        !(q.current.service_options & UINT64_C(0x800)) &&
        (q.current.rat == 3 || bb_embedded_nr(now));
}

bool bb_embedded_selected()
{
    static int selected=-1;
    if(selected>=0)return selected;
    DTEntry chosen;
    const void *data=nullptr;
    unsigned bytes=0,value=0;
    if(SecureDTLookupEntry(nullptr,"/chosen",&chosen)==kSuccess&&
       SecureDTGetProperty(chosen,"xigua-cc-embedded-bearer",&data,&bytes)==kSuccess&&
       data&&bytes==sizeof value)memcpy(&value,data,sizeof value);
    selected=value==1;
    return selected;
}

bool bb_embedded_host_allowed(uint32_t service,const uint8_t *sdu,unsigned bytes)
{
    if(!bb_embedded_selected()||service!=CBD_SVC_WDS||bytes<7||sdu[0]!=0)return true;
    switch(cbd_rd16(sdu+3)){
    case 0xc8: {
        // 24A446 CommCenter pushes the carrier attach APN before DMS Online.
        // Keep the stock request intact until our WDS session owns the bearer.
        if(bb_embedded.session.epoch||bb_embedded.start_retries||
           !bb_xigua_alias_allowed()||!cbd_sdu_ok(sdu,bytes))return false;
        static unsigned reports;
        if(reports++<8)printf("XIGUA baseband: stock WDS attach APN forwarded\n");
        return true;
    }
    case 0x01: case 0x03: case 0x22: case 0x2a: case 0x2b: case QmWdsSettings:
    case 0x30: case 0x37: case QmWdsFamily: case 0x85: case 0x91:
    case QmWdsBindMux: case QmWdsBindSubscription: case QmWdsGetSubscription: case 0xcd:
    case 0x555b: case 0x5564:
        return true;
    default:
        return false;
    }
}

bool bb_embedded_reply(const cbq_result &r,uint32_t node,uint32_t peer,const uint8_t *sdu,unsigned bytes)
{
    auto &s=bb_embedded.session;
    if(!s.epoch||r.service!=CBD_SVC_WDS||r.local_port!=s.local)return false;
    if(bb_embedded.closed||!sdu||bytes<7||node!=s.node||peer!=s.port)return true;
    if(cbd_rd16(sdu+3)==0x91){
        auto &q=bb_embedded.bearer;
        if(!q.epoch||sdu[0]!=2||cbd_rd16(sdu+1)!=q.transaction)return true;
        const uint32_t now=bb_now_ms();
        const int rc=qm_wds_bearer_query_receive(&q,bb_embedded.epoch,1,bb_embedded_active(),
            r.local_port,node,peer,sdu,bytes,now);
        if(rc!=QmUnrelated)
            printf("XIGUA embedded bearer: current=%u network=%u rat=%u so=%llx NR=%u rc=%d time_ms=%u\n",
                q.valid,q.valid?q.current.network:0,q.valid?q.current.rat:0,
                (unsigned long long)(q.valid?q.current.service_options:0),bb_embedded_nr(now),rc,now);
        return true;
    }
    if(sdu[0]==4){
        QmWdsPacketStatus status={};
        if(s.ready&&!qm_wds_packet_status_decode(0,sdu,bytes,&status)){
            if(status.state!=2||status.reconfigure)bb_embedded.closing=true;
        }
        return true;
    }
    const uint32_t now=bb_now_ms();
    const int rc=qm_wds_session_receive(&s,bb_embedded.epoch,bb_embedded.admitted,
        r.local_port,node,peer,sdu,bytes,now);
    if(rc!=QmUnrelated){
        printf("XIGUA embedded bearer: reply id=%x rc=%d remote=%u phase=%u ready=%u stopped=%u end=%u verbose=%u/%d\n",
            s.message,rc,s.last_reply.error,s.phase,s.ready,s.stopped,s.last_reply.call_end,
            s.last_reply.verbose_type,s.last_reply.verbose_reason);
        // The explicit RAT-change refusal means Start returned no handle.
        // Keep ambiguous timeouts and all other failures on the close path.
        if(rc==QmRemoteError&&s.message==QmWdsStart&&s.last_reply.error==kQmiCallFailed&&
           s.last_reply.verbose_type==kVerboseCm&&s.last_reply.verbose_reason==kCmUeRatChange&&
           !s.handle&&!s.started&&!s.uncertain&&!bb_embedded.closing&&
           bb_embedded.start_retries<kRatRetryLimit&&bb_cellular_has_time(now,kWdsSetupLeadMs+kRatRetryDelayMs)){
            bb_embedded.retry_after=now+kRatRetryDelayMs;
            ++bb_embedded.start_retries;
            printf("XIGUA embedded bearer: RAT-change retry=%u after=%u\n",
                bb_embedded.start_retries,bb_embedded.retry_after);
        }else if(rc&&!bb_embedded.error)bb_embedded.error=rc;
    }
    return true;
}

void bb_embedded_poll()
{
    if(!bb_embedded_selected()||bb_embedded.closed)return;
    const uint32_t now=bb_now_ms();
    auto &s=bb_embedded.session;
    const bool allow_setup=bb_cellular_has_time(now,kWdsSetupLeadMs);
    const cbq_server *peer=cbq_server_find(&bb_qmux,CBD_SVC_WDS);
    if(!s.epoch){
        if(!allow_setup){bb_embedded.closed=true;return;}
#if defined(XIGUA_COMMCENTER_NR_TRIAL)
        if(!bb_nr_ready())return;
#endif
        if(!peer||!bb_embedded.admitted||!bb_embedded.epoch||
           bb_dds.phase!=DdsActive||!bb_dds.wwan_ready)return;
        if(!bb_attach_before_bearer(now))return;
        int slot=cbq_client_alloc(&bb_qmux,CBQ_INTERNAL,CBD_SVC_WDS);
        if(slot<0){bb_embedded.error=ENOSPC;bb_embedded.closed=true;return;}
        QmWdsConfig config={};
        config.subscription=2;
        config.endpoint_type=4;
        config.interface_number=1;
        config.mux_id=1;
        config.ip_family=4;
        config.technology_preference=1;
        config.call_type_present=1;
        config.call_type=1;
        config.query_embedded_profile=1;
        int rc=qm_wds_session_begin(&s,&config,bb_embedded.epoch,CBQ_PORT_BASE+(unsigned)slot,
            peer->node,peer->port,0x7900,now);
        if(!rc)rc=qm_wds_session_require_connected(&s);
        if(rc){bb_embedded.error=rc;bb_embedded.closed=true;return;}
        printf("XIGUA embedded bearer: IPv4 mux 1 on verified secondary data subscription\n");
    }
    if(!bb_embedded.admitted||!peer||peer->node!=s.node||peer->port!=s.port||
       s.epoch!=bb_embedded.epoch){
        qm_wds_session_peer_lost(&s);
        bb_embedded.closed=true;
        printf("XIGUA embedded bearer: lost peer or epoch uncertain=%u\n",s.uncertain);
        return;
    }
    if(bb_embedded.retry_after){
        if(!allow_setup||bb_dds.phase!=DdsActive){
            bb_embedded.retry_after=0;
        }else{
            if(now<bb_embedded.retry_after||!bb_dds.wwan_ready)return;
            cbq_client_free(&bb_qmux,s.local-CBQ_PORT_BASE);
            s={};
            bb_embedded.retry_after=0;
            return;
        }
    }
    qm_wds_session_tick(&s,bb_embedded.epoch,1,now);
    constexpr unsigned needed=QmWdsV4Address|QmWdsV4Gateway|QmWdsV4Mask|QmWdsV4Dns1|QmWdsMtu;
    if(s.ready&&((s.settings.present&needed)!=needed||s.settings.mtu<1280||s.settings.mtu>CBP_MTU))
        bb_embedded.error=EINVAL;
    if(!bb_cellular_has_time(now,kWdsStopLeadMs)||bb_dds.phase!=DdsActive||s.failed||bb_embedded.error||
       (s.ready&&(!bb_dds.wwan_ready||bb_dds.registration!=1||bb_dds.ps_attach!=1)))
        bb_embedded.closing=true;
    if(s.phase==QmWdsSessionStart&&!s.pending&&!bb_cellular_has_time(now,kWdsStopLeadMs+60000))
        bb_embedded.closing=true;
    if(bb_embedded.closing&&!s.pending){
        if(s.handle&&!s.stop_attempted){
            if(qm_wds_session_stop(&s,bb_embedded.epoch,1,now))bb_embedded.closed=true;
        }else{
            bb_embedded.closed=true;
        }
    }
    if(bb_embedded.closed){
        printf("XIGUA embedded bearer: closed stopped=%u handle=%u uncertain=%u error=%d\n",
            s.stopped,s.handle!=0,s.uncertain,bb_embedded.error?bb_embedded.error:s.result);
        return;
    }
    if(bb_embedded_active()){
        auto &q=bb_embedded.bearer;
        if(!q.epoch&&qm_wds_bearer_query_begin(&q,s.epoch,s.local,s.node,s.port,0x8100,now))
            return;
        uint8_t query[7];
        // One GET per five seconds until the owner starts closing WDS.
        const uint32_t max_queries = 1 + (bb_cellular_deadline - kWdsStopLeadMs) / 5000;
        const unsigned bytes = (unsigned)qm_wds_bearer_query_next_with_limit(
            &q, s.epoch, 1, 1, now, max_queries, query, sizeof query);
        if(bytes){
            const bool queued=bb_queue_tx(s.local,s.node,s.port,query,bytes);
            qm_wds_bearer_query_sent(&q,queued?0:ENOSPC,now);
        }
        return;
    }
#if defined(XIGUA_COMMCENTER_NR_TRIAL)
    if(!bb_embedded.closing&&s.phase==QmWdsSessionStart&&!s.pending&&!bb_nr_ready())return;
#endif
    uint8_t request[160];
    const unsigned bytes=(unsigned)qm_wds_session_next(&s,bb_embedded.epoch,1,now,request,sizeof request);
    if(!bytes)return;
    const bool queued=bb_queue_tx(s.local,s.node,s.port,request,bytes);
    qm_wds_session_sent(&s,bb_embedded.epoch,1,queued?0:ENOSPC,now);
    printf("XIGUA embedded bearer: request id=%x queued=%u\n",s.message,queued);
}

bool bb_embedded_active()
{
    return bb_embedded.session.ready&&!bb_embedded.closing&&!bb_embedded.closed;
}

void bb_embedded_publish(uint32_t index,uint64_t rx,uint64_t tx)
{
    if(!bb_embedded_selected()||!bb_embedded.epoch||!index)return;
    const bool ready=bb_embedded_active();
    if(!ready&&!bb_embedded.published)return;
    const uint32_t now=bb_now_ms();
    if(ready&&bb_embedded.published&&now-bb_embedded.last_publish<250)return;
    const auto &settings=bb_embedded.session.settings;
    const uint32_t radio[]={bb_dds.registration,bb_dds.ps_attach,0,ready?2u:1u,0,
        ready?(bb_embedded_nr(now)?2u:0u):1u};
    const int rc=qm_cellular_config_publish(bb_embedded.epoch,index,settings.mtu,ready?1u:0u,
        &settings,nullptr,radio,now,rx,tx,0,0);
    if(rc){bb_embedded.error=rc;return;}
    bb_embedded.published=ready;
    bb_embedded.last_publish=now;
}
}

/* The existing MPSS owner calls this before taking the bridge lock. */
extern "C" void xigua_baseband_embedded_context(uint64_t epoch,unsigned admitted,uint64_t owner_deadline_ms)
{
    bb_embedded.epoch=epoch;
    const uint32_t limit=owner_deadline_ms>UINT32_MAX?0:static_cast<uint32_t>(owner_deadline_ms);
    if(limit!=bb_cellular_deadline){
        bb_cellular_deadline=limit;
        if(limit&&bb_embedded_selected())
            printf("XIGUA embedded bearer: owner_deadline=%u stop_before_ms=%u restore_before_ms=%u\n",
                   limit,kWdsStopLeadMs,kDdsRestoreLeadMs);
    }
    bb_embedded.admitted=admitted==1&&limit!=0;
    if(!bb_embedded.admitted&&bb_embedded.session.epoch&&!bb_embedded.closed){
        qm_wds_session_peer_lost(&bb_embedded.session);
        bb_embedded.closed=true;
        bb_embedded_withdraw_ifnet();
        printf("XIGUA embedded bearer: transport lost uncertain=%u\n",bb_embedded.session.uncertain);
    }
}

extern "C" const uint32_t xigua_commcenter_embedded_bearer_version=1;
