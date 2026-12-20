#include "../MarbleCameraPowerSurvey.h"
#include <cassert>
#include <initializer_list>
#include <cstdio>
#include <cstring>
struct Device {
    uint32_t regs[1024]={},out[64]={},writes=0,tx=0,reads=0,slave=0;
    unsigned fail=0;
    Device(){
        regs[GENI_FW_REVISION/4]=0x301;regs[GENI_CLK_CFG/4]=0x21;
        regs[GENI_SCL_COUNTERS/4]=11;regs[0x908/4]=3;
        regs[GENI_SE_IRQ_EN/4]=15;regs[GENI_M_IRQ_EN/4]=123;
        regs[GENI_TX_PACK0/4]=42;
    }
    static uint32_t rd(void *p,uint32_t off){
        Device &x=*static_cast<Device *>(p);
        if(off==GENI_RX_FIFO){x.regs[GENI_RX_FIFO_STATUS/4]=0;return x.reads;}
        return x.regs[off/4];
    }
    static void wr(void *p,uint32_t off,uint32_t val){
        Device &x=*static_cast<Device *>(p);++x.writes;
        auto &irq=x.regs[GENI_M_IRQ_STATUS/4];
        if (off==GENI_M_IRQ_CLEAR){assert(!(val&0x80));irq &= ~val;return;}
        if (off==GENI_M_CMD0) {
            x.slave=(val>>9)&127;assert(x.slave==12 || x.slave==13);
            if ((val>>27)==GENI_OP_WRITE) {
                assert((val&GENI_STOP_STRETCH) && x.regs[GENI_TX_LEN/4]==2);
                irq|=(x.fail==1)?0:GENI_M_TX_WATERMARK;
            } else {
                assert((val>>27)==GENI_OP_READ && x.regs[GENI_RX_LEN/4]==1);
                ++x.reads;irq|=GENI_M_CMD_DONE;
                x.regs[GENI_RX_FIFO_STATUS/4]=1;
            }
            return;
        }
        if (off==GENI_TX_FIFO) {
            assert(x.tx<16);
            auto &q=MarbleCameraPowerSurvey::queries[x.tx++];
            assert(q[0]==x.slave && val==((q[1]>>8)|((q[1]&255)<<8)));
            irq|=(x.fail==2)?GENI_M_CMD_FAILURE:GENI_M_CMD_DONE;return;
        }
        if (off==GENI_M_CMD_CTRL) return;
        x.regs[off/4]=val;
    }
    void run(){
        uint32_t before[1024];memcpy(before,regs,sizeof regs);
        MarbleCameraPowerSurvey::inspect({rd,wr,this},[](unsigned){},out);
        assert(!memcmp(before,regs,sizeof regs));
    }
};
int main(){
    Device d;d.run();assert(d.tx==16 && d.reads==16 && d.out[0]==4 && d.out[1]==16);
    for(unsigned i=0;i<16;i++) assert(d.out[16+i]==i+1);
    for(unsigned f=1;f<=2;f++){Device bad;bad.fail=f;bad.run();assert(bad.out[0]==3 && bad.out[2] && bad.reads==0);}
    for (unsigned i=0;i<12;i++){
        Device bad;
        bad.regs[MarbleCameraPowerSurvey::offsets[i]/4]=(i==0 || i==2 || i==3 || i==7)?0:1;
        bad.run();assert(!bad.writes && bad.out[0]==1);
    }
    Device inherited;inherited.regs[GENI_M_IRQ_STATUS/4]=128;inherited.run();
    assert(inherited.out[0]==4 && inherited.reads==16 && inherited.regs[GENI_M_IRQ_STATUS/4]==128);
    for(unsigned off:{0x40u,0x800u,0x804u,GENI_M_IRQ_STATUS}) {
        Device busy;busy.regs[GENI_M_IRQ_STATUS/4]=128;busy.regs[off/4]|=1;busy.run();assert(!busy.writes);
    }
    puts("PASS inherited 0x80 preserved, busy command and nonempty FIFO rejected");
    puts("PASS PM8008J combined reads, 16 allowed registers, FIFO busy/GSI/DMA checks, timeout, NACK, restoration");
}
