/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Complete the existing mux/bind/readback sequence on one Apple WDS port. */
#include "QcomModemWds.h"

namespace {
constexpr uint16_t kWdsBindTxn=0xfffe,kWdsGetTxn=0xfffd;
constexpr uint32_t kWdsSecondary=2,kWdsBindTimeoutMs=3000;
enum WdsBindingPhase : uint8_t {WdsIdle,WdsMux,WdsBind,WdsGet,WdsVerified,WdsFailed};
struct WdsBinding {
    uint32_t node,peer,start;
    uint16_t mux_txn;
    WdsBindingPhase phase;
    bool issued,explicit_bind;
    uint8_t mux_reply[14];
};
WdsBinding bb_wds_binding[XIGUA_BB_QRTR_LIFETIME_PORTS];
unsigned bb_wds_bind_reports;

void bb_wds_bind_finish(unsigned slot,bool verified){
    auto &state=bb_wds_binding[slot];
    const auto &client=bb_qmux.client[slot];
    state.phase=verified?WdsVerified:WdsFailed;
    if(!client.used||client.service!=CBD_SVC_WDS)return;
    uint32_t n=0;
    if(verified){
        n=cbq_frame_header(bb_out,sizeof state.mux_reply,client.service,client.cid);
        memcpy(bb_out+n,state.mux_reply,sizeof state.mux_reply);
        n+=sizeof state.mux_reply;
    }else{
        uint8_t request[]={0,0,0,QmWdsBindMux,0,0,0};
        cbq_wr16(request+1,state.mux_txn);
        n=cbq_private_answer(request,client.service,client.cid,kInformationUnavailable,nullptr,0,bb_out,sizeof bb_out);
    }
    if(n)bb_push(client.channel?CBH_QMUX2:CBH_QMUX1,bb_out,n);
    if(bb_wds_bind_reports++<32)
        printf("XIGUA baseband WDS subscription: cid=%u verified=%u\n",client.cid,verified);
}

bool bb_wds_bind_send(unsigned slot,uint16_t msg,uint16_t txn){
    auto &state=bb_wds_binding[slot];
    QmWdsConfig config={};
    config.subscription=kWdsSecondary;
    uint8_t request[14];
    const uint32_t n=(uint32_t)qm_wds_request(msg,txn,&config,0,request,sizeof request);
    state.start=bb_now_ms();
    return n&&bb_queue_tx(CBQ_PORT_BASE+slot,state.node,state.peer,request,n);
}

bool bb_wds_bind_request(const cbq_result &r,const uint8_t *sdu){
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if(r.service!=CBD_SVC_WDS||slot>=XIGUA_BB_QRTR_LIFETIME_PORTS||r.len<7)return false;
    auto &state=bb_wds_binding[slot];
    const unsigned msg=cbd_rd16(sdu+3),txn=cbd_rd16(sdu+1);
    if(state.issued&&((msg==QmWdsBindSubscription&&txn==kWdsBindTxn)||
                      (msg==QmWdsGetSubscription&&txn==kWdsGetTxn))){
        bb_signal_unavailable(r,sdu);
        return true;
    }
    if(msg==QmWdsBindSubscription){
        state.explicit_bind=true;
        if(state.phase==WdsBind||state.phase==WdsGet)bb_wds_bind_finish(slot,false);
        state.phase=WdsIdle;
    }else if(msg==QmWdsBindMux){
        if(state.phase>=WdsMux&&state.phase<=WdsGet){
            if(txn!=state.mux_txn)bb_signal_unavailable(r,sdu);
            return true;
        }
        if(state.phase==WdsFailed){bb_signal_unavailable(r,sdu);return true;}
        if(state.phase==WdsIdle&&!state.explicit_bind&&!state.issued&&
           bb_xigua_alias_allowed()&&cbp_mux_ok(cbp_byte(sdu,r.len,0x11))){
            state.mux_txn=(uint16_t)txn;
            state.node=r.node;
            state.peer=r.port;
            state.start=bb_now_ms();
            state.phase=WdsMux;
        }
    }else if(msg==QmWdsStart&&state.phase!=WdsIdle&&
             (state.phase!=WdsVerified||!bb_xigua_alias_allowed()||state.node!=r.node||state.peer!=r.port)){
        bb_signal_unavailable(r,sdu);
        return true;
    }
    return false;
}

bool bb_wds_bind_reply(const cbq_result &r,uint32_t node,uint32_t peer,const uint8_t *sdu,uint32_t n){
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if(r.service!=CBD_SVC_WDS||slot>=XIGUA_BB_QRTR_LIFETIME_PORTS||n<7||sdu[0]!=2)return false;
    auto &state=bb_wds_binding[slot];
    const uint16_t msg=cbd_rd16(sdu+3),txn=cbd_rd16(sdu+1);
    const bool same=node==state.node&&peer==state.peer;
    if(msg==QmWdsBindMux&&txn==state.mux_txn&&same&&state.phase!=WdsIdle&&state.phase!=WdsVerified){
        if(state.phase!=WdsMux)return true;
        QmWdsReply reply={};
        if(qm_wds_response(msg,txn,sdu,n,&reply)){state.phase=WdsIdle;return false;}
        if(n!=sizeof state.mux_reply||!bb_xigua_alias_allowed()){
            bb_wds_bind_finish(slot,false);
            return true;
        }
        memcpy(state.mux_reply,sdu,n);
        state.phase=WdsBind;
        state.issued=bb_wds_bind_send(slot,QmWdsBindSubscription,kWdsBindTxn);
        if(!state.issued)bb_wds_bind_finish(slot,false);
        return true;
    }
    if(!state.issued||!((msg==QmWdsBindSubscription&&txn==kWdsBindTxn)||
                        (msg==QmWdsGetSubscription&&txn==kWdsGetTxn)))return false;
    if(same&&((state.phase==WdsBind&&msg==QmWdsBindSubscription)||
              (state.phase==WdsGet&&msg==QmWdsGetSubscription))){
        QmWdsReply reply={};
        const bool accepted=bb_xigua_alias_allowed()&&!qm_wds_response(msg,txn,sdu,n,&reply);
        if(msg==QmWdsBindSubscription&&accepted){
            state.phase=WdsGet;
            if(!bb_wds_bind_send(slot,QmWdsGetSubscription,kWdsGetTxn))bb_wds_bind_finish(slot,false);
        }else bb_wds_bind_finish(slot,accepted&&(reply.present&QmWdsSubscription)&&reply.subscription==kWdsSecondary);
    }
    return true;
}

void bb_wds_bind_expire(){
    const uint32_t now=bb_now_ms();
    for(unsigned slot=0;slot<bb_qmux.modem_slots;++slot){
        const auto &state=bb_wds_binding[slot];
        if(state.phase>=WdsMux&&state.phase<=WdsGet&&
           (!bb_qmux.client[slot].used||now-state.start>=kWdsBindTimeoutMs))bb_wds_bind_finish(slot,false);
    }
}
}

extern "C" const uint32_t xigua_commcenter_wds_binding_version=1;
