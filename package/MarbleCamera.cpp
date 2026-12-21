// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default builds publish the board wiring and read pin/clock state only.
// Hardware probes and the on-demand client have separate build and boot gates.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include "MarbleCamera.h"
#include "MarbleCameraSurvey.h"
extern "C" {
volatile uint32_t marble_camera_stats[32], marble_camera_survey[24];
volatile uint32_t marble_camera_stream_plan[16];
}
#if MARBLE_CAMERA_POWER_SURVEY
#include "MarbleCameraProbe.inc"
#if MARBLE_CAMERA_MODULES
#include "MarbleCameraClient.inc"
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
extern kmod_info_t g_kernel_kmod_info;
extern "C" void marble_camera_static_init(void) __asm__("__GLOBAL__sub_I_MarbleCamera.cpp");
#endif
#endif


namespace {
struct Route {
    const char *module;
    unsigned cci,master,phy,mclk,reset,eeprom,sid,width,reg,expected;
};
constexpr Route routes[]={
#include "MarbleCameraRoutes.inc"
};
static_assert(sizeof(routes)/sizeof(Route)==4);
bool addRoute(OSArray *list,unsigned i,volatile uint32_t *pins) {
    const Route &r=routes[i];
    auto *dict=OSDictionary::withCapacity(16);
    auto *name=OSString::withCString(r.module);
    bool ok=dict && name && dict->setObject("module",name);
    OSSafeReleaseNULL(name);
    auto put=[&](const char *key,unsigned v) {
        if (!ok) return;
        auto *n=OSNumber::withNumber(v,32);
        ok=n && dict->setObject(key,n);
        OSSafeReleaseNULL(n);
    };
    put("slot",i);put("cci-controller",r.cci);put("cci-master",r.master);
    put("csiphy",r.phy);put("eeprom-phandle",r.eeprom);put("clock-hz",19200000);
    put("mclk-gpio",r.mclk);put("reset-gpio",r.reset);put("sid",r.sid);
    put("register-width",r.width);put("chip-id-register",r.reg);put("expected-id",r.expected);
    unsigned offset=4+6*i;
    marble_camera_stats[offset]=r.sid;
    marble_camera_stats[offset+1]=r.expected;
    if (pins) {
        const unsigned mc=pins[r.mclk*1024],rc=pins[r.reset*1024],io=pins[r.reset*1024+1]&3;
        marble_camera_stats[offset+2]=mc;marble_camera_stats[offset+3]=rc;
        marble_camera_stats[offset+4]=io;
        put("boot-mclk-config",mc);put("boot-reset-config",rc);put("boot-reset-io",io);
    }
    ok=ok && list->setObject(dict);
    OSSafeReleaseNULL(dict);
    return ok;
}
}
extern "C" void native_marble_camera_start(void) {
    if (marble_camera_stats[0]) return;
    marble_camera_stats[0]=0xffffffffu;
    auto *parent=IOService::getPlatform();
#if MARBLE_CAMERA_MODULES
    // The driver builder removes __mod_init_func. Register both classes
    // before allocating an instance or publishing it to IOKit matching.
    void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if(!handle){marble_camera_service[7]=1;return;}
    marble_camera_static_init();
    if(OSMetaClass::postModLoad(handle)){marble_camera_service[7]=2;return;}
    marble_camera_service[7]=3;
    auto *service=OSTypeAlloc(MarbleCameraService);
#else
    auto *service=new IOService;
#endif
    auto *list=OSArray::withCapacity(4);
    auto *memory=IODeviceMemory::withRange(0xf100000,0x100000);
    auto *map=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
    OSSafeReleaseNULL(memory);
    auto *pins=map?reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()):nullptr;
    marble_camera_stats[2]=pins?1u:0u;
    bool ok=service && parent && list && service->init();
    for (unsigned i=0;ok && i<4;++i) ok=addRoute(list,i,pins);
    if (ok && pins) {
        auto *gcc=IODeviceMemory::withRange(0x100000,0x64000);
        auto *clockMap=gcc?gcc->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
        OSSafeReleaseNULL(gcc);
        if (clockMap) {
            auto *regs=reinterpret_cast<volatile const uint32_t *>(clockMap->getVirtualAddress());
            if (regs) {
                MarbleCameraSurvey::snapshot(marble_camera_survey,
                    [&](unsigned off){return pins[off/4];},
                    [&](unsigned off){return regs[off/4];});
                marble_camera_stats[28]=marble_camera_survey[0];
                marble_camera_stats[29]=marble_camera_survey[1];
#if MARBLE_CAMERA_POWER_SURVEY
                cameraPowerSurvey(pins,regs);
#endif
            }
            clockMap->release();
        }
    }
    OSSafeReleaseNULL(map);
    if (ok) {
        service->setName("MarbleCameraResource");
        ok=service->setProperty("CameraRouteInventory",list) &&
            service->setProperty("CameraRouteCount",4u,32) &&
            service->setProperty("CameraStreamState","unprobed") && service->attach(parent);
        if (ok) {
            if (service->start(parent)) {
                service->registerService();
                marble_camera_stats[1]=list->getCount();
                marble_camera_stats[0]=1;
            } else service->detach(parent);
        }
    }
    OSSafeReleaseNULL(list);
    OSSafeReleaseNULL(service);
}
