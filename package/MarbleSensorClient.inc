// SPDX-License-Identifier: BSD-2-Clause-Patent
namespace sensors {
using ssc::Id;
using ssc::View;
constexpr Id lookup={0xababababababababULL,0xababababababababULL};
constexpr const char *names[]={"gyro","accel","registry"};
Id ids[3];
uint32_t requested;
uint16_t txn;
uint64_t retry;
bool same(Id a,Id b){return a.lo==b.lo&&a.hi==b.hi;}
void event(Id id,View body){
    View data={},s;unsigned t;uint64_t v,msg=0,time=0;
    while(body.n){
        if(!body.field(t,v,s))return;
        if(t==13)msg=v;
        if(t==17)time=v;
        if(t==26)data=s;
    }
    stats[26]=msg;
    if(same(id,lookup)&&msg==768){
        Id found={};View name={};
        while(data.n){
            if(!data.field(t,v,s))return;
            if(t==10)name=s;
            if(t==18&&!ssc::uid(s,found))return;
        }
        if(!found.lo&&!found.hi)return;
        if(name.n&&name.p[name.n-1]==0)--name.n;
        for(unsigned i=0;i<3;i++)if(name.n==strlen(names[i])&&!memcmp(name.p,names[i],name.n)){
            if(!same(ids[i],found))requested&=~(8u<<i);
            ids[i]=found;stats[27]|=1<<i;
        }
    }
    if(msg==1025&&time){
        for(unsigned i=0;i<2;i++)if(same(id,ids[i])){
            int32_t xyz[3];
            if(!ssc::axes(data,xyz))return;
            stats[28+4*i]++;
            memcpy(stats+29+4*i,xyz,12);
        }
    }
}
void receive(void *,QcomQrtr *q,uint32_t,uint32_t node,uint32_t port,const uint8_t *p,uint32_t n){
    int idx=qcom_qrtr_find_remote(q,400);
    if(idx<0||node!=q->remote[idx].node||port!=q->remote[idx].port)return;
    QcomQmiMessage m;
    if(qcom_qmi_parse(p,n,&m))return;
    auto *b=qcom_qmi_tlv(&m,2,&n);
    if(!b||n<2)return;
    if(m.type==2){stats[23]++;if(n==4)memcpy(stats+24,b,4);return;}
    if(m.type!=4)return;
    stats[25]++;
    unsigned size=b[0]+256u*b[1];
    if(size>n-2)return;
    View in={b+2,size},s;unsigned t;uint64_t v;Id id={};
    while(in.n){
        if(!in.field(t,v,s))return;
        if(t==10&&!ssc::uid(s,id))return;
        if(t==18&&(id.lo||id.hi))event(id,s);
    }
}
void pump(){
    int idx=qcom_qrtr_find_remote(&router,400);
    if(idx<0)return;
    const auto &to=router.remote[idx];
    if(mach_absolute_time()>=retry){
        requested&=24|stats[27];
        clock_interval_to_deadline(5,kSecondScale,&retry);
    }
    for(unsigned i=0;i<5;i++){
        if(requested&(1<<i))continue;
        if(i>=3&&!(stats[27]&(1<<(i-3))))continue;
        uint8_t p[128];
        unsigned n=ssc::request(p,++txn,i<3?lookup:ids[i-3],i<3?names[i]:nullptr);
        if(!qcom_qrtr_send_data(&router,42,to.node,to.port,p,n)){
            requested|=1<<i;stats[22]++;
        }
    }
}
}
