// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sensor DSP on the marble IPCC. The ADSP thread owns the shared QMP mailbox,
// the RPMh transaction slot, GLINK channel queues and both SMEM partitions.
namespace slpi {
constexpr uint64_t base = 0x88000000, span = 0x1900000;
constexpr uint32_t pas = 12, pid = 3, ipcc = 4, in = 481, out = 430;
QcomSmemPartition part;
QcomSmp2p p2p;
QcomGlink link;
QcomQrtr router;
QcomGlinkChannel *ipc;
Image image;
bool running;
uint32_t *const stats = marble_slpi_stats;
#include "MarbleSensorRpc.inc"
#include "MarbleSensorClient.inc"

volatile uint8_t *find(uint16_t key,uint32_t *size=nullptr) {
    uint32_t at,n;
    if(qcom_smem_find(&gSmem,&part,key,&at,&n))return nullptr;
    if(size)*size=n;
    return gSmemW.va+at;
}
bool reserve(uint16_t key,uint32_t bytes) {
    if(!lockSmem())return false;
    int rc=qcom_smem_alloc(&gSmem,&part,key,bytes);
    unlockSmem();
    uint32_t n=0;
    return (!rc||rc==QcomSmemExists)&&find(key,&n)&&n>=bytes;
}
void kick(void *) {ring(ipcc,QCOM_IPCC_SIGNAL_GLINK_QMP);}
struct Packet {uint32_t length;uint8_t data[512];};
Packet queue[16];
unsigned head,count;
int send(void *,const uint8_t *packet,uint32_t n) {
    if(count>=16||n>512)return -1;
    Packet &p=queue[(head+count)%16];
    p.length=n;memcpy(p.data,packet,n);count++;
    return 0;
}
void state(void *,QcomGlinkChannel *,int up) {
    stats[6]=up;
    head=count=0;
    if(!up)return;
    qcom_qrtr_init(&router,1,send,nullptr);
    sensors::requested=0;
    qcom_qrtr_add_service(&router,0,0,42,sensors::receive,nullptr);
    qcom_qrtr_start(&router);
}
void receive(void *,QcomGlinkChannel *,const uint8_t *data,uint32_t n) {
    qcom_qrtr_receive(&router,data,n);
}
void poll() {
    if(!running)return;
    if(!p2p.in)p2p.in=reinterpret_cast<volatile uint32_t *>(find(in));
    if(p2p.in){
        uint32_t v=0,change=0;
        if(qcom_smp2p_service(&p2p,"slave-kernel",&v,&change))ring(ipcc,2);
        stats[2]=v;
        if(v&kFatal){running=false;stats[0]=0xffff;return;}
    }
    if(!link.rx.data){
        uint32_t n=0;
        if(auto *rx=find(kItemGlinkRx,&n))qcom_glink_set_rx(&link,rx,n);
    }
    qcom_glink_poll(&link);
    rpc::pump();
    if(ipc&&ipc->up)sensors::pump();
    while(count&&ipc&&ipc->up){
        if(qcom_glink_send(&link,ipc,queue[head].data,queue[head].length))break;
        count--;head=(head+1)%16;
    }
    stats[3]=link.rx_messages;stats[4]=link.tx_messages;
    stats[5]=link.unknown_opens|(link.broken<<16);
    stats[7]=router.remote_count;stats[8]=router.rx_packets;stats[9]=router.rx_bad;
    for(unsigned i=0;i<router.remote_count&&i<10;i++)stats[10+i]=router.remote[i].service;
    strlcpy(marble_slpi_channels,link.unknown_names,96);
}
int start() {
    stats[0]=1;
    if(qcom_smem_partition(&gSmem,0,pid,&part))return -1;
    if(!reserve(out,QCOM_SMP2P_ITEM_BYTES)||!reserve(kItemGlinkDesc,32)||!reserve(kItemGlinkTx,kGlinkFifo))return -2;
    stats[0]=2;
    if(auto *r=find(in)){
        QcomSmp2p s={};s.in=reinterpret_cast<volatile uint32_t *>(r);s.remote_pid=pid;
        int idx=qcom_smp2p_find_in(&s,"slave-kernel");
        if(idx>=0&&(qcom_smp2p_in_value(&s,idx)&kReady))return -3;
    }
    image.data=marble_slpi_firmware;image.size=marble_slpi_firmware_size;
    int rc=qcom_mdt_parse(&image.mdt,image.size,fileRead,&image);
    if(rc||qcom_mdt_span(&image.mdt)>span)return rc?rc:-4;
    stats[0]=3;
    qcom_smp2p_init_out(&p2p,reinterpret_cast<volatile uint32_t *>(find(out)),0,pid);
    qcom_smp2p_add_entry(&p2p,"master-kernel");
    auto *d=reinterpret_cast<volatile uint32_t *>(find(kItemGlinkDesc));
    uint32_t n=0;
    auto *tx=find(kItemGlinkTx,&n);
    qcom_glink_init(&link,{d+1,d,tx,n},{d+3,d+2,nullptr,0},kick,nullptr);
    const QcomGlinkClient client={state,receive};
    auto *buf=static_cast<uint8_t *>(IOMallocData(8192*8));
    if(!buf)return -12;
    ipc=qcom_glink_channel(&link,"IPCRTR",8192,8,buf,&client,nullptr,0);
    if(!ipc)return -5;
    rpc::open();
    wr(gIpcc,QCOM_IPCC_RECV_ENABLE,qcom_ipcc_id(ipcc,0));
    wr(gIpcc,QCOM_IPCC_RECV_ENABLE,qcom_ipcc_id(ipcc,2));
    ring(ipcc,2);
    stats[0]=4;
    if(qcom_qmp_send(&gQmp,"{class: image, res: load_state, name: slpi, val: on}")!=QcomQmpSending ||
       !waitUntil(1000,[] {return qcom_qmp_step(&gQmp)==QcomQmpOpen;}))return -6;
    uint32_t cx=0,mx=0;
    if(qcom_rpmh_level_index(&gLcx,0x180,&cx)||qcom_rpmh_level_index(&gLmx,0x180,&mx)||vote(cx,mx))return -7;
    stats[0]=5;
    rc=authenticateHeader(image,pas,base);
    if(!rc){stats[0]=6;rc=loadSegments(image,base,span);}
    if(!rc){
        stats[0]=7;
        if(!scmOk(scm(QCOM_SCM_PAS_AUTH_AND_RESET,qcom_scm_args(1,0,0,0),pas,0,0)))rc=-8;
    }
    stats[20]=native_adsp_stats[13];stats[21]=native_adsp_stats[14];
    release(image);
    if(!rc){
        running=true;
        stats[0]=8;
        if(!waitUntil(5000,[]{poll();return (stats[2]&(kFatal|kReady))!=0;}))rc=-9;
        else if(stats[2]&kReady)stats[0]=9;
    }
    if(gHandedOver)vote(0,0);
    return rc;
}
}
