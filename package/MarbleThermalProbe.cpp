// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7475 TSENS v2. One writer, no calibration, interrupt or threshold writes.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "MarbleThermalProbe.h"
extern "C" {
volatile uint32_t marble_thermal_info[6];
volatile int32_t marble_thermal_group_mc[7];
volatile uint32_t marble_thermal_raw[32];
}
#if MARBLE_AUTO_PANEL
extern "C" void marble_refresh_tick(bool on,const int32_t *g);
#endif
namespace {
using namespace MarbleThermal;
struct Window {
    IOMemoryMap *map;
    volatile uint32_t *va;
    bool open(uint64_t base) {
        auto *mem=IODeviceMemory::withRange(base,0x1ff);
        map=mem?mem->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
        OSSafeReleaseNULL(mem);
        va=map?reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()):nullptr;
        return va!=nullptr;
    }
};
Window tm[2],srot[2];
unsigned suspended,off,mode;
uint64_t rate;
void worker(void *,wait_result_t) {
    IOSleep(250);
    for(unsigned c=0;c<2;++c) {
        if(!tm[c].open(kTsensController[c]) || !srot[c].open(kTsensCalibration[c])) {
            marble_thermal_info[0]=16+c;
            for(unsigned j=0;j<2;++j) { OSSafeReleaseNULL(tm[j].map); OSSafeReleaseNULL(srot[j].map); }
            thread_terminate(current_thread());return;
        }
    }
    int32_t last[3]={kNone,kNone,kNone};
    int32_t lastPHot=kNone;
    bool memThermal=false;
    for(;;) {
        if(__atomic_load_n(&suspended,__ATOMIC_ACQUIRE)) { IOSleep(1000);continue; }
        int32_t values[2][16],g[7];
        for(unsigned c=0;c<2;++c) {
            const uint32_t version=srot[c].va[0],ctrl=srot[c].va[1];
            marble_thermal_info[2+c]=ctrl;marble_thermal_info[4+c]=version;
            for(unsigned s=0;s<16;++s) {
                uint32_t raw=0;
                if ((version>>28)==2 && enabled(ctrl,s))
                    for(unsigned n=0;n<3 && decode(raw)==kNone;++n) raw=tm[c].va[0xa0/4+s];
                marble_thermal_raw[16*c+s]=raw;
                values[c][s]=decode(raw);
            }
        }
        groups(values,g);
        for(unsigned i=0;i<7;++i) marble_thermal_group_mc[i]=g[i];
        uint64_t now;
        __asm__ volatile("mrs %0,cntpct_el0":"=r"(now));
        const bool panelOff=__atomic_load_n(&off,__ATOMIC_ACQUIRE);
        const unsigned period=panelOff?1000:200;
        memThermalUpdate(&memThermal,g[5]);
        const int32_t pHotRaw=g[1]>g[2]?g[1]:g[2];
        lastPHot=filtered(lastPHot,pHotRaw);
        if(mode==2 && !__atomic_load_n(&suspended,__ATOMIC_ACQUIRE)) for(unsigned d=0;d<3;++d) {
            last[d]=filtered(last[d],g[d]>g[4]?g[d]:g[4]);
            marble_thermal_update_ex(d,last[d],kNone,lastPHot,memThermal,now+rate*period*3/1000,panelOff);
        }
        if(mode==2 && !__atomic_load_n(&suspended,__ATOMIC_ACQUIRE))
            marble_thermal_recheck(panelOff);
#if MARBLE_AUTO_PANEL
        if(mode==2 && !__atomic_load_n(&suspended,__ATOMIC_ACQUIRE))
            marble_refresh_tick(!__atomic_load_n(&off,__ATOMIC_ACQUIRE),g);
#endif
        marble_thermal_info[0]=mode;
        ++marble_thermal_info[1];
        IOSleep(period);
    }
}
}
extern "C" void marble_thermal_sleep(bool asleep){__atomic_store_n(&suspended,unsigned(asleep),__ATOMIC_RELEASE);}
extern "C" void marble_thermal_display(bool on){__atomic_store_n(&off,unsigned(!on),__ATOMIC_RELEASE);}
extern "C" void marble_thermal_probe_start(uint64_t hz) {
    rate=hz;
    if (!PE_parse_boot_argn("marble-thermal",&mode,sizeof(mode)) || !mode || mode>2 || !rate) return;
    thread_t t=nullptr;
    if(kernel_thread_start(worker,nullptr,&t)==KERN_SUCCESS) thread_deallocate(t);
    else marble_thermal_info[0]=32;
}
