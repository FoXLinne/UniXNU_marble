// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opt-in diagnostic. SE5 is otherwise used only for the non-resident USB
// bring-up. The resident worker uses DWC3 and never programs the repeater.
#include "MarbleCameraPowerSurvey.h"
#include "MarbleCameraStreamPlan.h"
#include "MarbleCameraHardware.h"
#include "MarbleCameraRails.h"
#include "MarbleMacroClock.h"
#include "MarbleMacroPins.h"
#include "MarbleMacroId.h"
#if MARBLE_GC02M1_STANDBY
#include "MarbleMacroStandby.h"
#include "MarbleReceiverSurvey.h"
#include "MarbleGC02M1Init.inc"
#endif
#include "GeniI2c.h"
#include "MarbleMicrosecondDelay.h"
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include "QcomRpmh.h"
#if MARBLE_CAMERA_RECEIVER
#if MARBLE_CAMERA_RAW
#include <IOKit/IOBufferMemoryDescriptor.h>
#include "ArmSmmu4KProgram.h"
#include "MarbleMacroBuffer.h"
#include "MarbleRawCapture.h"
#include "MarblePhyLane.inc"
#if MARBLE_CAMERA_MODULES
#include "MarbleCameraModules.h"
extern "C" { volatile uint32_t marble_module_probe[900],marble_burst_probe[96]; }
static unsigned cameraVio;
#endif
extern "C" { volatile uint32_t marble_raw_capture[100]; }
#endif
#include "MarbleCameraArc.h"
#include "MarbleIfeSurvey.h"
#include "MarbleCameraAxi.h"
#include "MarbleTcs0.h"
#include "MarbleReceiverPll.h"
#include "MarbleReceiverClocks.h"
extern "C" {volatile uint32_t marble_receiver_probe[176],marble_camera_bcm[MarbleCameraBcm::words];}
static QcomRpmhResource receiverArc[2];
#endif
extern "C" {volatile uint32_t marble_camera_power[64],marble_camera_resources[24];}
extern "C" volatile uint32_t marble_camera_stream_plan[16];
namespace {
struct CameraWindow {
    IOMemoryMap *map=nullptr;
    volatile uint32_t *va=nullptr;
    bool open(uint64_t pa,uint32_t size) {
        auto *m=IODeviceMemory::withRange(pa,size);
        map=m?m->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
        OSSafeReleaseNULL(m);
        va=map?reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()):nullptr;
        return va!=nullptr;
    }
    ~CameraWindow(){OSSafeReleaseNULL(map);}
    static uint32_t read(void *p,uint32_t reg){return static_cast<CameraWindow *>(p)->va[reg/4];}
    static void write(void *p,uint32_t reg,uint32_t v){
        static_cast<CameraWindow *>(p)->va[reg/4]=v;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};
void cameraStreamPlanObservation() {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("marble-camera-stream-plan", &enabled, sizeof(enabled)) || !enabled)
        return;
    using namespace MarbleCameraStreamPlan;
    auto *out = marble_camera_stream_plan;
    for (unsigned i = 0; i < 16; ++i) out[i] = 0;
    out[0] = 0x53504c4eu; // SPLN
    struct marble_apps_smmu_domain domain = {};
    domain.count = kSids;
    for (unsigned i = 0; i < kSids; ++i) {
        domain.sids[i] = kIfeSid[i];
        domain.masks[i] = kIfeMask[i];
    }
    Request request = {};
    request.rdi = 0;
    request.lite = true;
    request.vc = 0;
    request.dt = kMipiRaw10;
    request.width = 1600;
    request.height = 1200;
    Plan plan = {};
    const int rc = build(request, &domain, &plan);
    out[1] = uint32_t(rc);
    out[2] = plan.rdi;
    out[3] = plan.dt;
    out[4] = plan.width;
    out[5] = plan.height;
    out[6] = plan.stride;
    out[7] = plan.frameBytes;
    out[8] = plan.rdiCfg0Address;
    out[9] = plan.rdiCtrlAddress;
    out[10] = plan.rdiCfg1Address;
    out[11] = plan.sids[0];
    out[12] = plan.masks[0];
    out[13] = plan.requiresRoute ? 1u : 0u;
    out[14] = 1u; // static plan only, a live occupancy survey is still required
    out[15] = 0x504c414eu; // PLAN
}
void cameraParents() {
    CameraWindow core;
    if (!core.open(0xc400000,0x3000) || core.va[0]!=0x70000000 ||
        (core.va[1]&0x7ff)!=768) return;
    // Record the mapped PM8350C peripheral IDs without issuing SPMI
    // commands. On this board the RPMh regulators have no AP observer.
    for (unsigned i=0;i<768;++i) {
        const unsigned pid=(core.va[0x800+i]>>8)&0xfff;
        if ((pid>>8)==2) marble_camera_resources[(pid&255)/32]|=1u<<(pid%32);
    }
    CameraWindow db;
    if (!db.open(0x80860000,0x20000)) return;
    auto *copy=static_cast<uint8_t *>(IOMallocData(0x20000));
    if (!copy) return;
    for (unsigned i=0;i<0x20000;i+=4) {
        uint32_t v=db.va[i/4];memcpy(copy+i,&v,4);
    }
    constexpr const char *names[]={"smpc1","bobc1","mmcx.lvl","mx.lvl","mxc.lvl","xo.lvl","ldob5","ldoc10"};
    for (unsigned i=0;i<8;++i) {
        QcomRpmhResource res={};
        if (!qcom_cmd_db_find(copy,0x20000,names[i],&res)) {
#if MARBLE_CAMERA_RECEIVER
            if(i==4)receiverArc[0]=res;
            if(i==2)receiverArc[1]=res;
#endif
            marble_camera_resources[8+i]=res.address;
            marble_camera_resources[16+i]=res.level_count;
        }
    }
#if MARBLE_CAMERA_RECEIVER
    unsigned mode=0;
    if(PE_parse_boot_argn("marble-camera-id-probe",&mode,sizeof(mode)) && mode==10)
        MarbleCameraBcm::inspect(copy,0x20000,marble_camera_bcm);
#endif
#if MARBLE_CAMERA_MODULES
    QcomRpmhResource vio={};
    if(!qcom_cmd_db_find(copy,0x20000,"ldoh4",&vio))cameraVio=vio.address;
#endif
    IOFreeData(copy,0x20000);
}

