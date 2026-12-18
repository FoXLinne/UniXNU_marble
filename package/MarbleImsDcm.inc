// SPDX-License-Identifier: BSD-2-Clause-Patent
// Diagnostic listener from xigua cba129f XiguaMpssBoot.cpp. A request is
// never acknowledged as activated until we can return its actual WDS IP.
constexpr uint32_t kImsDcmPort=0x4310;
static_assert(kImsDcmPort>kTftpPort+MftSessions);
#include "MarbleImsBearer.inc"
static void marbleImsDcmReceive(unsigned node,unsigned from,const uint8_t *p,unsigned n) {
    auto *v=native_xigua_dcm;
    QmQrtrQmiMessage m={};
    if (!v[0] || v[1]!=1 || node!=gRemoteNode || !from || from==QCOM_QRTR_PORT_CTRL) return;
    if (!marbleQmiView(p,n,m) || m.type!=QM_ROUTER_QMI_REQUEST || !m.transaction) {
        v[4]=v[4]+1;return;
    }
    v[2]=v[2]+1;v[5]=m.message;v[6]=m.length;
    if (m.message==0x20) {
        XiguaImsDcmActivation a={};v[7]=v[7]+1;
        if (xigua_imsdcm_activate(m,a)) {
            v[8]=v[8]+1;
            v[9]=a.apn_bytes==3 && (a.apn[0]|32)=='i' && (a.apn[1]|32)=='m' && (a.apn[2]|32)=='s';
            v[10]=a.apn_type;v[11]=a.rat;v[12]=a.ip_family;
            v[13]=(a.profile&0xffff)>0 && (a.profile&0xffff)<=255;
            v[14]=a.optional_fields;v[15]=a.subscription;v[16]=a.sim_slot;v[17]=a.instance;
        } else v[4]=v[4]+1;
    }
    if (marbleIms::request(node,from,m)) return;
    constexpr uint8_t not_supported=94;
    const uint8_t reply[]={QM_ROUTER_QMI_RESPONSE,p[1],p[2],p[3],p[4],7,0,2,4,0,1,0,not_supported,0};
    if (qrtrEmit(QCOM_QRTR_DATA,kImsDcmPort,node,from,reply,sizeof reply)) v[18]=v[18]+1;
    else v[3]=v[3]+1;
}
