// SPDX-License-Identifier: BSD-2-Clause-Patent
// Input-only adaptation of breezeczz/unixnu-xigua cba129f XiguaIOA2Audio.
// The stock IOAudio2Device owns access checks, engine state and notifications.
#include "xigua/OriginalIOAudio2ABI.h"
#include "xigua/XiguaIOA2Audio.h"
#include "audio/MarbleCodecClock.h"
#include "audio/MarbleInputAbi.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <sys/systm.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
volatile uint32_t native_xigua_ioa2[20];
void marble_ioa2_init(void) __asm__("__GLOBAL__sub_I_MarbleCodecDevice.cpp");
bool marble_input_publish(void);
void marble_input_close(void *);
int marble_input_read(void *,int16_t *,unsigned,unsigned *);
void marble_ioa2_super_free(IOAudio2Device *);
bool marble_ioa2_super_start(IOAudio2Device *,IOService *);
void marble_ioa2_super_stop(IOAudio2Device *,IOService *);
IOReturn marble_ioa2_super_start_io(IOAudio2Device *);
IOReturn marble_ioa2_super_stop_io(IOAudio2Device *);
IOAudio2EngineStatus *marble_ioa2_super_status(const IOAudio2Device *);
}
namespace {
#include "MarbleIOAudioHelpers.inc"
constexpr unsigned frames=XIGUA_IOA2_RING_FRAMES;
constexpr unsigned maxPull=960;
static_assert(XIGUA_IOA2_RATE==MARBLE_INPUT_RATE && maxPull<=MARBLE_INPUT_MAX_FRAMES);
static_assert(!(frames&(frames-1)));
static auto *const diag=native_xigua_ioa2;
static const OSMetaClass *parentClass;
static bool setArray(IOService *s,const char *key,OSArray *a) {
    if (!a) return false;
    const bool ok=s->setProperty(key,a);
    a->release();return ok;
}
static bool selector(IOService *s) {
    auto *item=OSDictionary::withCapacity(2);
    auto *select=OSArray::withCapacity(1);
    auto *control=OSDictionary::withCapacity(8);
    auto *list=OSArray::withCapacity(1);
    const bool ok=item && select && control && list &&
        setU32(item,"value",kSelectorIMic) && setStr(item,"name","Bottom") &&
        select->setObject(item) && setU32(control,"control ID",kDataSourceControlID) &&
        setU32(control,"base class",kClassSelector) && setU32(control,"class",kClassDataSource) &&
        setU32(control,"scope",kScopeInput) && setU32(control,"element",0) &&
        control->setObject("read only",kOSBooleanFalse) && setU32(control,"value",kSelectorIMic) &&
        control->setObject("selectors",select) && list->setObject(control) && s->setProperty("controls",list);
    OSSafeReleaseNULL(item);OSSafeReleaseNULL(select);OSSafeReleaseNULL(control);OSSafeReleaseNULL(list);
    return ok;
}
static bool micPort(IOService *s) {
    auto *data=OSData::withBytes(&kPortMicBottom,sizeof kPortMicBottom);
    auto *entry=OSDictionary::withCapacity(7);
    auto *list=OSArray::withCapacity(1);
    const bool ok=data && entry && list && s->setProperty("ptyp",data) &&
        setU32(entry,"property selector",kPropPortType) && setStr(entry,"registry key","ptyp") &&
        setU32(entry,"property scope",kScopeGlobal) &&
        entry->setObject("property is invariant",kOSBooleanTrue) &&
        entry->setObject("property is settable",kOSBooleanFalse) &&
        setU32(entry,"property data type",kCustomDataRaw) &&
        setU32(entry,"property qualifier data type",0) &&
        list->setObject(entry) && s->setProperty("custom property info",list);
    OSSafeReleaseNULL(data);OSSafeReleaseNULL(entry);OSSafeReleaseNULL(list);
    return ok;
}
}
class MarbleCodecDevice final : public IOAudio2Device {
    OSDeclareDefaultStructors(MarbleCodecDevice)
    IOLock *gate=nullptr;
    IOBufferMemoryDescriptor *buffer=nullptr;
    int16_t *samples=nullptr;
    int16_t scratch[maxPull]={};
    thread_call_t work=nullptr;
    marble_codec::Stream stream{};
    uint64_t anchor=0,seed=0,wrap=0;
    bool pulling=false;
    // VirtualAudio on the iOS 27 xigua reference selects HPMic for the bottom input.
    bool properties() {
        return setProperty("device UID","HPMic") && setProperty("device name","Microphone") &&
            setProperty("device manufacturer","Marble") && setProperty("model UID","HPMic") &&
            setProperty("transport type",kTransportBuiltIn,32) && setProperty("clock domain",kClockDomain,32) &&
            setProperty("sample rate",uint64_t(XIGUA_IOA2_RATE)<<32,64) &&
            setProperty("io buffer frame size",frames,32) && setProperty("allows auto route",kOSBooleanTrue) &&
            setProperty("input latency",XIGUA_IOA2_IN_LATENCY_FRAMES,32) &&
            setProperty("input safety offset",XIGUA_IOA2_IN_SAFETY_FRAMES,32) &&
            micPort(this) && setArray(this,"input streams",makeStreamsArray(1,kTerminalMicrophone)) && selector(this);
    }
    void silence() {
        if (pulling) {marble_input_close(this);pulling=false;++diag[10];}
        if (samples) bzero(samples,buffer->getLength());
        bzero(scratch,sizeof scratch);diag[11]=0;
    }
    void stamp(IOAudio2EngineStatus *s,uint64_t frame,bool initial) {
        if (initial) {s->mClientInputPos=0;s->mClientOutputPos=0;}
        s->mSampleTime=frame;s->mHostTime=anchor+framesToTicks(frame);s->mSeed=seed;
        __atomic_thread_fence(__ATOMIC_RELEASE);
    }
    void schedule() {
        uint64_t next=0;
        clock_interval_to_deadline(5,NSEC_PER_MSEC,&next);
        thread_call_enter_delayed(work,next);
    }
    static void tick(thread_call_param_t param,thread_call_param_t) {
        auto *d=static_cast<MarbleCodecDevice *>(param);
        IOLockLock(d->gate);
        if (d->stream.running) {
            d->pump();
            if (d->stream.running) d->schedule();
        }
        IOLockUnlock(d->gate);
    }
    void pump() {
        auto *st=marble_ioa2_super_status(this);
        if (!st) {++diag[14];halt();return;}
        const auto now=mach_absolute_time();
        const auto current=ticksToFrames(now-anchor);
        const auto period=marble_codec::advance(stream,current,maxPull);
        if (!period.count) return;
        if (period.reset) {silence();++diag[13];}
        const auto pos=__atomic_load_n(&st->mClientInputPos,__ATOMIC_ACQUIRE);
        if (stream.position!=pos) ++diag[8];
        unsigned got=0;
        if (stream.sample(pos)) {
            pulling=true;
            const int rc=marble_input_read(this,scratch,period.count,&got);
            ++diag[9];
            if (rc || got>period.count) {
                diag[15]=rc?unsigned(rc):UINT32_MAX;
                stream.revoke();silence();got=0;
            } else {diag[11]=1;diag[12]+=got;}
        } else if (pulling) silence();
        for (unsigned i=0;i<period.count;++i)
            samples[(period.first+i)&(frames-1)]=i<got?scratch[i]:0;
        bzero(scratch,period.count*sizeof(int16_t));
        const auto boundary=current&~uint64_t(frames-1);
        if (boundary>wrap) {
            wrap=boundary;__atomic_thread_fence(__ATOMIC_RELEASE);
            stamp(st,wrap,false);++diag[16];
        }
    }
    void halt() {
        if (stream.running) ++diag[4];
        stream.stop();silence();diag[5]=0;
    }
public:
    bool start(IOService *provider) override {
        gate=IOLockAlloc();work=thread_call_allocate(tick,this);
        const IOOptionBits options=IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryKernelUserShared);
        const unsigned size=frames*sizeof(int16_t);
        buffer=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,options,size<PAGE_SIZE?PAGE_SIZE:size,PAGE_SIZE);
        samples=buffer?static_cast<int16_t *>(buffer->getBytesNoCopy()):nullptr;
        if (!gate || !work || !samples || !properties()) return false;
        silence();
        if (!marble_ioa2_super_start(this,provider)) return false;
        IOLockLock(gate);
        if (!stream.running) {
            anchor=mach_absolute_time();seed=1;
            if (auto *status=marble_ioa2_super_status(this)) stamp(status,0,true);
        }
        IOLockUnlock(gate);return true;
    }
    void stop(IOService *provider) override {
        IOLockLock(gate);halt();IOLockUnlock(gate);
        thread_call_cancel_wait(work);marble_ioa2_super_stop(this,provider);
    }
    void free() override {
        if (work) {thread_call_cancel_wait(work);thread_call_free(work);work=nullptr;}
        silence();samples=nullptr;OSSafeReleaseNULL(buffer);
        if (gate) {IOLockFree(gate);gate=nullptr;}
        marble_ioa2_super_free(this);
    }
    // The original ...WithFlags methods already dispatch through these two.
    IOReturn startIOEngine() override {
        auto *st=marble_ioa2_super_status(this);
        if (!st || !samples || !work || !gate) return kIOReturnNotReady;
        const auto rc=marble_ioa2_super_start_io(this);
        if (rc) {diag[17]=unsigned(rc);return rc;}
        IOLockLock(gate);
        if (!stream.running) {
            silence();anchor=mach_absolute_time();wrap=0;++seed;
            stamp(st,0,true);stream.start(0);++diag[3];diag[5]=1;schedule();
        }
        IOLockUnlock(gate);return rc;
    }
    IOReturn stopIOEngine() override {
        IOLockLock(gate);halt();IOLockUnlock(gate);
        return marble_ioa2_super_stop_io(this);
    }
    IOReturn getIOBufferForStream(uint32_t streamID,IOOptionBits *opts,IOMemoryDescriptor **mem) override {
        if (!mem || !buffer || streamID!=kStreamID) return kIOReturnBadArgument;
        IOLockLock(gate);
        if (opts) *opts=0;
        buffer->retain();*mem=buffer;stream.mapped=true;++diag[2];
        IOLockUnlock(gate);return kIOReturnSuccess;
    }
    IOReturn setStreamActive(uint32_t streamID,uint32_t active) override {
        if (streamID!=kStreamID || active>1) return kIOReturnBadArgument;
        IOLockLock(gate);stream.activate(active);++diag[active?6:7];
        if (!active) silence();
        IOLockUnlock(gate);return kIOReturnSuccess;
    }
    // Xigua also accepts CoreAudio's client description and fixed-format
    // configuration callbacks. Never retain the client's description.
    IOReturn setClientDescription(uint64_t,int64_t) override {
        ++diag[19];return kIOReturnSuccess;
    }
    IOReturn performConfigChange(IOAudio2Notification *) override {return kIOReturnSuccess;}
    IOReturn setControlValue(uint32_t control,uint32_t value,uint32_t *out) override {
        if (control!=kDataSourceControlID || value!=kSelectorIMic) return kIOReturnBadArgument;
        if (out) *out=value;
        ++diag[18];return kIOReturnSuccess;
    }
};
MarbleCodecDevice::MetaClass MarbleCodecDevice::gMetaClass;
const OSMetaClass *const MarbleCodecDevice::metaClass=&MarbleCodecDevice::gMetaClass;
MarbleCodecDevice::MarbleCodecDevice(const OSMetaClass *meta):IOAudio2Device(meta) {}
MarbleCodecDevice::~MarbleCodecDevice() {}
const OSMetaClass *MarbleCodecDevice::getMetaClass() const {return &gMetaClass;}
MarbleCodecDevice::MetaClass::MetaClass():OSMetaClass("MarbleCodecDevice",parentClass,sizeof(MarbleCodecDevice)) {}
OSDefineDefaultStructors(MarbleCodecDevice,IOAudio2Device)