struct CameraI2c {
    GeniIo io{};
    GeniI2c bus{};
    bool ready=false;
    static uint32_t rd(void *ctx,uint32_t reg){return static_cast<CameraI2c *>(ctx)->engine[reg/4];}
    static void wr(void *ctx,uint32_t reg,uint32_t value){static_cast<CameraI2c *>(ctx)->engine[reg/4]=value;__asm__ volatile("dsb sy":::"memory");}
    volatile uint32_t *engine=nullptr;
    uint32_t saved[10]={};
    bool prepare(volatile uint32_t *e){
        using namespace MarbleCameraPowerSurvey;
        engine=e;io={rd,wr,this};
        uint32_t status[12];
        for(unsigned pass=0;pass<2;++pass){
            for(unsigned i=0;i<12;++i)status[i]=rd(this,offsets[i]);
            if(!idle(status))return false;
            IODelay(20);
        }
        for(unsigned i=0;i<10;++i)saved[i]=rd(this,MarbleCameraPowerSurvey::saved[i]);
        wr(this,GENI_SE_IRQ_EN,saved[0]&~GENI_SE_M_IRQ_EN);
        wr(this,GENI_M_IRQ_EN,GENI_M_IRQ_WANTED);
        wr(this,GENI_TX_PACK0,0x7f8fe);wr(this,GENI_TX_PACK1,0xffefe);
        wr(this,GENI_RX_PACK0,0x7f8fe);wr(this,GENI_RX_PACK1,0xffefe);
        wr(this,GENI_BYTE_GRAN,0);
        bus.io=io;ready=true;return true;
    }
    bool restore(){
        if(!ready)return true;
        ready=false;
        bool ok=!(rd(this,0x40)&0x1001);
        for(unsigned i=10;i--;){
            const auto reg=MarbleCameraPowerSurvey::saved[i];
            wr(this,reg,saved[i]);ok&=rd(this,reg)==saved[i];
        }
        return ok;
    }
    bool select(unsigned slave){
        if(!ready || (slave!=12 && slave!=13) || geni_i2c_busy(&bus) ||
           (rd(this,0x40)&0x1001) || (rd(this,0x908)&3)!=3)return false;
        bus.address=uint8_t(slave);return true;
    }
    bool run(){
        for(unsigned n=0;n<3&&geni_i2c_busy(&bus);++n){
            for(unsigned i=0;i<500&&geni_i2c_busy(&bus);++i){
                const uint32_t irq=rd(this,GENI_M_IRQ_STATUS)&~MarbleCameraPowerSurvey::rxNotice;
                if(!irq){IODelay(5);continue;}
                wr(this,GENI_M_IRQ_CLEAR,irq);
                const int r=geni_i2c_event(&bus,irq); if(r==GeniFailed)return false; if(r==GeniDone)break; IODelay(10);
            }
            if(geni_i2c_busy(&bus)&&geni_i2c_timeout(&bus)==GeniFailed)return false;
        }
        return !geni_i2c_busy(&bus)&&!bus.error;
    }
    bool write8(unsigned slave,unsigned reg,uint8_t value){
        if(!select(slave))return false;
        if(reg<=0xffu)return geni_i2c_start_write(&bus,uint8_t(reg),value)==0&&run();
        const uint8_t bytes[]={uint8_t(reg>>8),uint8_t(reg),value};
        return geni_i2c_start_write_bytes(&bus,bytes,3)==0&&run();
    }
    bool read8(unsigned slave,unsigned reg,uint8_t &value){
        if(!select(slave))return false;
        if(reg<=0xffu){if(geni_i2c_start_read(&bus,uint8_t(reg))!=0||!run())return false;value=bus.data;return true;}
        const uint8_t addr[]={uint8_t(reg>>8),uint8_t(reg)};
        if(geni_i2c_start_read_bytes(&bus,addr,2,1)!=0||!run())return false;value=bus.data;return true;
    }
    bool writeLE16(unsigned slave,unsigned reg,uint16_t value){return write8(slave,reg,uint8_t(value))&&write8(slave,reg+1,uint8_t(value>>8));}
    bool readLE16(unsigned slave,unsigned reg,uint16_t &value){uint8_t a=0,b=0; if(!read8(slave,reg,a)||!read8(slave,reg+1,b))return false;value=uint16_t(unsigned(a)|(unsigned(b)<<8));return true;}
    bool exclusiveSE5(){return ready;} bool pm8008jReady(){uint8_t a=0,b=0;return read8(0x0c,0x104,a)&&read8(0x0c,0x105,b)&&a==0x51&&b==0x2c;}
    bool parentsReady(){return true;} void delayUs(unsigned us){IODelay(us);}
};
struct CameraPins {
    volatile uint32_t *base=nullptr; bool powered(){return base!=nullptr;}
    uint32_t config(unsigned p){return base[p*1024];} uint32_t line(unsigned p){return base[p*1024+1];}
    void latch(unsigned p,unsigned v){base[p*1024+1]=(base[p*1024+1]&~2u)|(v&2u);__asm__ volatile("dsb sy":::"memory");}
    void config(unsigned p,uint32_t v){base[p*1024]=v;__asm__ volatile("dsb sy":::"memory");}
    bool irqEnabled(unsigned p){return (base[p*1024+2]&1)!=0;} void delayUs(unsigned us){IODelay(us);}
};
struct CameraClockIo {
    volatile uint32_t *cc=nullptr; CameraPins &pins; bool parentsReady(){return cc!=nullptr;}
    unsigned mclk=100,phy=1;
    unsigned timer() const {
        constexpr unsigned timers[]={0x150e0,0x15104,0x15124,0x1514c};
        return timers[phy];
    }
    unsigned translate(unsigned r) const {
        if(r==0x15000 || r==0x15004 || r==0x15018)return r+(mclk-100)*0x1c;
        if(r==0x15104 || r==0x15108 || r==0x1511c || r==0x15120)return timer()+(r-0x15104);
        return r;
    }
    unsigned peer(unsigned r) const {return r==timer()+0x1c?0x15120:r;}
    uint32_t direct(unsigned r){return cc[r/4];}
    uint32_t read(unsigned r){return direct(translate(r));} void write(unsigned r,uint32_t v){cc[translate(r)/4]=v;__asm__ volatile("dsb sy":::"memory");}
    uint32_t mclkPin(){return pins.config(mclk);} void setMclkPin(uint32_t v){pins.config(mclk,v);} void delayUs(unsigned us){IODelay(us);}
};
#if MARBLE_CAMERA_RECEIVER
#if MARBLE_CAMERA_RAW
#include "MarbleRawDma.inc"
#endif
#include "MarbleReceiverProbe.inc"
#if MARBLE_CAMERA_MODULES
#include "MarbleCameraModuleProbe.inc"
#endif
#endif
void cameraMacroId(volatile uint32_t *pinsBase) {
    // Separate stage, cleanup and ACK data from the chip ID itself.
    auto *log=marble_camera_power+32;
    log[0]=1;
    CameraWindow se,cc,gcc;
    if(!se.open(0x994000,0x4000)||!cc.open(MarbleCameraHardware::kCamCc,0x20000)||
       !gcc.open(0x100000,0x64000))return;
    CameraPins pins{pinsBase};
    const unsigned mask=MarbleCameraSurvey::voteMask;
    log[0]=2;
    if((gcc.va[0x62008/4]&mask)!=mask || (gcc.va[0x27610/4]>>31) ||
       !(gcc.va[0x36004/4]&1) || !(gcc.va[0x36020/4]&1) ||
       (pins.config(11)&0x23c)!=0x200 || (pins.line(11)&3)!=3 ||
       pins.config(128)!=1 || pins.irqEnabled(128) || pins.config(100)!=1 ||
       pins.config(114)!=1 || pins.config(115)!=1)return;
    CameraI2c bus;
    log[0]=3;
    if(!bus.prepare(se.va))return;
    MarbleCameraRails::Macro<CameraI2c> rails(bus);
    CameraClockIo cio{cc.va,pins};
    MarbleMacroClock::Clock<CameraClockIo> clock(cio);
    MarbleMacroPins::Pins<CameraPins> lines(pins,114,115);
    uint16_t id=0;
    bool success=false;
    const unsigned latch=pins.line(128)&2;
    log[0]=4;
    if(rails.claim()){
        // cam_sensor_active_rst3: GPIO (mux 0), 2 mA, no bias. Preload LOW.
        pins.latch(128,0);pins.config(128,0x200);IODelay(1000);
        auto probe=[&](){
            log[0]=5;
            if(pins.config(128)!=0x200 || (pins.line(128)&2))return;
            log[0]=6;
            if(!rails.enableLdo(5,1800))return;
            IODelay(1000);log[0]=7;
            if(!rails.enableLdo(4,2800))return;
            IODelay(1000);log[0]=8;
            pins.latch(128,2);IODelay(1000);log[2]=pins.line(128);
            if(!(log[2]&2))return;
            log[0]=9;
            if(!clock.enable())return;
            IODelay(5000);log[0]=10;
            if(!lines.claim())return;
            log[0]=11;
            MarbleMacroId::Reader<MarbleMacroPins::Pins<CameraPins>> reader(lines);
            success=reader.identify(id);
            log[3]=reader.progress();
            if(success)log[0]=12;
#if MARBLE_GC02M1_STANDBY
            unsigned requested=0;
            if(success && PE_parse_boot_argn("marble-camera-id-probe",&requested,sizeof(requested)) &&
               requested>=2) {
                // A failed transaction always goes through the same power-down.
                if (MarbleMacroStandby::apply(reader,macroInit,sizeof(macroInit),log+8)) {
                    MarbleReceiverSurvey::snapshot(log+13,[&](unsigned r){return cio.read(r);});
#if MARBLE_CAMERA_RECEIVER
                    if(requested>=3 && !cameraReceiverTrial(cio,requested,gcc,reader))log[1]|=32;
#endif
                }
            }
#endif
        };
        probe();
        log[4]=bus.bus.error;log[5]=bus.bus.error_status;
        if(!lines.restore())log[1]|=1;
        if(!clock.restore())log[1]|=2;
        pins.latch(128,0);IODelay(1000);
        if(!rails.release())log[1]|=4;
        pins.config(128,1);pins.latch(128,latch);
        if(pins.config(128)!=1 || (pins.line(128)&2)!=latch)log[1]|=8;
    }
    if(!bus.restore())log[1]|=16;
    log[6]=id;log[7]=1;
    marble_camera_stats[30]=id;marble_camera_stats[31]=success && !log[1];
}
void cameraIdWorker(void *, wait_result_t) {
    /* Let XNU and the USB owner settle before touching the camera bus. */
    IOSleep(4500);
    auto *memory=IODeviceMemory::withRange(0xf100000,0x100000);
    auto *map=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
    OSSafeReleaseNULL(memory);
    auto *pins=map?reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()):nullptr;
