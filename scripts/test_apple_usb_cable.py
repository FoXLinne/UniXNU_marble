"""Exercise UCSI cable events and AppleUSBXDCI power and reset on marble."""
import subprocess
import tempfile
from pathlib import Path

package = Path(__file__).resolve().parents[1] / 'package'
source = (package / 'MarbleUsb.cpp').read_text()
resident = (package / 'NativeResident.cpp').read_text()
policy = resident[resident.index('extern "C" bool native_resident_usb_needs_poll(void)\n{'):
                  resident.index('extern "C" uint32_t native_resident_pending_wake_command')]


def section(start, end):
    return source[source.index(start):source.index(end, source.index(start))]

program = r'''
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <vector>
#include "QcomUcsi.h"
static bool usbDoorbell;
static int *usb_host;
''' + policy + r'''
using IOLock = int;
using IOReturn = int;
using wait_result_t = int;
constexpr int THREAD_UNINT=0, kIOReturnSuccess=0;
static uint32_t native_usb_stats[54];
static bool locked;
static unsigned failures, delays;
static std::vector<int> calls;
static bool bounceInConnect;
static void IOLockLock(IOLock *) { assert(!locked); locked=true; }
static void IOLockUnlock(IOLock *) { assert(locked); locked=false; }
static void IOLockWakeup(IOLock *, void *, bool) { assert(locked); }
static void thread_terminate(int) {}
static int current_thread() { return 1; }
static void IOSleep(unsigned ms) {
    assert(!locked && ms && ms<=500 && delays<6);
    ++delays;
}
struct IOService {
    static IOService *getResourceService(){static IOService s;return &s;}
    void setProperty(const char *,const char *) {}
    void removeProperty(const char *) {}
};
''' + section('IOLock *gRoleLock;', 'void stage(') + section(
    'extern "C" void native_marble_usb_vbus(', 'extern "C" void native_marble_usb_start(') + r'''
static void IOLockSleep(IOLock *, void *, int) {
    assert(locked);
    gStopping=true; // Return to the test at the next idle point.
}
struct Controller {
    int getWorkLoop() {
        if (failures) { --failures; calls.push_back(gDetachPending ? 0 : gWanted); return 0; }
        return 1;
    }
    static constexpr int kIOReturnNotReady=-1;
    int XDCI_CABLE_CONNECT() { return notify(true); }
    int XDCI_CABLE_DISCONNECT() { return notify(false); }
''' + section('    IOReturn cable(bool connected)', '    uint32_t XDCI_PERIODIC_USAGE') + r'''
    int notify(bool on) {
        assert(!locked && calls.size()<10);
        calls.push_back(on);
        if (on && bounceInConnect) {
            bounceInConnect=false;
            native_marble_usb_vbus(0);
            native_marble_usb_vbus(1);
        }
        return 1; // Observed at startup before configd supplies its descriptor.
    }
};
static Controller instance, *controller=&instance;
''' + section('void cableWorker(', 'void startWorker(') + r'''
#include "RuntimeUsbRegisters.h"
constexpr int kIOReturnTimeout=-2, kIOReturnNotReady=-1;
static bool gPhyInitialized=true, clocks=true, present=true;
constexpr unsigned kHsPhyControl=0, kHsVbusOverride=3;
static struct {uint32_t va[1]={3};} gScratch;
static unsigned recoveries, resets, repeaterRestarts;
static bool delayedReset;
static struct {uint32_t va[1024];} gCoreMap;
static bool waitBits(volatile uint32_t *reg, uint32_t mask, uint32_t value, unsigned ms) {
    assert(reg==gCoreMap.va+0x704/4 && mask==DWC3_DCTL_CSFTRST && value==0 && ms==10);
    return delayedReset;
}
static bool restartRepeater() {assert(!present);++repeaterRestarts;return true;}
static void vbusOverride(bool on) {present=on;gScratch.va[0]=on?3:0;}
static bool boardClocks() {return clocks;}
static void resetCore() {assert(!present); ++recoveries;}
static void resetPhy(bool sleepable) {assert(sleepable && !present);}
static void initializePhy() {assert(!present);}
struct AppleUSBXDCI {
    uint32_t regs[1024]={};
    int error=0;
    bool persistent=false;
    uint32_t read(uint32_t offset) {return regs[offset/4];}
    void write(uint32_t offset,uint32_t v) {regs[offset/4]=v;}
    int XDCI_CONTROLLER_RESET() {
        ++resets;
        assert(!(read(0x200)&0x140) && !(read(0x2c0)&0x20000));
        int result=error;
        if(!persistent)error=0;
        return result;
    }
};
struct Reset : AppleUSBXDCI {
''' + section('    bool recoveryUsed =', 'public:') + r'''
};
static void resetCases() {
    Reset r;
    r.write(0x200,0x154); r.write(0x2c0,0x20011);
    assert(!r.resetController() && resets==1 && !recoveries);
    assert(r.read(0x200)==0x14 && r.read(0x2c0)==0x11);
    r.error=kIOReturnTimeout;
    r.write(0x704,DWC3_DCTL_CSFTRST|DWC3_DCTL_RUN_STOP);
    assert(r.resetController()==kIOReturnTimeout && !recoveries);
    r.write(0x704,DWC3_DCTL_CSFTRST);
    r.error=-3; assert(r.resetController()==-3 && !recoveries);
    r.error=kIOReturnTimeout;
    assert(!r.resetController() && recoveries==1 && resets==5 && present);
    Reset fault;
    fault.write(0x704,DWC3_DCTL_CSFTRST);
    fault.error=kIOReturnTimeout;fault.persistent=true;
    assert(fault.resetController()==kIOReturnTimeout && recoveries==2 && present);
    assert(fault.resetController()==kIOReturnTimeout && recoveries==2 && resets==8);
    gStopping=true;
    assert(fault.resetController()==kIOReturnNotReady && resets==8);
    assert(repeaterRestarts==2);
    gStopping=false;
    delayedReset=true;
    assert(fault.resetController()==kIOReturnSuccess && recoveries==2);
    delayedReset=false;
    gStopping=false;
}
static void run(const char *test, std::vector<int> expected) {
    cableWorker(nullptr,0);
    if(calls!=expected) {
        fprintf(stderr,"%s: expected ",test);
        for(int v:expected)fprintf(stderr,"%d",v);
        fprintf(stderr,", got ");
        for(int v:calls)fprintf(stderr,"%d",v);
        fprintf(stderr,"\n");
        exit(1);
    }
    assert(!locked);
    gStopping=false;
    calls.clear();
    delays=0;
}
int main() {
    resetCases();
    QcomUcsi u{};
    uint8_t msg[64]={}, out[QCOM_UCSI_MAX_MESSAGE]={};
    ucsi_put32(msg,QCOM_UCSI_OWNER);
    ucsi_put32(msg+8,kUcsiOpRead);
    auto reply=[&](uint32_t cci) {
        ucsi_put32(msg+12+kUcsiOffCci,cci);
        return ucsi_receive(&u,msg,sizeof msg,out);
    };
    ucsi_start(&u,out);
    assert(reply(0) && u.state==kUcsiResetting);
    assert(ucsi_reply_timeout(&u,out)==12 && ucsi_get32(out+8)==kUcsiOpRead);
    assert(reply(kUcsiCciResetComplete) && !u.missedReplies);
    assert(reply(kUcsiCciCommandComplete) && u.state==kUcsiAckEnable);
    assert(reply(kUcsiCciAckComplete) && u.state==kUcsiAskStatus);
    ucsi_put32(msg+12+kUcsiOffMessageIn,(1u<<19)|(1u<<21)|(1u<<29));
    assert(reply(kUcsiCciCommandComplete|(4u<<8)) && u.connected && u.usb);
    for(unsigned i=0;i<3;++i) assert(ucsi_reply_timeout(&u,out)==12);
    assert(!ucsi_reply_timeout(&u,out) && !u.status_valid && u.state==kUcsiFailed);
    assert(!reply(kUcsiCciAckComplete) && u.state==kUcsiFailed);
    ucsi_put32(msg+8,kUcsiOpNotify);
    assert(ucsi_receive(&u,msg,12,out)==12 && u.state==kUcsiFirstRead && u.errors==1);
    ucsi_put32(msg+8,kUcsiOpRead);
    assert(reply(0) && u.state==kUcsiResetting);
    for(unsigned i=0;i<=kUcsiPollsPerCommand;++i) {
        assert(!reply(kUcsiCciBusy));
        ucsi_tick(&u,out);
    }
    assert(u.state==kUcsiFailed && !u.polling && u.errors==2);
    IOLock lock=0;
    assert(!native_resident_usb_needs_poll());
    usb_host=&lock;
    assert(native_resident_usb_needs_poll());
    usbDoorbell=true;
    assert(!native_resident_usb_needs_poll());
    gRoleLock=&lock;
    run("initial",{1});
    native_marble_usb_vbus(1);
    run("duplicate",{});
    native_marble_usb_vbus(0);
    native_marble_usb_vbus(1);
    run("quick replug",{0,1});
    native_marble_usb_vbus(0);
    run("unplug",{0});
    bounceInConnect=true;
    native_marble_usb_vbus(1);
    run("replug during connect",{1,0,1});
    failures=1;
    native_marble_usb_vbus(0);
    native_marble_usb_vbus(1);
    run("failed disconnect",{0,0,1});
    failures=100;
    native_marble_usb_vbus(0);
    run("bounded retries",{0,0,0,0});
    native_marble_usb_vbus(0);
    run("no retry storm",{});
    failures=0;
    native_marble_usb_vbus(1);
    run("new edge recovers",{0,1});
    native_marble_usb_vbus(0);
    run("cable removed",{0});
    failures=1;
    native_marble_usb_vbus(1);
    run("failed connect",{1,1});
}
'''
with tempfile.TemporaryDirectory(prefix='marble-xdci-') as directory:
    binary = Path(directory) / 'worker'
    subprocess.run(['c++', '-x', 'c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    '-I', str(package), '-', '-o', binary], input=program, text=True, check=True)
    subprocess.run([binary], check=True)
print('Apple USB cable worker passed UCSI timeout recovery, replug, duplicate, in-flight and bounded failure cases')
