// SPDX-License-Identifier: BSD-2-Clause-Patent
// FastRPC sensor PD. One outstanding call, one private 64 KiB DMA arena.
// Stream 0x541 selects session 1. Translation tables never map kernel RAM
// outside the arena into that stream.
namespace rpc {
constexpr unsigned bytes=65536;
constexpr uint64_t iova=0x180000000ULL;
Window smmu;
marble_apps_smmu_domain domain;
uint32_t readReg(void *,uint32_t at){return rd(smmu,at);}
void writeReg(void *,uint32_t at,uint32_t v){wr(smmu,at,v);}
IOBufferMemoryDescriptor *memory;
uint8_t *buf;
unsigned cb;
int prepare(){
    if(!mapWindow(smmu,MARBLE_APPS_SMMU_BASE,MARBLE_APPS_SMMU_SIZE))return -1;
    marble_apps_smmu_io io={nullptr,readReg,writeReg};
    uint16_t sid=0x541;
    int rc=marble_apps_smmu_pick(&io,&sid,nullptr,1,&domain);
    if(rc)return rc;
    constexpr unsigned allocation=bytes+3*4096;
    memory=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,(IOOptionBits)kIODirectionInOut |
        (IOOptionBits)kIOMemoryPhysicallyContiguous,allocation,0xfffffff000ULL);
    if(!memory||memory->prepare()!=kIOReturnSuccess)return -12;
    uint64_t pa=memory->getPhysicalSegment(0,nullptr,kIOMemoryMapperNone);
    if(!pa||(pa&4095))return -13;
    auto *table=static_cast<uint64_t *>(memory->getBytesNoCopy());
    bzero(table,allocation);
    table[2]=(pa+4096)|3;
    table[512]=(pa+8192)|3;
    for(unsigned i=0;i<bytes/4096;i++)table[1024+i]=(pa+12288+i*4096)|0x743;
    cleanToPoc(table,allocation);
    cb=(domain.pages+domain.bank)*4096;
    wr(smmu,0x1800+4*domain.bank,1);
    wr(smmu,0x1000+4*domain.bank,0x1f300);
    wr(smmu,cb+0x10,2u|(7u<<15));
    wr(smmu,cb+0x30,28u|(1u<<8)|(1u<<10)|(3u<<12)|(1u<<23));
    wr(smmu,cb+0x20,uint32_t(pa));
    wr(smmu,cb+0x24,uint32_t(pa>>32)|(domain.asid<<16));
    wr(smmu,cb+0x28,0);wr(smmu,cb+0x2c,0);
    wr(smmu,cb+0x38,0xff);wr(smmu,cb+0x3c,0);
    wr(smmu,cb+0x610,domain.asid);wr(smmu,cb+0x7f0,0);
    for(unsigned n=0;rd(smmu,cb+0x7f4)&1;n++){if(n>10000)return -14;IODelay(1);}
    wr(smmu,cb,0x1027);
    rc=marble_apps_smmu_route(&io,&domain);
    if(!rc)buf=reinterpret_cast<uint8_t *>(table)+12288;
    return rc;
}
QcomGlinkChannel *ch;
uint8_t rx[8*256];
struct Call {uint32_t client,tid;uint64_t context;uint32_t handle,sc;uint64_t address,size;};
struct Arg {uint64_t address,length;};
struct Region {uint32_t count,index;};
uint32_t sequence,phase,listener;
bool busy,ready;
Call request;
constexpr unsigned offsets[]={1024,2048,32768,33792};
uint8_t *arg(unsigned i){return buf+offsets[i];}
void call(uint32_t handle,unsigned method,unsigned inputs,unsigned outputs,unsigned a=0,unsigned b=0,unsigned c=0,unsigned d=0){
    unsigned sizes[]={a,b,c,d};
    unsigned n=inputs+outputs;
    bzero(buf,1024);
    auto *args=reinterpret_cast<Arg *>(buf);
    auto *regions=reinterpret_cast<Region *>(args+n);
    auto *pages=reinterpret_cast<Arg *>(regions+n);
    for(unsigned i=0;i<n;i++){
        regions[i]={sizes[i]?1u:0u,i};
        if(!sizes[i])continue;
        args[i]={iova+offsets[i],sizes[i]};
        pages[i]={iova+(offsets[i]&~4095u),((offsets[i]&4095)+sizes[i]+4095)&~4095u};
        if(i>=inputs)bzero(arg(i),sizes[i]);
    }
    cleanToPoc(buf,bytes);
    request={phase==1?0u:42u,42,(uint64_t(++sequence)<<16)|0x102,handle,
             method<<24|inputs<<16|outputs<<8,n?iova:0,n?bytes:0};
    ready=true;
    stats[41]=phase;
}
void state(void *,QcomGlinkChannel *,int up){stats[40]=up;}
void receive(void *,QcomGlinkChannel *,const uint8_t *p,uint32_t n){
    if(n<12||!busy||memcmp(p,&request.context,8))return;
    busy=false;
    int result;memcpy(&result,p+8,4);
    stats[42]=result;stats[43]++;
    cleanToPoc(buf,bytes);
    if(result){phase=99;return;}
    const char name[]="adsp_default_listener";
    auto *words=reinterpret_cast<uint32_t *>(arg(0));
    switch(phase){
    case 1:
        phase=2;words[0]=sizeof(name);words[1]=256;memcpy(arg(1),name,sizeof(name));
        call(0,0,2,2,8,sizeof(name),8,256);break;
    case 2:
        memcpy(&listener,arg(2),4);stats[44]=listener;
        if(!listener){phase=99;return;}
        phase=3;call(listener,0,0,0);break;
    case 3:phase=4;call(3,3,0,0);break;
    case 4:
        phase=5;words[0]=0;words[1]=0xffffffff;words[2]=0;words[3]=2048;
        call(3,4,2,2,16,0,16,2048);break;
    case 5:
        memcpy(stats+48,arg(2),16);
        memcpy(stats+52,arg(3),128);
        phase=6;break;
    }
}
void open(){
    const QcomGlinkClient ops={state,receive};
    ch=qcom_glink_channel(&link,"fastrpcglink-apps-dsp",256,8,rx,&ops,nullptr,0);
}
void pump(){
    if(!ch||!ch->up)return;
    if(!phase){
        phase=1;
        stats[45]=prepare();
        if(!buf){phase=99;return;}
        *reinterpret_cast<uint32_t *>(arg(0))=42;
        call(1,0,1,0,4);
    }
    if(ready&&!qcom_glink_send(&link,ch,&request,sizeof(request))){busy=true;ready=false;}
    if(cb){stats[46]=rd(smmu,cb+0x58);stats[47]=rd(smmu,cb+0x60);}
}
}
