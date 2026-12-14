"""Run the iOS 18 cable worker with scripted UCSI and AppleUSBXDCI events."""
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
    int cable(bool on) {
        assert(!locked && calls.size()<10);
        calls.push_back(on);
        if (on && bounceInConnect) {
            bounceInConnect=false;
            native_marble_usb_vbus(0);
            native_marble_usb_vbus(1);
        }
        if (failures) { --failures; return -1; }
        return kIOReturnSuccess;
    }
};
static Controller instance, *controller=&instance;
''' + section('void cableWorker(', 'void startWorker(') + r'''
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
                    '-', '-o', binary], input=program, text=True, check=True)
    subprocess.run([binary], check=True)
print('Apple USB cable worker passed replug, duplicate, in-flight and bounded failure cases')
