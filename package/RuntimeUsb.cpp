// SPDX-License-Identifier: BSD-2-Clause-Patent
// Kernel-owned EP0 transport using marble's initialized eUSB2 PHY.
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <Protocol/RootStage.h>
#include <arm/machine_routines.h>
#include <sys/param.h>
#include "RuntimeUsbRegisters.h"

extern "C" unsigned native_root_runtime_read(unsigned, unsigned, void *, unsigned);
extern "C" void native_hid_request_home(void);
extern "C" void native_marble_touch_start(void);
extern "C" void native_marble_gpu_start(void);
extern "C" int native_marble_adreno_start(void);
extern "C" volatile uint32_t native_legacy_output_blank;
extern "C" void native_marble_gmu_stop(void);
extern "C" void native_hid_request_tap(unsigned, unsigned);
extern "C" void native_hid_request_contact(unsigned, unsigned, bool);
extern "C" void native_root_block_request_snapshot(void);
extern "C" void native_root_block_capture_log(void);
extern "C" void native_runtime_usb_start(void);
extern "C" void native_marble_watchdog_start(void);
extern "C" void native_runtime_usb_stop(void);
extern "C" void native_marble_buttons_stop(void);
extern "C" void native_runtime_usb_report(char *, unsigned);
extern "C" const ROOT_STAGE_TABLE *native_resident_table(void);
extern "C" void native_marble_buttons_pulse(unsigned);
extern "C" void native_marble_display_snapshot(void);
extern "C" void native_marble_display_timing_request(void);
extern "C" void native_marble_panel_refresh_request(unsigned);
extern "C" void native_marble_rtc_observe(void);
extern "C" void native_marble_rtc_host_sync(uint64_t);

extern "C" void native_marble_usb_start(void);
extern "C" void native_marble_usb_stop(void);
extern "C" void native_marble_usb_report(char *,unsigned);
extern "C" bool native_marble_usb_configured(void);
namespace {
uint64_t watchdogCall(uint64_t function, uint64_t *control = nullptr) {
    register uint64_t x0 __asm__("x0") = function;
    register uint64_t x1 __asm__("x1") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1) ::
        "x2","x3","x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory");
    if (control) *control = x1;
    return x0;
}
IOMemoryMap *rebootMap(uint64_t address, unsigned length) {
    auto *memory=IOMemoryDescriptor::withAddressRange(address,length,kIODirectionInOut | kIOMemoryMapperNone,nullptr);
    auto *mapping=memory ? memory->map(kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(memory);
    return mapping;
}
bool rebootTransfer(volatile uint32_t *channel, uint32_t command) {
    channel[0]=command;
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned tick=0;tick<1000;++tick) {
        uint32_t status=channel[2];
        if (status&1) return (status&15)==1;
        IODelay(1);
    }
    return false;
}
void rebootBootloader() {
    IOMemoryMap *core=rebootMap(0xc400000,0x3000), *config=rebootMap(0xc42d000,0x4000);
    IOMemoryMap *observer=rebootMap(0xc440000,0x80000), *writer=nullptr, *imem=nullptr;
    bool ready=false;
    if (core && config && observer) {
        auto *table=reinterpret_cast<volatile uint32_t *>(core->getVirtualAddress());
        auto *owners=reinterpret_cast<volatile uint32_t *>(config->getVirtualAddress());
        uint32_t version=table[0];
        bool v7=version>=0x70000000;
        unsigned apid=v7 ? 1024 : 512;
        if (version>=0x50000000) for (unsigned index=0;index<(v7?1024u:512u);++index) {
            unsigned offset=(v7?0x2000:0x900)+4*index;
            unsigned owner=(v7?0:0x700)+4*index;
            if (((table[offset/4]>>8)&0xfff)==0x71 && (owners[owner/4]&7)==0) apid=index;
        }
        if (apid<(v7?1024u:512u)) {
            writer=rebootMap(0xc500000ULL+apid*(v7?0x1000:0x10000),0x1000);
            if (writer) {
                auto *rd=reinterpret_cast<volatile uint32_t *>(observer->getVirtualAddress()+apid*(v7?0x20:0x80));
                auto *wr=reinterpret_cast<volatile uint32_t *>(writer->getVirtualAddress());
                // marble's PMK8350 SDAM restart cell is SID 0, address 0x7148, bits 1..7.
                if (rebootTransfer(rd,(1u<<27)|(0x48u<<4))) {
                    uint32_t previous=rd[6]&255;
                    wr[4]=(previous&1)|(2u<<1);
                    __asm__ volatile("dsb sy" ::: "memory");
                    ready=rebootTransfer(wr,0x48u<<4) && rebootTransfer(rd,(1u<<27)|(0x48u<<4)) && ((rd[6]>>1)&127)==2;
                    IOLog("MarbleReboot: arbiter=%x apid=%u reason=%x->%x ready=%u\n",version,apid,previous,rd[6]&255,ready);
                }
            }
        }
        if (ready) {
            imem=rebootMap(0x146aa000,0x1000);
            if (imem) {
                reinterpret_cast<volatile uint32_t *>(imem->getVirtualAddress())[0x65c/4]=0x77665500;
                __asm__ volatile("dsb sy" ::: "memory");
            }
            native_marble_buttons_stop();
            native_root_block_capture_log();
            native_runtime_usb_stop();
            watchdogCall(0x84000009);
        }
    }
    IOLog("MarbleReboot: bootloader reset returned ready=%u\n",ready);
    OSSafeReleaseNULL(imem); OSSafeReleaseNULL(writer); OSSafeReleaseNULL(observer);
    OSSafeReleaseNULL(config); OSSafeReleaseNULL(core);
}
}
extern "C" void native_runtime_usb_start(void){
    unsigned mode=0;
    PE_parse_boot_argn("rootstage-runtime-usb",&mode,sizeof(mode));
    if(mode!=3)native_marble_usb_start();
}
extern "C" void native_runtime_usb_stop(void){native_marble_usb_stop();}
extern "C" void native_runtime_usb_report(char *out,unsigned size){native_marble_usb_report(out,size);}
extern "C" bool native_runtime_usb_configured(void){return native_marble_usb_configured();}
extern "C" void native_marble_reboot_bootloader(void){rebootBootloader();}
