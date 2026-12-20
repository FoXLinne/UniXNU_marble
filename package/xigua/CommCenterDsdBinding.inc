/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Bind CommCenter's real DSD client to the sole ready USIM. No DDS SET. */
#include "QcomModemDsd.h"

namespace {
constexpr uint16_t kDsdBindTxn=0xfffc,kDsdGetTxn=0xfffb,kDsdCurrentTxn=0xfffa,kDsdStatusTxn=0xfff9;
constexpr unsigned kDsdStatusRegister=0x25,kDsdSecondary=2,kDsdTimeoutMs=3000;
enum DsdPhase : uint8_t {DsdIdle,DsdBind,DsdReadback,DsdVerified,DsdRefused,DsdExplicit,
                         DsdExplicitBind,DsdExplicitReadback};
struct DsdBinding {
    uint32_t node,peer,start;
    DsdPhase phase;
    bool issued,current,explicit_binding,explicit_probe;
    uint16_t explicit_txn;
    unsigned count;
    struct { unsigned bytes; uint8_t body[11]; } requests[4];
};
DsdBinding bb_dsd_binding[XIGUA_BB_QRTR_LIFETIME_PORTS];
unsigned bb_dsd_pending;

bool bb_dsd_send(unsigned slot,uint16_t message,uint16_t txn)
{
    auto &state=bb_dsd_binding[slot];
    uint8_t request[14];
    const unsigned bytes=(unsigned)qm_dsd_request(message,txn,kDsdSecondary,request,sizeof request);
    state.start=bb_now_ms();
    return bytes&&bb_queue_tx(CBQ_PORT_BASE+slot,state.node,state.peer,request,bytes);
}

void bb_dsd_finish(unsigned slot,bool verified)
{
    auto &state=bb_dsd_binding[slot];
    const auto &client=bb_qmux.client[slot];
    state.phase=verified?DsdVerified:DsdRefused;
    --bb_dsd_pending;
    if(client.used&&client.service==QM_DSD_SERVICE){
        const cbq_server *server=cbq_server_find(&bb_qmux,QM_DSD_SERVICE);
        const bool ready=verified&&server&&server->node==state.node&&server->port==state.peer&&bb_xigua_alias_allowed();
        for(unsigned i=0;i<state.count;++i){
            const auto &request=state.requests[i];
            const cbq_result r={CBQ_TO_MODEM,request.bytes,state.node,state.peer,CBQ_PORT_BASE+slot,
                                client.channel,client.service,client.cid};
            if(!ready||!bb_queue_tx(r.local_port,r.node,r.port,request.body,request.bytes))
                bb_signal_unavailable(r,request.body);
        }
        printf("XIGUA baseband DSD subscription: cid=%u verified=%u held=%u\n",client.cid,ready,state.count);
        if(ready)state.current=bb_dsd_send(slot,QmDsdCurrent,kDsdCurrentTxn);
    }
    state.count=0;
}

bool bb_dsd_request(const cbq_result &r,const uint8_t *sdu)
{
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if(r.service!=QM_DSD_SERVICE||slot>=XIGUA_BB_QRTR_LIFETIME_PORTS||r.len<7)return false;
    auto &state=bb_dsd_binding[slot];
    const unsigned msg=cbd_rd16(sdu+3),txn=cbd_rd16(sdu+1);
    if((state.issued&&((msg==QmDsdBind&&txn==kDsdBindTxn)||(msg==QmDsdGetBinding&&txn==kDsdGetTxn)||
                      (msg==QmDsdCurrent&&txn==kDsdCurrentTxn)))||
       (state.explicit_probe&&msg==QmDsdStatus&&txn==kDsdStatusTxn)){
        bb_signal_unavailable(r,sdu);
        return true;
    }
    if(msg==QmDsdBind){
        if(state.phase==DsdBind||state.phase==DsdReadback)bb_dsd_finish(slot,false);
        state.phase=DsdExplicit;
        state.explicit_binding=true;
        // xbs_request aliases logical primary (1) <-> physical secondary (2)
        // when alias is active, so DATA.QMI.dsd.1 (logical 1) binds to real SIM 2.
        uint32_t sub_len=0;
        const uint8_t *sub_v=cbd_find(sdu,r.len,1,&sub_len);
        if(!state.explicit_probe&&bb_xigua_alias_allowed()&&sub_v&&sub_len==4&&
           cbd_rd32(sub_v)==1u){
            state.node=r.node;
            state.peer=r.port;
            state.explicit_txn=txn;
            state.start=bb_now_ms();
            state.phase=DsdExplicitBind;
        }
        return false;
    }
    if(state.explicit_binding)return false;
    if(!((msg==QmDsdStatus&&r.len==7)||(msg==kDsdStatusRegister&&r.len==11))||
       !cbd_sdu_ok(sdu,r.len)||state.phase==DsdExplicit)return false;
    if(state.phase==DsdVerified&&state.node==r.node&&state.peer==r.port&&bb_xigua_alias_allowed())return false;
    if(state.phase==DsdIdle){
        if(!bb_xigua_alias_allowed())return false;
        state.node=r.node;
        state.peer=r.port;
        state.phase=DsdBind;
        ++bb_dsd_pending;
        state.issued=bb_dsd_send(slot,QmDsdBind,kDsdBindTxn);
        if(!state.issued)bb_dsd_finish(slot,false);
    }
    if((state.phase!=DsdBind&&state.phase!=DsdReadback)||state.node!=r.node||state.peer!=r.port||
       state.count==sizeof state.requests/sizeof state.requests[0]){
        bb_signal_unavailable(r,sdu);
        return true;
    }
    auto &request=state.requests[state.count++];
    request.bytes=r.len;
    memcpy(request.body,sdu,r.len);
    return true;
}

bool bb_dsd_reply(const cbq_result &r,uint32_t node,uint32_t peer,const uint8_t *sdu,uint32_t bytes)
{
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if(r.service!=QM_DSD_SERVICE||slot>=XIGUA_BB_QRTR_LIFETIME_PORTS||bytes<7||sdu[0]!=2)return false;
    auto &state=bb_dsd_binding[slot];
    const uint16_t msg=cbd_rd16(sdu+3),txn=cbd_rd16(sdu+1);
    const bool same=node==state.node&&peer==state.peer;
    if(msg==QmDsdStatus){
        static unsigned reports;
        if(reports++<12){
            QmDsdReply reply={};
            int rc=qm_dsd_response(msg,txn,sdu,bytes,&reply);
            unsigned rats=0;
            for(unsigned i=0;i<reply.count;++i)
                if(reply.systems[i].network==0&&reply.systems[i].rat<32)rats|=1u<<reply.systems[i].rat;
            printf("XIGUA baseband DSD status: cid=%u verified=%u rc=%d systems=%u rats=%x\n",
                   r.cid,state.phase==DsdVerified&&same,rc,reply.count,rats);
        }
        return state.explicit_probe&&txn==kDsdStatusTxn;
    }
    if(state.phase==DsdExplicitBind&&same&&msg==QmDsdBind&&txn==state.explicit_txn){
        QmDsdReply reply={};
        const bool bound=bb_now_ms()-state.start<kDsdTimeoutMs&&bb_xigua_alias_allowed()&&
                         !qm_dsd_response(msg,txn,sdu,bytes,&reply);
        state.phase=DsdExplicit;
        if(bound&&bb_dsd_send(slot,QmDsdGetBinding,kDsdGetTxn)){
            state.issued=state.explicit_probe=true;
            state.phase=DsdExplicitReadback;
        }
        return false;
    }
    if(state.explicit_probe&&msg==QmDsdGetBinding&&txn==kDsdGetTxn){
        if(same&&state.phase==DsdExplicitReadback){
            QmDsdReply reply={};
            const bool verified=bb_now_ms()-state.start<kDsdTimeoutMs&&bb_xigua_alias_allowed()&&
                !qm_dsd_response(msg,txn,sdu,bytes,&reply)&&
                (reply.present&QmDsdHaveSubscription)&&reply.subscription==kDsdSecondary;
            state.phase=verified?DsdVerified:DsdExplicit;
            printf("XIGUA baseband DSD explicit readback: cid=%u verified=%u\n",r.cid,verified);
            if(verified)bb_dsd_send(slot,QmDsdStatus,kDsdStatusTxn);
        }
        return true;
    }
    if(!state.issued)return false;
    if(msg==QmDsdCurrent&&txn==kDsdCurrentTxn){
        if(same&&state.current){
            state.current=false;
            QmDsdReply reply={};
            const int rc=qm_dsd_response(msg,txn,sdu,bytes,&reply);
            printf("XIGUA baseband DDS observed: rc=%d subscription=%u type=%u\n",rc,reply.subscription,reply.switch_type);
        }
        return true;
    }
    if(!((msg==QmDsdBind&&txn==kDsdBindTxn)||(msg==QmDsdGetBinding&&txn==kDsdGetTxn)))return false;
    if(same&&((state.phase==DsdBind&&msg==QmDsdBind)||(state.phase==DsdReadback&&msg==QmDsdGetBinding))){
        QmDsdReply reply={};
        const bool accepted=bb_xigua_alias_allowed()&&!qm_dsd_response(msg,txn,sdu,bytes,&reply);
        if(msg==QmDsdBind&&accepted){
            state.phase=DsdReadback;
            if(!bb_dsd_send(slot,QmDsdGetBinding,kDsdGetTxn))bb_dsd_finish(slot,false);
        }else bb_dsd_finish(slot,accepted&&(reply.present&QmDsdHaveSubscription)&&reply.subscription==kDsdSecondary);
    }
    return true;
}

void bb_dsd_expire()
{
    if(!bb_dsd_pending)return;
    const uint32_t now=bb_now_ms();
    for(unsigned slot=0;slot<bb_qmux.modem_slots;++slot){
        const auto &state=bb_dsd_binding[slot];
        if((state.phase==DsdBind||state.phase==DsdReadback)&&
           (!bb_qmux.client[slot].used||now-state.start>=kDsdTimeoutMs))bb_dsd_finish(slot,false);
    }
}
}

extern "C" const uint32_t xigua_commcenter_dsd_binding_version=1;
