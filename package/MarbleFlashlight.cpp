// SPDX-License-Identifier: BSD-2-Clause-Patent
// Marble PM8350C. Separate SPMI arbiter channel from haptics and buttons.
// Register layout per Qualcomm's mvflash_4ch_regs, channel routing per live DTS.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <sys/errno.h>
#include "MarbleFlashlight.h"
#include "MarbleMicrosecondDelay.h"
#include "MarbleTorchPolicy.h"

extern "C" {
volatile uint32_t marble_flashlight_stats[32];
extern volatile int32_t native_battery_stats[16];
void marble_torch_publish(unsigned);
}
namespace {
constexpr uint32_t kFlashPpid=0x2ee;
IOLock *lock;
bool ready, broken, dirty;
unsigned step;
uint64_t expires, started;
uint64_t nowMS() {
    uint64_t ns=0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/1000000;
}
struct Window {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *va = nullptr;
    bool open(uint64_t address, uint64_t bytes) {
        auto *memory = IODeviceMemory::withRange(address, bytes);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        OSSafeReleaseNULL(memory);
        va = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
        return va != nullptr;
    }
};
Window core, config, observer, writer;
uint32_t version, apids, mapOffset, ownerOffset, observerStride, channelStride;
unsigned flashApid=~0u;
void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }
int transfer(volatile uint32_t *channel, uint32_t command) {
    barrier(); channel[0] = command; barrier();
    for (unsigned us = 0; us < 1000; ++us) {
        uint32_t status = channel[2];
        if (status & 1) return (status & 14) ? int(status) : 0;
        marbleMicrosecondDelay(1);
    }
    return ETIMEDOUT;
}
bool mappingStillValid() {
    if (!core.va || flashApid >= apids) return false;
    uint32_t mapping = core.va[(mapOffset + 4 * flashApid) / 4];
    return !(config.va[(ownerOffset+4*flashApid)/4]&7) && mapping && ((mapping >> 8) & 0xfff) == kFlashPpid && (mapping & (1u << 24));
}
int readReg(uint8_t reg, uint8_t &value) {
    if (!mappingStillValid()) return ENXIO;
    auto *channel = observer.va + observerStride * flashApid / 4;
    int result = transfer(channel, (1u << 27) | (uint32_t(reg) << 4));
    if (!result) value = uint8_t(channel[6]);
    return result;
}
struct Bus {
    bool update(uint8_t reg,uint8_t bits,uint8_t value) {
        uint8_t old=0,actual=0;
        if (!MarbleTorch::allowed(reg) || !writer.va || readReg(reg,old)) return false;
        uint8_t next=uint8_t((old&~bits)|(value&bits));
        if (!mappingStillValid()) return false;
        writer.va[4]=next;
        bool ok=!transfer(writer.va,uint32_t(reg)<<4) && !readReg(reg,actual) && actual==next;
        if (!ok) {++marble_flashlight_stats[7];marble_flashlight_stats[16]=reg;}
        if (reg==0x4e) marble_flashlight_stats[12]=actual;
        if (reg==0x46) marble_flashlight_stats[13]=actual;
        return ok;
    }
} bus;
bool safe() {
    uint8_t fault=0,status=0,rt=0;
    if (readReg(6,fault) || readReg(7,status) || readReg(0x10,rt)) return false;
    auto *s=marble_flashlight_stats;
    s[8]=fault;s[9]=status;s[14]=rt;s[15]=uint32_t(native_battery_stats[4]);
    return native_battery_stats[0]==4 && (native_battery_stats[5]&1) &&
        MarbleTorch::healthy(int(s[15]),fault,status,rt);
}
void publish() {
    marble_flashlight_stats[4]=step;
    marble_flashlight_stats[5]=step*25;
    marble_torch_publish(broken?255:step);
}
bool extinguish() {
    if (dirty) {
        dirty=!MarbleTorch::dark(bus);
        if (dirty) broken=true;
        else {step=0;++marble_flashlight_stats[18];}
    }
    publish();
    return !dirty;
}
void guard(void *,wait_result_t) {
    thread_set_thread_name(current_thread(),"marble-torch");
    IOLockLock(lock);
    for (;;) {
        if (!dirty) {IOLockSleep(lock,&dirty,THREAD_UNINT);continue;}
        const uint64_t now=nowMS();
        if (broken || now>=expires || now-started>=300000 || !safe()) {
            ++marble_flashlight_stats[17];
            extinguish();
        }
        if (dirty) {
            uint64_t deadline;
            clock_interval_to_deadline(100,kMillisecondScale,&deadline);
            IOLockSleepDeadline(lock,&dirty,deadline,THREAD_UNINT);
        }
    }
}
bool setup() {
    if (!core.open(0xc400000, 0x3000) || !config.open(0xc42d000, 0x4000) ||
        !observer.open(0xc440000, 0x80000)) return false;
    version = core.va[0]; marble_flashlight_stats[1] = version;
    if (version >= 0x70000000 && version < 0x80000000) {
        apids = core.va[1] & 0x7ff; mapOffset = 0x2000; ownerOffset = 0;
        observerStride = 0x20; channelStride = 0x1000;
    } else if (version >= 0x50000000 && version < 0x70000000) {
        apids = 512; mapOffset = 0x900; ownerOffset = 0x700;
        observerStride = 0x80; channelStride = 0x10000;
    } else return false;
    if (!apids || apids>1024) return false;
    marble_flashlight_stats[2] = apids;
    for (unsigned i = 0; i < apids; ++i) {
        uint32_t mapping = core.va[(mapOffset + 4 * i) / 4];
        if (mapping && ((mapping >> 8) & 0xfff) == kFlashPpid && (mapping & (1u << 24)) &&
            !(config.va[(ownerOffset + 4 * i) / 4] & 7)) { flashApid = i; break; }
    }
    if (!mappingStillValid()) return false;
    if (!writer.open(0xc500000ULL + channelStride * flashApid, 0x1000)) return false;

    uint8_t type=0,sub=0,en=0,mod=0;
    marble_flashlight_stats[3]=flashApid;
    if (readReg(4,type) || readReg(5,sub)) return false;
    marble_flashlight_stats[10]=type;marble_flashlight_stats[11]=sub;
    return type==0x18 && sub==7 && !readReg(0x4e,en) && !(en&15) &&
        !readReg(0x46,mod) && !(mod&128);
}
}
extern "C" int marble_torch_request(unsigned n) {
    if (!__atomic_load_n(&ready,__ATOMIC_ACQUIRE) || n>4) return ENXIO;
    IOLockLock(lock);
    ++marble_flashlight_stats[19];
    int rc=0;
    if (!n) rc=extinguish()?0:EIO;
    else if (broken || !safe()) {extinguish();rc=EBUSY;}
    else {
        uint64_t now=nowMS();
        if (step!=n) {
            uint8_t en=0,mod=0;
            if (dirty && !extinguish()) rc=EIO;
            else if (readReg(0x4e,en) || (en&15) || readReg(0x46,mod) || (mod&128)) rc=EBUSY;
            else {
                dirty=true;
                if (MarbleTorch::light(bus,n) && safe()) {
                    started=now;step=n;++marble_flashlight_stats[6];publish();
                } else {broken=true;extinguish();rc=EIO;}
            }
        }
        if (!rc) expires=now+6500;
        IOLockWakeup(lock,&dirty,false);
    }
    marble_flashlight_stats[20]=uint32_t(rc);
    IOLockUnlock(lock);
    return rc;
}
extern "C" void native_marble_flashlight_quiesce(void) {
    if (!__atomic_exchange_n(&ready,false,__ATOMIC_ACQ_REL)) return;
    // Panic path may have stopped a CPU holding the lock. No allocation or sleep.
    if (dirty) (void)MarbleTorch::dark(bus);
}
extern "C" void native_marble_flashlight_start(void) {
    auto *s=marble_flashlight_stats;
    if (s[0]) return;
    s[0]=1;
    if (!setup()) {s[0]=0xffffffffu;return;}
    lock=IOLockAlloc();
    thread_t thread=nullptr;
    if (!lock || kernel_thread_start(guard,nullptr,&thread)) {s[0]=0xfffffffeu;return;}
    thread_deallocate(thread);
    __atomic_store_n(&ready,true,__ATOMIC_RELEASE);
    s[0]=2;publish();
}