extern "C" bool marble_input_publish() {
    if (diag[0]) return diag[0]==6;
    diag[0]=1;
    if (!initTimebase()) return false;
    const auto loaded=OSKextLoadKextWithIdentifier("com.apple.iokit.IOAudio2Family");
    diag[1]=unsigned(loaded);
    if (loaded!=kOSReturnSuccess) return false;
    diag[0]=2;
    const OSSymbol *name=OSSymbol::withCString("IOAudio2Device");
    parentClass=name?OSMetaClass::getMetaClassWithName(name):nullptr;
    OSSafeReleaseNULL(name);
    if (!parentClass || parentClass->getClassSize()!=sizeof(IOAudio2Device)) return false;
    diag[0]=3;
    void *load=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!load) return false;
    marble_ioa2_init();
    if (OSMetaClass::postModLoad(load)!=kOSReturnSuccess) return false;
    diag[0]=4;
    auto *provider=IOService::getPlatform();
    auto *device=OSTypeAlloc(MarbleCodecDevice);
    if (!provider || !device || !device->init() || !device->attach(provider)) {
        OSSafeReleaseNULL(device);return false;
    }
    diag[0]=5;
    if (!device->start(provider)) {device->detach(provider);device->release();return false;}
    device->release();diag[0]=6;return true;
}
