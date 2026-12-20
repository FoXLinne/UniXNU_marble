/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A boot-scoped DDS selection on a bridge-owned DSD client. */
#include <pexpert/device_tree.h>
#include <sys/errno.h>
#include "QcomModemDds.h"

namespace {
enum DdsPhase : uint8_t {DdsIdle,DdsPrior,DdsApply,DdsApplied,DdsActive,DdsBeforeRestore,
                         DdsRestore,DdsRestored,DdsDone,DdsFailed};
struct DdsSelection {
    DdsPhase phase;
    unsigned slot;
    uint32_t node,peer,deadline,registered;
    uint16_t txn;
    bool dsd_verified,ack,indication,foreign,host_switched;
    uint8_t orig_sub,orig_type;
#if defined(XIGUA_COMMCENTER_EMBEDDED_BEARER)
    bool wwan_ready;
#if defined(XIGUA_COMMCENTER_NR_TRIAL)
    uint32_t nr_since,nr_observed,lte_since;
#endif
    uint8_t registration,cs_attach,ps_attach;
#endif
};
DdsSelection bb_dds;
#if defined(XIGUA_COMMCENTER_EMBEDDED_BEARER)
// Leave time for Stop, optional NAS restore, and verified DDS restore before
// the recovery watchdog ends the same MPSS owner's GLINK session.
constexpr uint32_t kDdsRestoreLeadMs = 35000;
constexpr uint32_t kRatRestoreLeadMs = kDdsRestoreLeadMs + 15000;
constexpr uint32_t kWdsStopLeadMs = kRatRestoreLeadMs + 15000;
constexpr uint32_t kWdsSetupLeadMs = kWdsStopLeadMs + 90000;
constexpr uint32_t kDdsSetupLeadMs = kWdsSetupLeadMs + 75000;
uint32_t bb_cellular_deadline;

bool bb_cellular_has_time(uint32_t now, uint32_t lead_ms)
{
    return bb_cellular_deadline > now && bb_cellular_deadline - now > lead_ms;
}
#endif

bool bb_dds_enabled()
{
    static int enabled=-1;
    if(enabled>=0)return enabled;
    DTEntry chosen;
    const void *data=nullptr;
    unsigned size=0,value=0;
    if(SecureDTLookupEntry(nullptr,"/chosen",&chosen)==kSuccess&&
       SecureDTGetProperty(chosen,"xigua-commcenter-temporary-dds",&data,&size)==kSuccess&&
       data&&size==sizeof value)memcpy(&value,data,sizeof value);
    enabled=value==1;
    return enabled;
}

void bb_dds_failed(int error)
{
    printf("XIGUA baseband DDS session: failed phase=%u error=%d\n",bb_dds.phase,error);
    bb_dds.phase=DdsFailed;
}

void bb_dds_send(DdsPhase phase)
{
    const cbq_server *server=cbq_server_find(&bb_qmux,QM_DSD_SERVICE);
    if(!server||server->node!=bb_dds.node||server->port!=bb_dds.peer||
       !bb_qmux.client[bb_dds.slot].used){bb_dds_failed(ECONNRESET);return;}
    const bool switching=phase==DdsApply||phase==DdsRestore;
    const bool apply=phase==DdsApply;
    const uint32_t restore_target=bb_dds.orig_sub==2?2u:1u;
    const uint32_t target=apply?2u:restore_target;
    uint8_t sdu[21];
    const uint16_t txn=++bb_dds.txn;
    const unsigned bytes=(unsigned)(switching?
        qm_dds_temporary_request(txn,target,sdu,sizeof sdu):
        qm_dsd_request(QmDsdCurrent,txn,0,sdu,sizeof sdu));
    bb_dds.phase=phase;
    bb_dds.deadline=bb_now_ms()+(switching?15000:3000);
    bb_dds.ack=bb_dds.indication=false;
    if(!bytes||!bb_queue_tx(CBQ_PORT_BASE+bb_dds.slot,bb_dds.node,bb_dds.peer,sdu,bytes)){
        bb_dds_failed(ENOSPC);
    }else if(switching){
        printf("XIGUA baseband DDS session: temporary SET target=%u restore=%u\n",target,!apply);
    }
}

void bb_dds_observe(const cbq_result &r,uint32_t peer,const uint8_t *sdu,unsigned bytes)
{
    if(bytes<7||cbd_rd16(sdu+5)!=bytes-7||!cbd_sdu_ok(sdu,bytes))return;
    const unsigned message=cbd_rd16(sdu+3);
    if(r.service==3&&sdu[0]==4&&message==0x24){
        unsigned len=0;
        const auto *serving=cbd_find(sdu,bytes,1,&len);
        if(!serving||len<5||len!=5u+serving[4])return;
#if defined(XIGUA_COMMCENTER_EMBEDDED_BEARER)
        bb_dds.registration=serving[0];
        bb_dds.cs_attach=serving[1];
        bb_dds.ps_attach=serving[2];
#endif
        if(serving[0]!=1||serving[2]!=1)return;
        for(unsigned i=0;i<serving[4];++i)
            if(serving[5+i]==8||serving[5+i]==12)bb_dds.registered=bb_now_ms();
        return;
    }
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if(r.service!=QM_DSD_SERVICE||slot>=XIGUA_BB_QRTR_LIFETIME_PORTS)return;
    const auto &binding=bb_dsd_binding[slot];
    if(binding.phase!=DsdVerified||binding.node!=r.node||binding.peer!=peer)return;
    if(sdu[0]==2&&message==QmDsdStatus&&!cbd_error(sdu,bytes)){
        bb_dds.dsd_verified=true;
    }else if(sdu[0]==4&&message==0x26){
        static unsigned reports;
        unsigned len=0;
        const auto *systems=cbd_find(sdu,bytes,0x10,&len);
        if(!systems||!len||systems[0]>15||len!=1u+16u*systems[0])return;
        unsigned rats=0;
        for(unsigned i=0;i<systems[0];++i){
            const auto *system=systems+1+16*i;
            const unsigned rat=cbd_rd32(system+4);
            if(!cbd_rd32(system)&&rat<32)rats|=1u<<rat;
        }
#if defined(XIGUA_COMMCENTER_EMBEDDED_BEARER)
        if(bb_dds.phase==DdsActive)bb_dds.wwan_ready=!!(rats&0x48);
#if defined(XIGUA_COMMCENTER_NR_TRIAL)
        if (bb_dds.phase == DdsActive) {
            if (rats & 0x08) {
                if (!bb_dds.lte_since) bb_dds.lte_since = bb_now_ms();
            } else {
                bb_dds.lte_since = 0;
            }
        }
        if(bb_dds.phase<=DdsActive){
            if(rats&0x40){
                bb_dds.nr_observed=bb_now_ms();
                if(!bb_dds.nr_since)bb_dds.nr_since=bb_dds.nr_observed;
            }else bb_dds.nr_since=bb_dds.nr_observed=0;
        }
#endif
#endif
        if(reports++<12)printf("XIGUA baseband DSD indication: systems=%u rats=%x\n",systems[0],rats);
    }
}

void bb_dds_host_request(const cbq_result &r,const uint8_t *sdu)
{
    if(r.service==QM_DSD_SERVICE&&r.len>=7&&cbd_rd16(sdu+3)==QmDsdSwitch&&!bb_dds_enabled())
        bb_dds.foreign=true;
}

bool __attribute__((minsize)) bb_dds_alias_switch(const cbq_result &r,const uint8_t *sdu)
{
    if(r.service!=QM_DSD_SERVICE||r.len<7||sdu[0]!=0||cbd_rd16(sdu+3)!=QmDsdSwitch||
       (!bb_xigua_alias_allowed()&&!bb_dds_enabled())||!cbd_sdu_ok(sdu,r.len))return false;
    if(bb_dds.phase>=DdsBeforeRestore){
        bb_signal_unavailable(r,sdu);
        return true;
    }
    uint32_t sub_len=0;
    const uint8_t *sub_v=cbd_find(sdu,r.len,1,&sub_len);
    if(!sub_v||sub_len!=4)return false;
    const uint32_t logical=cbd_rd32(sub_v);
    if(logical!=1u&&logical!=2u)return false;
    const uint32_t physical=bb_xigua_alias_allowed()?(3u-logical):logical;
    const uint16_t txn=(uint16_t)cbd_rd16(sdu+1);
    uint8_t req[21];
    const size_t bytes=qm_dds_temporary_request(txn,physical,req,sizeof req);
    if(!bytes||!bb_queue_tx(r.local_port,r.node,r.port,req,(uint32_t)bytes)){
        bb_signal_unavailable(r,sdu);
        return true;
    }
    bb_dds.host_switched=true;
    static unsigned sw_reports;
    if(sw_reports++<16)
        printf("XIGUA baseband DDS switch: cid=%u txn=%u logical=%u physical=%u temporary=1\n",
               r.cid,txn,logical,physical);
    return true;
}

bool bb_dds_reply(const cbq_result &r,const uint8_t *sdu,unsigned bytes)
{
    if(bb_dds.phase==DdsIdle||r.service!=QM_DSD_SERVICE||
       r.local_port!=CBQ_PORT_BASE+bb_dds.slot)return false;
    if(bytes<7||r.node!=bb_dds.node)return true;
    const auto phase=bb_dds.phase;
    const uint16_t message=cbd_rd16(sdu+3);
    if(phase==DdsApply||phase==DdsRestore){
        if(message!=QmDsdSwitch)return true;
        if(sdu[0]==4){
            uint32_t result=0;
            const int rc=qm_dds_indication(sdu,bytes,&result);
            if(rc||result){bb_dds_failed(rc?rc:EPROTO);return true;}
            bb_dds.indication=true;
        }else if(sdu[0]==2&&cbd_rd16(sdu+1)==bb_dds.txn){
            QmDsdReply reply={};
            const int rc=qm_dsd_response(message,bb_dds.txn,sdu,bytes,&reply);
            if(rc){bb_dds_failed(rc);return true;}
            bb_dds.ack=true;
        }
        if(bb_dds.ack&&bb_dds.indication)bb_dds_send(phase==DdsApply?DdsApplied:DdsRestored);
        return true;
    }
    if(sdu[0]!=2||message!=QmDsdCurrent||cbd_rd16(sdu+1)!=bb_dds.txn)return true;
    if(phase!=DdsPrior&&phase!=DdsApplied&&phase!=DdsBeforeRestore&&phase!=DdsRestored)return true;
    QmDsdReply reply={};
    const int rc=qm_dsd_response(message,bb_dds.txn,sdu,bytes,&reply);
    if(rc||!(reply.present&QmDsdHaveSwitchType)){bb_dds_failed(rc?rc:EPROTO);return true;}
    printf("XIGUA baseband DDS session: readback phase=%u subscription=%u type=%u\n",
           phase,reply.subscription,reply.switch_type);
    const bool original=reply.subscription==1&&reply.switch_type==QmDdsNormal;
    const bool temporary=reply.subscription==2&&reply.switch_type==QmDdsTemporary;
    if(phase==DdsPrior){
        if(reply.subscription==1||reply.subscription==2){
            bb_dds.orig_sub=(uint8_t)reply.subscription;
            bb_dds.orig_type=(uint8_t)reply.switch_type;
        }
        if(!bb_xigua_alias_allowed()){
            /* In 1:1 dual-SIM mode, CommCenter owns temporary DDS choice; restore orig_sub at shutdown. */
            bb_dds.phase=DdsActive;
        }else if(reply.subscription==2)bb_dds.phase=(reply.switch_type==QmDdsTemporary)?DdsActive:DdsDone;
        else if(original&&!bb_dds.foreign&&bb_xigua_alias_allowed())bb_dds_send(DdsApply);
        else bb_dds_failed(EAUTH);
    }else if(phase==DdsApplied){
        if(temporary){
            bb_dds.phase=DdsActive;
#if defined(XIGUA_COMMCENTER_NR_TRIAL)
            // The verified secondary DSD client can report before DDS readback.
            if(bb_dds.nr_observed&&bb_now_ms()-bb_dds.nr_observed<=5000)bb_dds.wwan_ready=true;
            else bb_dds.nr_since=bb_dds.nr_observed=0;
#endif
        }else bb_dds_failed(EIO);
    }else if(!bb_xigua_alias_allowed()){
        const uint32_t want=bb_dds.orig_sub==2?2u:1u;
        if(phase==DdsRestored||(reply.subscription==want&&reply.switch_type==bb_dds.orig_type)){
            bb_dds.phase=DdsDone;
            printf("XIGUA baseband DDS session: original subscription %u restored\n",want);
        }else if(phase==DdsBeforeRestore&&reply.subscription!=want){
            bb_dds_send(DdsRestore);
        }else{
            bb_dds.phase=DdsDone;
            printf("XIGUA baseband DDS session: original subscription %u already active type=%u\n",
                   want,reply.switch_type);
        }
    }else if(original){
        bb_dds.phase=DdsDone;
        printf("XIGUA baseband DDS session: original subscription restored\n");
    }else if(phase==DdsBeforeRestore&&temporary&&!bb_dds.foreign){
        bb_dds_send(DdsRestore);
    }else bb_dds_failed(EAUTH);
    return true;
}

void bb_dds_poll()
{
    if(!bb_dds_enabled()||bb_dds.phase==DdsDone||bb_dds.phase==DdsFailed)return;
    const uint32_t now=bb_now_ms();
#if defined(XIGUA_COMMCENTER_EMBEDDED_BEARER)
    const bool allow_setup = bb_cellular_has_time(now, kDdsSetupLeadMs);
    const bool restore_due = !bb_cellular_has_time(now, kDdsRestoreLeadMs);
#else
    const bool allow_setup = now < 250000u;
    const bool restore_due = now >= 455000u;
#endif
    if(bb_dds.phase==DdsActive){
        if(restore_due){
            if(!bb_xigua_alias_allowed()&&!bb_dds.host_switched)bb_dds.phase=DdsDone;
            else bb_dds_send(DdsBeforeRestore);
        }
        return;
    }
    if(bb_dds.phase!=DdsIdle){
        if(now>=bb_dds.deadline)bb_dds_failed(ETIMEDOUT);
        return;
    }
    const cbq_server *server=cbq_server_find(&bb_qmux,QM_DSD_SERVICE);
    if(!server)return;
    if(bb_xigua_alias_allowed()){
        if(!allow_setup||bb_dds.foreign||!bb_dds.dsd_verified||!bb_dds.registered||
           now-bb_dds.registered>30000u)return;
        bool verified_live=false;
        for(unsigned i=0;i<bb_qmux.modem_slots;++i){
            const auto &client=bb_qmux.client[i];
            const auto &binding=bb_dsd_binding[i];
            if(client.used&&client.service==QM_DSD_SERVICE&&binding.phase==DsdVerified&&
               binding.node==server->node&&binding.peer==server->port){
                verified_live=true;
                break;
            }
        }
        if(!verified_live)return;
    }else{
        /* In 1:1 mode, snapshot original DDS as soon as DSD service is up. */
        if(!allow_setup||bb_dds.foreign)return;
    }
    const int slot=cbq_client_alloc(&bb_qmux,CBQ_INTERNAL,QM_DSD_SERVICE);
    if(slot<0){bb_dds_failed(ENOSPC);return;}
    bb_dds.slot=(unsigned)slot;
    bb_dds.node=server->node;
    bb_dds.peer=server->port;
    bb_dds_send(DdsPrior);
}
}

extern "C" const uint32_t xigua_commcenter_temporary_dds_version=1;
