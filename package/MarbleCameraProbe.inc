// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opt-in diagnostic. SE5 is otherwise used only for the non-resident USB
// bring-up. The resident worker uses DWC3 and never programs the repeater.
#include "MarbleCameraPowerSurvey.h"
#include "MarbleCameraHardware.h"
#include "MarbleCameraRails.h"
#include "MarbleMacroClock.h"
#include "MarbleMacroPins.h"
#include "MarbleMacroId.h"
#include "GeniI2c.h"
#include "MarbleMicrosecondDelay.h"
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include "QcomRpmh.h"
extern "C" {volatile uint32_t marble_camera_power[64],marble_camera_resources[24];}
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
            marble_camera_resources[8+i]=res.address;
            marble_camera_resources[16+i]=res.level_count;
        }
    }
    IOFreeData(copy,0x20000);
}

struct CameraI2c {
    GeniIo io{};
    GeniI2c bus{};
    bool ready=false;
    static uint32_t rd(void *ctx,uint32_t reg){return static_cast<CameraI2c *>(ctx)->engine[reg/4];}
    static void wr(void *ctx,uint32_t reg,uint32_t value){static_cast<CameraI2c *>(ctx)->engine[reg/4]=value;__asm__ volatile("dsb sy":::"memory");}
    volatile uint32_t *engine=nullptr;
    bool prepare(volatile uint32_t *e){engine=e;io={rd,wr,this};ready=geni_i2c_prepare(&bus,&io,0,nullptr)==0;return ready;}
    bool run(){
        for(unsigned n=0;n<3&&geni_i2c_busy(&bus);++n){
            for(unsigned i=0;i<500&&geni_i2c_busy(&bus);++i){
                const int r=geni_i2c_poll(&bus); if(r==GeniFailed)return false; if(r==GeniDone)break; IODelay(10);
            }
            if(geni_i2c_busy(&bus)&&geni_i2c_timeout(&bus)==GeniFailed)return false;
        }
        return !geni_i2c_busy(&bus)&&!bus.error;
    }
    bool write8(unsigned slave,unsigned reg,uint8_t value){
        if(!ready||geni_i2c_prepare(&bus,&io,uint8_t(slave),nullptr))return false;
        if(reg<=0xffu)return geni_i2c_start_write(&bus,uint8_t(reg),value)==0&&run();
        const uint8_t bytes[]={uint8_t(reg>>8),uint8_t(reg),value};
        return geni_i2c_start_write_bytes(&bus,bytes,3)==0&&run();
    }
    bool read8(unsigned slave,unsigned reg,uint8_t &value){
        if(!ready||geni_i2c_prepare(&bus,&io,uint8_t(slave),nullptr))return false;
        if(reg<=0xffu){if(geni_i2c_start_read(&bus,uint8_t(reg))!=0||!run())return false;value=bus.data;return true;}
        const uint8_t addr[]={uint8_t(reg>>8),uint8_t(reg)};
        if(geni_i2c_start_read_bytes(&bus,addr,2,1)!=0||!run())return false;value=bus.data;return true;
    }
    bool writeLE16(unsigned slave,unsigned reg,uint16_t value){return write8(slave,reg,uint8_t(value))&&write8(slave,reg+1,uint8_t(value>>8));}
    bool readLE16(unsigned slave,unsigned reg,uint16_t &value){uint8_t a=0,b=0; if(!read8(slave,reg,a)||!read8(slave,reg+1,b))return false;value=uint16_t(a)|(uint16_t(b)<<8);return true;}
    bool exclusiveSE5(){return ready;} bool pm8008jReady(){uint8_t a=0,b=0;return read8(0x0c,0x104,a)&&read8(0x0c,0x105,b)&&a==0x51&&b==0x2c;}
    bool parentsReady(){return true;} void delayUs(unsigned us){IODelay(us);}
};
struct CameraPins {
    volatile uint32_t *base=nullptr; bool powered(){return base!=nullptr;}
    uint32_t config(unsigned p){return base[p*1024];} uint32_t line(unsigned p){return base[p*1024+1];}
    void latch(unsigned p,unsigned v){base[p*1024+1]=(base[p*1024+1]&~2u)|(v&2u);__asm__ volatile("dsb sy":::"memory");}
    void config(unsigned p,uint32_t v){base[p*1024]=v;__asm__ volatile("dsb sy":::"memory");}
    bool irqEnabled(unsigned){return false;} void delayUs(unsigned us){IODelay(us);}
};
struct CameraClockIo {
    volatile uint32_t *cc=nullptr; CameraPins &pins; bool parentsReady(){return cc!=nullptr;}
    uint32_t read(unsigned r){return cc[r/4];} void write(unsigned r,uint32_t v){cc[r/4]=v;__asm__ volatile("dsb sy":::"memory");}
    uint32_t mclkPin(){return pins.config(100);} void setMclkPin(uint32_t v){pins.config(100,v);} void delayUs(unsigned us){IODelay(us);}
};
void cameraMacroId(volatile uint32_t *pinsBase) {
    marble_camera_stats[30]=0x200;
    CameraWindow se,cc; if(!se.open(0x994000,0x4000)||!cc.open(MarbleCameraHardware::kCamCc,0x20000))return;
    CameraI2c i2c; if(!i2c.prepare(se.va))return;
    CameraI2c *transport=&i2c; MarbleCameraRails::Macro<CameraI2c> rails(*transport);
    if(!rails.claim()){marble_camera_stats[30]=0x100;return;}
    CameraPins pinio{pinsBase}; CameraClockIo clockio{cc.va,pinio}; MarbleMacroClock::Clock<CameraClockIo> clock(clockio);
    bool on5=rails.enableLdo(5,1800),on4=on5&&rails.enableLdo(4,2800),clk=on4&&clock.enable();
    if(!clk){rails.release();marble_camera_stats[30]=0x101;return;}
    MarbleMacroPins::Pins<CameraPins> lines(pinio,114,115); bool claimed=lines.claim();
    uint32_t resetCfg=pinio.config(128),resetLine=pinio.line(128); uint16_t id=0; bool ok=false;
    if(claimed&&resetCfg==1){pinio.config(128,0x244);pinio.latch(128,0);IODelay(1000);pinio.latch(128,2);IODelay(10000);MarbleMacroId::Reader<MarbleMacroPins::Pins<CameraPins>> reader(lines);ok=reader.identify(id);}
    pinio.latch(128,resetLine);pinio.config(128,resetCfg);lines.restore();clock.restore();rails.release();
    marble_camera_stats[30]=id;marble_camera_stats[31]=ok?1:0;
}
void cameraIdWorker(void *, wait_result_t) {
    /* Let XNU and the USB owner settle before touching the camera bus. */
    IOSleep(4500);
    auto *memory=IODeviceMemory::withRange(0xf100000,0x100000);
    auto *map=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
    OSSafeReleaseNULL(memory);
    auto *pins=map?reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()):nullptr;
    if (pins) cameraMacroId(pins);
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
    if (!PE_parse_boot_argn("marble-camera-id-probe",&probe,sizeof(probe)) || !probe) {
        marble_camera_stats[30]=0x2e0; // survey complete, ID probe deferred
        marble_camera_stats[31]=0;
        return;
    }
    marble_camera_stats[30]=0x2f0;
    if (!scheduleCameraIdProbe()) marble_camera_stats[30]=0x2f1;
}
}