#if MARBLE_CAMERA_RAW
    unsigned rawMode=0;
    if (pins && PE_parse_boot_argn("marble-camera-id-probe",&rawMode,sizeof(rawMode)) && rawMode==11)
        rawDma.prepare();
#endif
#if MARBLE_CAMERA_MODULES
    if(pins && rawMode==12)cameraModules(pins);
    else
#endif
    if (pins) cameraMacroId(pins);
#if MARBLE_CAMERA_RECEIVER
    unsigned requested=0;
    if(PE_parse_boot_argn("marble-camera-id-probe",&requested,sizeof(requested)) &&
       (requested>=8 && requested<=11) && marble_camera_power[39] && !marble_camera_power[33] &&
       marble_receiver_probe[116]==4 && marble_receiver_probe[100]==4){
        CameraWindow smmu;
        if(smmu.open(MarbleCameraHardware::kCamSmmu,0x1000)){
            for(unsigned pass=0;pass<2;++pass){
                if(pass)IOSleep(50);
                MarbleIfeSurvey::observe(marble_receiver_probe+160+8*pass,
                    [&](unsigned reg){return CameraWindow::read(&smmu,reg);});
            }
        }
    }
#endif
    OSSafeReleaseNULL(map);
    thread_terminate(current_thread());
}
bool scheduleCameraIdProbe() {
    thread_t thread=nullptr;
    return kernel_thread_start(cameraIdWorker,nullptr,&thread)==KERN_SUCCESS &&
           (thread_deallocate(thread),true);
}
void cameraPowerSurvey(const volatile uint32_t *pins,const volatile uint32_t *gcc) {
    unsigned mode=0;
    if (!PE_parse_boot_argn("rootstage-runtime-usb",&mode,sizeof(mode)) || mode!=3) return;
    cameraParents();
    const uint32_t mask=MarbleCameraSurvey::voteMask;
    if ((gcc[0x62008/4]&mask)!=mask || (gcc[0x27610/4]>>31) ||
        (pins[11*1024]&0x23c)!=0x200 || (pins[11*1024+1]&3)!=3 ||
        (marble_camera_survey[1]&0x180)!=0x180) return;
    CameraWindow se;
    if (!se.open(0x994000,0x4000)) return;
    GeniIo io={CameraWindow::read,CameraWindow::write,&se};
    MarbleCameraPowerSurvey::inspect(io,marbleMicrosecondDelay,marble_camera_power);
    cameraStreamPlanObservation();
    marble_camera_stats[30]=marble_camera_power[0];
    marble_camera_stats[31]=marble_camera_power[1];
    /*
     * The power/CCI probe is deliberately a second-stage operation.  Mapping
     * SE5 and changing PMIC, GPIO and MCLK state from the firmware handoff
     * path can stall before XNU receives control when a parent resource is
     * still owned by the boot chain.  Keep the safe read-only survey enabled
     * for bring-up, and require an explicit opt-in for the destructive probe.
     * A system candidate must therefore boot without doing I2C at startup.
     */
    unsigned probe=0;
#if MARBLE_CAMERA_RECEIVER
#if MARBLE_CAMERA_RAW
#if MARBLE_CAMERA_MODULES
    constexpr unsigned maxProbe=13;
#else
    constexpr unsigned maxProbe=11;
#endif
#else
    constexpr unsigned maxProbe=10;
#endif
#elif MARBLE_GC02M1_STANDBY
    constexpr unsigned maxProbe=2;
#else
    constexpr unsigned maxProbe=1;
#endif
    if (marble_camera_power[0]!=4 || marble_camera_power[1]!=16 || marble_camera_power[2] ||
        !PE_parse_boot_argn("marble-camera-id-probe",&probe,sizeof(probe)) || !probe || probe>maxProbe) {
        marble_camera_stats[30]=0x2e1; // survey complete, ID probe deferred
        marble_camera_stats[31]=0;
        return;
    }
#if MARBLE_CAMERA_MODULES
    if(probe==13){
        // On-demand service. Opening the service never powers a sensor.
        marble_camera_stats[30]=0x2f2;
        return;
    }
#endif
    marble_camera_stats[30]=0x2f0;
    if (!scheduleCameraIdProbe()) marble_camera_stats[30]=0x2f1;
}
}
