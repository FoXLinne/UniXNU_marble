// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-kernel IOAudio2Device endpoints ("Speaker", "Receiver", "HPMic") for xigua iOS 27.0.1 (24A446).
// Subclasses stock prelinked com.apple.iokit.IOAudio2Family so stock audiomxd (HALS_IOA2Manager)
// discovers and drives all three physical endpoints directly with ZERO userspace HAL plugins.

#include "OriginalIOAudio2ABI.h"
#include "XiguaHapticsAudio.h"
#include "XiguaIOA2Audio.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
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
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/systm.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
volatile int32_t native_audio_service[8];
struct XiguaIOA2SharedState g_xigua_ioa2_state = {};

// Direct super-method thunks in IOAudio2Bindings.S (avoids -fapple-kext __ZTV14IOAudio2Device lookup).
void xigua_ioa2_super_free(IOAudio2Device *self);
bool xigua_ioa2_super_start(IOAudio2Device *self, IOService *provider);
IOReturn xigua_ioa2_super_startIOEngine(IOAudio2Device *self);
IOReturn xigua_ioa2_super_stopIOEngine(IOAudio2Device *self);
IOReturn xigua_ioa2_super_startIOEngineWithFlags(IOAudio2Device *self, uint32_t flags, uint64_t *outStatus);
IOReturn xigua_ioa2_super_stopIOEngineWithFlags(IOAudio2Device *self, uint32_t flags, uint64_t *outStatus);
IOAudio2EngineStatus *xigua_ioa2_super_getIOEngineStatus(const IOAudio2Device *self);
}

namespace {

enum class EndpointKind : uint32_t {
    Speaker = 0,
    Receiver = 1,
    HPMic = 2,
    Actuator = 3,
};

constexpr uint32_t kStreamID = 1u;
constexpr uint32_t kVolumeControlID = 1u;
constexpr uint32_t kDataSourceControlID = 2u;
constexpr uint32_t kClockDomain = 1u;

// FourCC helpers
constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return (uint32_t(uint8_t(a)) << 24) | (uint32_t(uint8_t(b)) << 16) |
           (uint32_t(uint8_t(c)) << 8) | uint32_t(uint8_t(d));
}

constexpr uint32_t kTransportBuiltIn = fourcc('b', 'l', 't', 'n');
constexpr uint32_t kFormatLPCM = fourcc('l', 'p', 'c', 'm');
constexpr uint32_t kFormatFlagsSignedIntPacked = 0x0cu; // kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked
constexpr uint32_t kTerminalSpeaker = fourcc('s', 'p', 'k', 'r');
constexpr uint32_t kTerminalReceiver = fourcc('r', 'c', 'v', 'r');
constexpr uint32_t kTerminalMicrophone = fourcc('m', 'i', 'c', 'r');
constexpr uint32_t kPortSpeaker = fourcc('p', 's', 'p', 'k');
constexpr uint32_t kPortReceiver = fourcc('p', 'r', 'e', 'c');
constexpr uint32_t kPortMicBottom = fourcc('p', 'm', 'b', 'i');
constexpr uint32_t kPortActuator = fourcc('p', 'a', 'c', 't');
constexpr uint32_t kClassLevel = fourcc('l', 'e', 'v', 'l');
constexpr uint32_t kClassVolume = fourcc('v', 'l', 'm', 'e');
constexpr uint32_t kClassSelector = fourcc('s', 'l', 'c', 't');
constexpr uint32_t kClassDataSource = fourcc('d', 's', 'r', 'c');
constexpr uint32_t kScopeOutput = fourcc('o', 'u', 't', 'p');
constexpr uint32_t kScopeInput = fourcc('i', 'n', 'p', 't');
constexpr uint32_t kScopeGlobal = fourcc('g', 'l', 'o', 'b');
constexpr uint32_t kSelectorIMic = fourcc('i', 'm', 'i', 'c');
constexpr uint32_t kSelectorSMic = fourcc('s', 'm', 'i', 'c');
constexpr uint32_t kPropPortType = fourcc('p', 't', 'y', 'p');
constexpr uint32_t kCustomDataRaw = fourcc('r', 'a', 'w', 'w');

// GCD-reduced rational ratio: ticks / frames = gTicksPerFrameNum / gTicksPerFrameDen.
// On SM8550 19.2 MHz (numer=625, denom=12): 400 / 1 exact -> zero 128-bit division needed!
uint64_t gTicksPerFrameNum = 0;
uint64_t gTicksPerFrameDen = 0;

uint64_t gcd64(uint64_t a, uint64_t b) {
    while (b) {
        const uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a ? a : 1;
}

bool initTimebase() {
    if (gTicksPerFrameNum && gTicksPerFrameDen) return true;
    mach_timebase_info_data_t tb = {};
    clock_timebase_info(&tb);
    if (!tb.numer || !tb.denom) return false;
    const uint64_t num = uint64_t(NSEC_PER_SEC) * tb.denom;
    const uint64_t den = uint64_t(XIGUA_IOA2_RATE) * tb.numer;
    const uint64_t g = gcd64(num, den);
    gTicksPerFrameNum = num / g;
    gTicksPerFrameDen = den / g;
    return gTicksPerFrameNum != 0 && gTicksPerFrameDen != 0;
}

uint64_t ticksToFrames(uint64_t ticks) {
    // frames = ticks * gTicksPerFrameDen / gTicksPerFrameNum
    const uint64_t q = ticks / gTicksPerFrameNum;
    const uint64_t r = ticks % gTicksPerFrameNum;
    return q * gTicksPerFrameDen + (r * gTicksPerFrameDen) / gTicksPerFrameNum;
}

uint64_t framesToTicks(uint64_t frames) {
    // ticks = frames * gTicksPerFrameNum / gTicksPerFrameDen
    const uint64_t q = frames / gTicksPerFrameDen;
    const uint64_t r = frames % gTicksPerFrameDen;
    return q * gTicksPerFrameNum + (r * gTicksPerFrameNum) / gTicksPerFrameDen;
}

bool setU32(OSDictionary *dict, const char *key, uint32_t val) {
    OSNumber *n = OSNumber::withNumber(val, 32);
    if (!n) return false;
    const bool ok = dict->setObject(key, n);
    n->release();
    return ok;
}

bool setU64(OSDictionary *dict, const char *key, uint64_t val) {
    OSNumber *n = OSNumber::withNumber(val, 64);
    if (!n) return false;
    const bool ok = dict->setObject(key, n);
    n->release();
    return ok;
}

bool setStr(OSDictionary *dict, const char *key, const char *val) {
    OSString *s = OSString::withCString(val);
    if (!s) return false;
    const bool ok = dict->setObject(key, s);
    s->release();
    return ok;
}

OSDictionary *makeFormatDict(uint32_t channels, bool ranged) {
    OSDictionary *fmt = OSDictionary::withCapacity(10);
    if (!fmt) return nullptr;
    const uint64_t rateQ32 = uint64_t(XIGUA_IOA2_RATE) << 32;
    const uint32_t bpf = channels * sizeof(int16_t);
    bool ok = true;
    if (ranged) {
        ok &= setU64(fmt, "min sample rate", rateQ32);
        ok &= setU64(fmt, "max sample rate", rateQ32);
    } else {
        ok &= setU64(fmt, "sample rate", rateQ32);
    }
    ok &= setU32(fmt, "format ID", kFormatLPCM);
    ok &= setU32(fmt, "format flags", kFormatFlagsSignedIntPacked);
    ok &= setU32(fmt, "bytes per packet", bpf);
    ok &= setU32(fmt, "frames per packet", 1u);
    ok &= setU32(fmt, "bytes per frame", bpf);
    ok &= setU32(fmt, "channels per frame", channels);
    ok &= setU32(fmt, "bits per channel", 16u);
    if (!ok) {
        fmt->release();
        return nullptr;
    }
    return fmt;
}

OSArray *makeStreamsArray(uint32_t channels, uint32_t terminalType) {
    OSDictionary *stream = OSDictionary::withCapacity(6);
    OSDictionary *curFmt = makeFormatDict(channels, false);
    OSDictionary *availFmt = makeFormatDict(channels, true);
    OSArray *availList = OSArray::withCapacity(1);
    OSArray *streams = OSArray::withCapacity(1);
    if (!stream || !curFmt || !availFmt || !availList || !streams) {
        OSSafeReleaseNULL(stream);
        OSSafeReleaseNULL(curFmt);
        OSSafeReleaseNULL(availFmt);
        OSSafeReleaseNULL(availList);
        OSSafeReleaseNULL(streams);
        return nullptr;
    }
    bool ok = availList->setObject(availFmt);
    ok &= setU32(stream, "stream ID", kStreamID);
    ok &= setU32(stream, "starting channel", 1u);
    ok &= setU32(stream, "terminal type", terminalType);
    ok &= setU32(stream, "buffer mapping options", 1u); // kIOMapAnywhere (required by HALB_UCObject::MapMemory)
    ok &= stream->setObject("current format", curFmt);
    ok &= stream->setObject("available formats", availList);
    ok &= streams->setObject(stream);
    curFmt->release();
    availFmt->release();
    availList->release();
    stream->release();
    if (!ok) {
        streams->release();
        return nullptr;
    }
    return streams;
}

OSArray *makeVolumeControlsArray(uint32_t currentValue) {
    OSDictionary *ctrl = OSDictionary::withCapacity(10);
    OSDictionary *seg = OSDictionary::withCapacity(4);
    OSArray *rangeMap = OSArray::withCapacity(1);
    OSArray *controls = OSArray::withCapacity(1);
    if (!ctrl || !seg || !rangeMap || !controls) {
        OSSafeReleaseNULL(ctrl);
        OSSafeReleaseNULL(seg);
        OSSafeReleaseNULL(rangeMap);
        OSSafeReleaseNULL(controls);
        return nullptr;
    }
    // Linear dB mapping for CoreAudio: integer 0..100 -> -36.0 dB .. 0.0 dB (0.36 dB/step).
    // Matches ShengAudio's -36 dB..0 dB loudness range in Q32.32 signed fixed-point.
    const int64_t startDbQ32 = int64_t(-36) << 32;
    const int64_t dbPerStepQ32 = (int64_t(36) << 32) / 100;
    bool ok = setU32(seg, "start int value", 0u);
    ok &= setU64(seg, "start db value", static_cast<uint64_t>(startDbQ32));
    ok &= setU32(seg, "integer steps", 100u);
    ok &= setU64(seg, "db per step", static_cast<uint64_t>(dbPerStepQ32));
    ok &= rangeMap->setObject(seg);

    ok &= setU32(ctrl, "control ID", kVolumeControlID);
    ok &= setU32(ctrl, "base class", kClassLevel);
    ok &= setU32(ctrl, "class", kClassVolume);
    ok &= setU32(ctrl, "scope", kScopeOutput);
    ok &= setU32(ctrl, "element", 0u);
    ok &= ctrl->setObject("read only", kOSBooleanFalse);
    ok &= setU32(ctrl, "value", currentValue);
    ok &= ctrl->setObject("range map", rangeMap);
    ok &= setU32(ctrl, "transfer function", 0u);
    ok &= controls->setObject(ctrl);

    seg->release();
    rangeMap->release();
    ctrl->release();
    if (!ok) {
        controls->release();
        return nullptr;
    }
    return controls;
}

OSArray *makeMicControlsArray(uint32_t currentSelector) {
    OSDictionary *ctrl = OSDictionary::withCapacity(9);
    OSDictionary *s1 = OSDictionary::withCapacity(2);
    OSDictionary *s2 = OSDictionary::withCapacity(2);
    OSArray *selectors = OSArray::withCapacity(2);
    OSArray *controls = OSArray::withCapacity(1);
    if (!ctrl || !s1 || !s2 || !selectors || !controls) {
        OSSafeReleaseNULL(ctrl);
        OSSafeReleaseNULL(s1);
        OSSafeReleaseNULL(s2);
        OSSafeReleaseNULL(selectors);
        OSSafeReleaseNULL(controls);
        return nullptr;
    }
    bool ok = setU32(s1, "value", kSelectorIMic) && setStr(s1, "name", "Bottom");
    ok &= setU32(s2, "value", kSelectorSMic) && setStr(s2, "name", "Front");
    ok &= selectors->setObject(s1) && selectors->setObject(s2);

    ok &= setU32(ctrl, "control ID", kDataSourceControlID);
    ok &= setU32(ctrl, "base class", kClassSelector);
    ok &= setU32(ctrl, "class", kClassDataSource);
    ok &= setU32(ctrl, "scope", kScopeInput);
    ok &= setU32(ctrl, "element", 0u);
    ok &= ctrl->setObject("read only", kOSBooleanFalse);
    ok &= setU32(ctrl, "value", currentSelector);
    ok &= ctrl->setObject("selectors", selectors);
    ok &= controls->setObject(ctrl);

    s1->release();
    s2->release();
    selectors->release();
    ctrl->release();
    if (!ok) {
        controls->release();
        return nullptr;
    }
    return controls;
}

} // namespace

// Exact linear-in-dB 10^((-36 + 0.36 * v) / 20) * 32768 for v = 0..100 (0 = mute, 100 = unity 32768).
static constexpr uint16_t kLinearDbQ15[101] = {
       0,   541,   564,   588,   613,   639,   666,   694,   724,   754,
     786,   819,   854,   890,   928,   967,  1008,  1051,  1095,  1141,
    1190,  1240,  1293,  1347,  1404,  1464,  1526,  1590,  1657,  1728,
    1801,  1877,  1956,  2039,  2125,  2215,  2309,  2407,  2509,  2615,
    2726,  2841,  2961,  3086,  3217,  3353,  3495,  3643,  3797,  3958,
    4125,  4300,  4482,  4671,  4869,  5075,  5290,  5514,  5747,  5990,
    6244,  6508,  6783,  7070,  7370,  7682,  8007,  8345,  8699,  9067,
    9450,  9850, 10267, 10702, 11154, 11627, 12119, 12631, 13166, 13723,
   14304, 14909, 15540, 16198, 16883, 17597, 18342, 19118, 19927, 20771,
   21650, 22566, 23521, 24516, 25553, 26635, 27762, 28937, 30161, 31438,
   32768
};

extern "C" uint32_t xigua_ioa2_volume_q15(uint32_t vol_0_100) {
    if (vol_0_100 >= 100u) return 32768u;
    return kLinearDbQ15[vol_0_100];
}

static void armTickCall();

class XiguaIOA2Device : public IOAudio2Device {
    OSDeclareDefaultStructors(XiguaIOA2Device)

    EndpointKind kind = EndpointKind::Speaker;
    IOBufferMemoryDescriptor *ringMem = nullptr;
    IOSimpleLock *clockLock = nullptr;
    uint32_t channels = 2;
    uint32_t volumeValue = 100;
    uint32_t selectorValue = kSelectorIMic;
    volatile uint32_t running = 0;
    uint64_t anchorHost = 0;
    uint64_t wrapCount = 0;
    uint64_t seed = 0;
    uint64_t lastStatusHost = 0;
    uint64_t prevDmaFrames = 0;
    uint64_t prevDmaHost = 0;
    uint64_t lastDmaHost = 0;
    bool dmaActive = false;
    uint64_t actuatorReadPos = 0;
    uint32_t actuatorBucketFrames = 0;
    uint32_t actuatorBucketPeak = 0;
    bool actuatorTrailing = false;

    void writeEngineStatusLocked(uint64_t sampleTime, uint64_t hostTime, uint64_t newSeed, bool clearClientPos) {
        IOAudio2EngineStatus *st = xigua_ioa2_super_getIOEngineStatus(this);
        if (!st) return;
        st->mSampleTime = sampleTime;
        st->mHostTime = hostTime;
        st->mSeed = newSeed;
        if (clearClientPos) {
            st->mClientInputPos = 0;
            st->mClientOutputPos = 0;
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
    }

    void writeEngineStatus(uint64_t sampleTime, uint64_t hostTime, uint64_t newSeed, bool clearClientPos) {
        if (clockLock) {
            const IOInterruptState state = IOSimpleLockLockDisableInterrupt(clockLock);
            writeEngineStatusLocked(sampleTime, hostTime, newSeed, clearClientPos);
            IOSimpleLockUnlockEnableInterrupt(clockLock, state);
            return;
        }
        const boolean_t prev = ml_set_interrupts_enabled(FALSE);
        writeEngineStatusLocked(sampleTime, hostTime, newSeed, clearClientPos);
        ml_set_interrupts_enabled(prev);
    }

    void publishProperties() {
        const char *uid = kind == EndpointKind::Speaker ? "Speaker" :
                          kind == EndpointKind::Receiver ? "Receiver" :
                          kind == EndpointKind::HPMic ? "HPMic" : "Actuator";
        const char *name = kind == EndpointKind::Speaker ? "Speaker" :
                           kind == EndpointKind::Receiver ? "Receiver" :
                           kind == EndpointKind::HPMic ? "Microphone" : "Actuator";
        const bool isInput = (kind == EndpointKind::HPMic);
        const bool isActuator = (kind == EndpointKind::Actuator);
        const uint32_t terminal = kind == EndpointKind::Speaker ? kTerminalSpeaker :
                                  kind == EndpointKind::Receiver ? kTerminalReceiver :
                                  kind == EndpointKind::HPMic ? kTerminalMicrophone : kTerminalSpeaker;
        const uint32_t portType = kind == EndpointKind::Speaker ? kPortSpeaker :
                                  kind == EndpointKind::Receiver ? kPortReceiver :
                                  kind == EndpointKind::HPMic ? kPortMicBottom : kPortActuator;

        setProperty("device UID", uid);
        setProperty("device name", name);
        setProperty("device manufacturer", "Apple");
        setProperty("model UID", uid);
        setProperty("transport type", kTransportBuiltIn, 32);
        setProperty("clock domain", kClockDomain, 32);
        setProperty("sample rate", uint64_t(XIGUA_IOA2_RATE) << 32, 64);
        setProperty("io buffer frame size", uint32_t(XIGUA_IOA2_RING_FRAMES), 32);
        setProperty("allows auto route", kOSBooleanTrue);
        if (isInput) {
            setProperty("input latency", uint32_t(XIGUA_IOA2_IN_LATENCY_FRAMES), 32);
            setProperty("input safety offset", uint32_t(XIGUA_IOA2_IN_SAFETY_FRAMES), 32);
        } else if (isActuator) {
            setProperty("output latency", uint32_t(XIGUA_IOA2_ACTUATOR_LATENCY_FRAMES), 32);
            setProperty("output safety offset", uint32_t(XIGUA_IOA2_ACTUATOR_SAFETY_FRAMES), 32);
        } else {
            setProperty("output latency", uint32_t(XIGUA_IOA2_OUT_LATENCY_FRAMES), 32);
            setProperty("output safety offset", uint32_t(XIGUA_IOA2_OUT_SAFETY_FRAMES), 32);
        }

        // Expose custom property 'ptyp' ('pspk' / 'prec' / 'pmbi' / 'pact') for VirtualAudio port classification.
        if (OSData *ptypData = OSData::withBytes(&portType, sizeof(portType))) {
            setProperty("ptyp", ptypData);
            ptypData->release();
        }
        if (OSArray *customList = OSArray::withCapacity(1)) {
            if (OSDictionary *entry = OSDictionary::withCapacity(7)) {
                bool ok = setU32(entry, "property selector", kPropPortType);
                ok &= setStr(entry, "registry key", "ptyp");
                ok &= setU32(entry, "property scope", kScopeGlobal);
                ok &= entry->setObject("property is invariant", kOSBooleanTrue);
                ok &= entry->setObject("property is settable", kOSBooleanFalse);
                ok &= setU32(entry, "property data type", kCustomDataRaw);
                ok &= setU32(entry, "property qualifier data type", 0u);
                if (ok) customList->setObject(entry);
                entry->release();
            }
            setProperty("custom property info", customList);
            customList->release();
        }

        if (OSArray *streams = makeStreamsArray(channels, terminal)) {
            setProperty(isInput ? "input streams" : "output streams", streams);
            streams->release();
        }
        if (!isActuator) {
            if (OSArray *controls = isInput ? makeMicControlsArray(selectorValue)
                                            : makeVolumeControlsArray(volumeValue)) {
                setProperty("controls", controls);
                controls->release();
            }
        }
    }

    IOReturn handleStartIO() {
        const uint64_t now = mach_absolute_time();
        if (ringMem) {
            void *bytes = ringMem->getBytesNoCopy();
            if (bytes) memset(bytes, 0, ringMem->getLength());
        }
        if (clockLock) {
            const IOInterruptState state = IOSimpleLockLockDisableInterrupt(clockLock);
            anchorHost = now;
            wrapCount = 0;
            lastStatusHost = now;
            prevDmaFrames = 0;
            prevDmaHost = now;
            lastDmaHost = 0;
            dmaActive = false;
            actuatorReadPos = 0;
            actuatorBucketFrames = 0;
            actuatorBucketPeak = 0;
            actuatorTrailing = false;
            ++seed;
            writeEngineStatusLocked(0, now, seed, true);
            __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
            IOSimpleLockUnlockEnableInterrupt(clockLock, state);
        } else {
            anchorHost = now;
            wrapCount = 0;
            lastStatusHost = now;
            prevDmaFrames = 0;
            prevDmaHost = now;
            lastDmaHost = 0;
            dmaActive = false;
            actuatorReadPos = 0;
            actuatorBucketFrames = 0;
            actuatorBucketPeak = 0;
            actuatorTrailing = false;
            ++seed;
            writeEngineStatus(0, now, seed, true);
            __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
        }

        if (kind == EndpointKind::Speaker) {
            __atomic_store_n(&g_xigua_ioa2_state.speaker_anchor_host, now, __ATOMIC_RELEASE);
            __atomic_store_n(&g_xigua_ioa2_state.wanted_route, XIGUA_IOA2_ROUTE_SPEAKER, __ATOMIC_RELEASE);
            __atomic_store_n(&g_xigua_ioa2_state.speaker_running, 1u, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_xigua_ioa2_state.output_epoch, 1u, __ATOMIC_ACQ_REL);
            __atomic_add_fetch(&g_xigua_ioa2_state.speaker_starts, 1u, __ATOMIC_RELAXED);
            printf("XIGUA27 ioa2: startIO Speaker starts=%u\n",
                   __atomic_load_n(&g_xigua_ioa2_state.speaker_starts, __ATOMIC_RELAXED));
        } else if (kind == EndpointKind::Receiver) {
            __atomic_store_n(&g_xigua_ioa2_state.receiver_anchor_host, now, __ATOMIC_RELEASE);
            __atomic_store_n(&g_xigua_ioa2_state.wanted_route, XIGUA_IOA2_ROUTE_RECEIVER, __ATOMIC_RELEASE);
            __atomic_store_n(&g_xigua_ioa2_state.receiver_running, 1u, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_xigua_ioa2_state.output_epoch, 1u, __ATOMIC_ACQ_REL);
            __atomic_add_fetch(&g_xigua_ioa2_state.receiver_starts, 1u, __ATOMIC_RELAXED);
            printf("XIGUA27 ioa2: startIO Receiver starts=%u\n",
                   __atomic_load_n(&g_xigua_ioa2_state.receiver_starts, __ATOMIC_RELAXED));
        } else if (kind == EndpointKind::HPMic) {
            __atomic_store_n(&g_xigua_ioa2_state.mic_anchor_host, now, __ATOMIC_RELEASE);
            __atomic_store_n(&g_xigua_ioa2_state.mic_running, 1u, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_xigua_ioa2_state.input_epoch, 1u, __ATOMIC_ACQ_REL);
            __atomic_add_fetch(&g_xigua_ioa2_state.mic_starts, 1u, __ATOMIC_RELAXED);
            printf("XIGUA27 ioa2: startIO HPMic starts=%u\n",
                   __atomic_load_n(&g_xigua_ioa2_state.mic_starts, __ATOMIC_RELAXED));
        } else {
            __atomic_store_n(&g_xigua_ioa2_state.actuator_anchor_host, now, __ATOMIC_RELEASE);
            __atomic_store_n(&g_xigua_ioa2_state.actuator_running, 1u, __ATOMIC_RELEASE);
            const uint32_t starts = __atomic_add_fetch(&g_xigua_ioa2_state.actuator_starts, 1u, __ATOMIC_RELAXED);
            xigua27_haptics_reset_cancel();
            if (starts <= 5u || (starts % 20u) == 0u) {
                printf("XIGUA27 ioa2: startIO Actuator starts=%u\n", starts);
            }
        }
        __atomic_add_fetch(&native_audio_service[1], 1, __ATOMIC_RELAXED);
        armTickCall();
        return kIOReturnSuccess;
    }

    IOReturn handleStopIO() {
        __atomic_store_n(&running, 0u, __ATOMIC_RELEASE);
        if (kind == EndpointKind::Speaker) {
            __atomic_store_n(&g_xigua_ioa2_state.speaker_running, 0u, __ATOMIC_RELEASE);
            if (__atomic_load_n(&g_xigua_ioa2_state.receiver_running, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&g_xigua_ioa2_state.wanted_route, XIGUA_IOA2_ROUTE_RECEIVER, __ATOMIC_RELEASE);
                __atomic_add_fetch(&g_xigua_ioa2_state.output_epoch, 1u, __ATOMIC_ACQ_REL);
            }
            printf("XIGUA27 ioa2: stopIO Speaker\n");
        } else if (kind == EndpointKind::Receiver) {
            __atomic_store_n(&g_xigua_ioa2_state.receiver_running, 0u, __ATOMIC_RELEASE);
            if (__atomic_load_n(&g_xigua_ioa2_state.speaker_running, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&g_xigua_ioa2_state.wanted_route, XIGUA_IOA2_ROUTE_SPEAKER, __ATOMIC_RELEASE);
                __atomic_add_fetch(&g_xigua_ioa2_state.output_epoch, 1u, __ATOMIC_ACQ_REL);
            }
            printf("XIGUA27 ioa2: stopIO Receiver\n");
        } else if (kind == EndpointKind::HPMic) {
            __atomic_store_n(&g_xigua_ioa2_state.mic_running, 0u, __ATOMIC_RELEASE);
            printf("XIGUA27 ioa2: stopIO HPMic\n");
        } else {
            __atomic_store_n(&g_xigua_ioa2_state.actuator_running, 0u, __ATOMIC_RELEASE);
            xigua27_haptics_cancel();
            const uint32_t starts = __atomic_load_n(&g_xigua_ioa2_state.actuator_starts, __ATOMIC_RELAXED);
            if (starts <= 5u || (starts % 20u) == 0u) {
                printf("XIGUA27 ioa2: stopIO Actuator env=%u peak=%u\n",
                       __atomic_load_n(&g_xigua_ioa2_state.actuator_envelopes, __ATOMIC_RELAXED),
                       __atomic_load_n(&g_xigua_ioa2_state.actuator_peak, __ATOMIC_RELAXED));
            }
        }
        return kIOReturnSuccess;
    }

public:
    void configureEndpoint(EndpointKind k, IOBufferMemoryDescriptor *mem, uint32_t ch) {
        kind = k;
        ringMem = mem;
        if (ringMem) ringMem->retain();
        channels = ch;
    }

    void free() override {
        if (clockLock) {
            IOSimpleLockFree(clockLock);
            clockLock = nullptr;
        }
        OSSafeReleaseNULL(ringMem);
        xigua_ioa2_super_free(this);
    }

    bool start(IOService *provider) override {
        if (!clockLock) {
            clockLock = IOSimpleLockAlloc();
            if (!clockLock) return false;
        }
        // Set all HALS_IOA2UCDevice properties BEFORE IOAudio2Device::start(),
        // because IOAudio2Device::start() allocates IOAudio2EngineStatus and calls registerService(0).
        publishProperties();
        if (!xigua_ioa2_super_start(this, provider)) {
            return false;
        }
        writeEngineStatus(0, mach_absolute_time(), 1, true);
        return true;
    }

    IOReturn startIOEngine() override {
        handleStartIO();
        return xigua_ioa2_super_startIOEngine(this);
    }

    IOReturn stopIOEngine() override {
        handleStopIO();
        return xigua_ioa2_super_stopIOEngine(this);
    }

    IOReturn startIOEngineWithFlags(uint32_t flags, uint64_t *outStatus) override {
        handleStartIO();
        return xigua_ioa2_super_startIOEngineWithFlags(this, flags, outStatus);
    }

    IOReturn stopIOEngineWithFlags(uint32_t flags, uint64_t *outStatus) override {
        handleStopIO();
        return xigua_ioa2_super_stopIOEngineWithFlags(this, flags, outStatus);
    }

    IOReturn getIOBufferForStream(uint32_t streamID, IOOptionBits *options,
                                  IOMemoryDescriptor **memory) override {
        if (streamID != kStreamID || !ringMem || !memory) {
            return kIOReturnBadArgument;
        }
        if (options) *options = 0;
        ringMem->retain();
        *memory = ringMem;
        __atomic_add_fetch(&native_audio_service[5], 1, __ATOMIC_RELAXED);
        return kIOReturnSuccess;
    }

    IOReturn setControlValue(uint32_t controlID, uint32_t newValue, uint32_t *outValue) override {
        __atomic_add_fetch(&g_xigua_ioa2_state.control_sets, 1u, __ATOMIC_RELAXED);
        __atomic_add_fetch(&native_audio_service[3], 1, __ATOMIC_RELAXED);
        if (kind == EndpointKind::Actuator) {
            return kIOReturnBadArgument;
        }
        if (kind == EndpointKind::HPMic) {
            if (controlID != kDataSourceControlID) return kIOReturnBadArgument;
            selectorValue = (newValue == kSelectorIMic || newValue == kSelectorSMic) ? newValue : kSelectorIMic;
            if (outValue) *outValue = selectorValue;
            if (OSArray *controls = makeMicControlsArray(selectorValue)) {
                setProperty("controls", controls);
                controls->release();
            }
            return kIOReturnSuccess;
        }
        if (controlID != kVolumeControlID) return kIOReturnBadArgument;
        volumeValue = newValue > 100u ? 100u : newValue;
        if (kind == EndpointKind::Speaker) {
            __atomic_store_n(&g_xigua_ioa2_state.speaker_volume, volumeValue, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&g_xigua_ioa2_state.receiver_volume, volumeValue, __ATOMIC_RELEASE);
        }
        if (outValue) *outValue = volumeValue;
        if (OSArray *controls = makeVolumeControlsArray(volumeValue)) {
            setProperty("controls", controls);
            controls->release();
        }
        return kIOReturnSuccess;
    }

    IOReturn setStreamActive(uint32_t streamID, uint32_t active) override {
        (void)active;
        return streamID == kStreamID ? kIOReturnSuccess : kIOReturnBadArgument;
    }

    IOReturn setClientDescription(uint64_t desc1, int64_t desc2) override {
        (void)desc1;
        (void)desc2;
        return kIOReturnSuccess;
    }

    IOReturn performConfigChange(IOAudio2Notification *notification) override {
        (void)notification;
        return kIOReturnSuccess;
    }

    // CoreAudio.framework (24A446) hardcodes Apple Silicon's 24.0 MHz (500 ticks/frame @ 48 kHz)
    // in HALS_IOClock::Reset (0x229d1c3d8), while SM8550 CNTVCT_EL0 ticks at 19.2 MHz (400 ticks/frame).
    // Slewing the first 3 zero-timestamp wraps smoothly (470 -> 440 -> 415 -> 400 ticks/frame)
    // prevents HALS_IOClock's 12-sample moving average from jumping >1 IO cycle on Wrap 2,
    // while absorbing the 1280-frame (26.7ms) cumulative startup offset cleanly inside the 4096-frame (16KB) ring.
    // From Wrap 4 onward, wraps advance by exact XIGUA_IOA2_RING_FRAMES (4096) hardware DMA frames!
    static uint64_t slewTargetHwFrames(uint64_t wrap) {
        static constexpr uint64_t kCumExtra[3] = { 716u, 1126u, 1280u }; // +716 (470tpf), +410 (440tpf), +154 (415tpf)
        if (wrap == 0) return 0;
        const uint64_t extra = (wrap <= 3u) ? kCumExtra[wrap - 1u] : kCumExtra[2];
        return wrap * XIGUA_IOA2_RING_FRAMES + extra;
    }

    // Piecewise-linear inverse of slewTargetHwFrames for real-time Actuator ring consumption.
    static uint64_t slewHwToSampleFrames(uint64_t hwFrames) {
        constexpr uint64_t w1 = XIGUA_IOA2_RING_FRAMES + 716u;          // 4812
        constexpr uint64_t w2 = 2u * XIGUA_IOA2_RING_FRAMES + 1126u;    // 9318
        constexpr uint64_t w3 = 3u * XIGUA_IOA2_RING_FRAMES + 1280u;    // 13568
        if (hwFrames < w1) {
            return (hwFrames * XIGUA_IOA2_RING_FRAMES) / w1;
        }
        if (hwFrames < w2) {
            return XIGUA_IOA2_RING_FRAMES + ((hwFrames - w1) * XIGUA_IOA2_RING_FRAMES) / (w2 - w1);
        }
        if (hwFrames < w3) {
            return 2u * XIGUA_IOA2_RING_FRAMES + ((hwFrames - w2) * XIGUA_IOA2_RING_FRAMES) / (w3 - w2);
        }
        return hwFrames - 1280u;
    }

    void consumeActuatorRing() {
        if (kind != EndpointKind::Actuator || !ringMem || !__atomic_load_n(&running, __ATOMIC_ACQUIRE)) {
            return;
        }
        const uint64_t now = mach_absolute_time();
        const uint64_t anchor = __atomic_load_n(&g_xigua_ioa2_state.actuator_anchor_host, __ATOMIC_ACQUIRE);
        if (now <= anchor) return;
        const uint64_t elapsedHw = ticksToFrames(now - anchor);
        uint64_t targetPos = slewHwToSampleFrames(elapsedHw);
        const uint64_t cpos = clientOutputPos();
        if (cpos > targetPos && (cpos - targetPos) <= XIGUA_IOA2_ACTUATOR_SAFETY_FRAMES) {
            targetPos = cpos;
        }
        if (targetPos <= actuatorReadPos) return;
        if (targetPos - actuatorReadPos > XIGUA_IOA2_RING_FRAMES) {
            actuatorReadPos = targetPos - XIGUA_IOA2_RING_FRAMES;
            actuatorBucketFrames = 0;
            actuatorBucketPeak = 0;
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        auto *ring = static_cast<int16_t *>(ringMem->getBytesNoCopy());
        if (!ring) return;

        uint8_t emit[16];
        unsigned emitCount = 0;
        uint32_t maxPeakSeen = __atomic_load_n(&g_xigua_ioa2_state.actuator_peak, __ATOMIC_RELAXED);

        while (actuatorReadPos < targetPos) {
            const uint32_t slot = static_cast<uint32_t>(actuatorReadPos & (XIGUA_IOA2_RING_FRAMES - 1u));
            const int16_t sample = ring[slot];
            ring[slot] = 0;
            ++actuatorReadPos;

            const uint32_t mag = sample < 0 ? static_cast<uint32_t>(-static_cast<int32_t>(sample))
                                            : static_cast<uint32_t>(sample);
            if (mag > actuatorBucketPeak) actuatorBucketPeak = mag;
            if (++actuatorBucketFrames >= XIGUA_IOA2_ACTUATOR_BUCKET_FRAMES) {
                if (actuatorBucketPeak > maxPeakSeen) {
                    maxPeakSeen = actuatorBucketPeak;
                    __atomic_store_n(&g_xigua_ioa2_state.actuator_peak, maxPeakSeen, __ATOMIC_RELAXED);
                }
                uint8_t amp = 0;
                if (actuatorBucketPeak >= 128u) {
                    amp = actuatorBucketPeak >= 32767u
                              ? 127u
                              : static_cast<uint8_t>((actuatorBucketPeak * 127u + 16384u) / 32767u);
                    if (amp == 0) amp = 1u;
                }
                if (amp > 0) {
                    if (emitCount < sizeof(emit)) emit[emitCount++] = amp;
                    actuatorTrailing = true;
                    __atomic_add_fetch(&g_xigua_ioa2_state.actuator_envelopes, 1u, __ATOMIC_RELAXED);
                } else if (actuatorTrailing) {
                    if (emitCount < sizeof(emit)) emit[emitCount++] = 0;
                    actuatorTrailing = false;
                }
                actuatorBucketFrames = 0;
                actuatorBucketPeak = 0;
            }
        }
        for (unsigned i = 0; i < emitCount; ++i) {
            xigua27_haptics_enqueue_sample(emit[i]);
        }
    }

    uint64_t clientOutputPos() const {
        IOAudio2EngineStatus *st = xigua_ioa2_super_getIOEngineStatus(this);
        return st ? __atomic_load_n(&st->mClientOutputPos, __ATOMIC_ACQUIRE) : 0;
    }

    void onHardwareDma(uint64_t dmaFrames, uint64_t nowHost) {
        if (!clockLock || !nowHost) return;
        const IOInterruptState state = IOSimpleLockLockDisableInterrupt(clockLock);
        if (!__atomic_load_n(&running, __ATOMIC_ACQUIRE) || nowHost < anchorHost) {
            IOSimpleLockUnlockEnableInterrupt(clockLock, state);
            return;
        }
        if (!dmaActive || dmaFrames < prevDmaFrames || nowHost < prevDmaHost) {
            prevDmaFrames = dmaFrames;
            prevDmaHost = nowHost;
            lastDmaHost = nowHost;
            dmaActive = true;
            IOSimpleLockUnlockEnableInterrupt(clockLock, state);
            return;
        }
        const uint64_t nextWrap = wrapCount + 1u;
        if (dmaFrames >= slewTargetHwFrames(nextWrap) && dmaFrames > prevDmaFrames) {
            uint64_t wraps = nextWrap;
            while (dmaFrames >= slewTargetHwFrames(wraps + 1u)) {
                ++wraps;
            }
            const uint64_t targetHw = slewTargetHwFrames(wraps);
            const uint64_t targetSample = wraps * XIGUA_IOA2_RING_FRAMES;
            uint64_t wrapHost = nowHost;
            if (targetHw > prevDmaFrames && targetHw <= dmaFrames && nowHost >= prevDmaHost) {
                const uint64_t df = dmaFrames - prevDmaFrames;
                const uint64_t dt = nowHost - prevDmaHost;
                const uint64_t step = targetHw - prevDmaFrames;
                const uint64_t q = dt / df;
                const uint64_t r = dt % df;
                wrapHost = prevDmaHost + q * step + (r * step) / df;
            }
            if (wrapHost > nowHost) wrapHost = nowHost;
            if (wrapHost <= lastStatusHost) {
                wrapHost = lastStatusHost + 1;
            }
            wrapCount = wraps;
            lastStatusHost = wrapHost;
            writeEngineStatusLocked(targetSample, wrapHost, seed, false);
        }
        prevDmaFrames = dmaFrames;
        prevDmaHost = nowHost;
        lastDmaHost = nowHost;
        IOSimpleLockUnlockEnableInterrupt(clockLock, state);
    }

    void tickZeroTimeStamp() {
        if (!clockLock) return;
        const IOInterruptState state = IOSimpleLockLockDisableInterrupt(clockLock);
        if (!__atomic_load_n(&running, __ATOMIC_ACQUIRE)) {
            IOSimpleLockUnlockEnableInterrupt(clockLock, state);
            return;
        }
        const uint64_t now = mach_absolute_time();
        const uint64_t dmaIdleTicks = framesToTicks(XIGUA_IOA2_RATE / 4u); // 250 ms
        if (dmaActive && now >= lastDmaHost && (now - lastDmaHost) < dmaIdleTicks) {
            IOSimpleLockUnlockEnableInterrupt(clockLock, state);
            return;
        }
        if (now > anchorHost) {
            const uint64_t elapsedFrames = ticksToFrames(now - anchorHost);
            uint64_t wraps = wrapCount;
            while (elapsedFrames >= slewTargetHwFrames(wraps + 1u)) {
                ++wraps;
            }
            if (wraps > wrapCount) {
                wrapCount = wraps;
                const uint64_t sampleTime = wraps * XIGUA_IOA2_RING_FRAMES;
                const uint64_t hwFrames = slewTargetHwFrames(wraps);
                uint64_t hostTime = anchorHost + framesToTicks(hwFrames);
                if (hostTime > now) hostTime = now;
                if (hostTime <= lastStatusHost) hostTime = lastStatusHost + 1;
                lastStatusHost = hostTime;
                writeEngineStatusLocked(sampleTime, hostTime, seed, false);
            }
        }
        IOSimpleLockUnlockEnableInterrupt(clockLock, state);
    }
};

// Late MetaClass registration against stock prelinked com.apple.iokit.IOAudio2Family
// (exact proven pattern from NativeAES.cpp).
extern "C" void xigua27_ioa2_meta_init(void) __asm__("__GLOBAL__sub_I_XiguaIOA2Audio.cpp");

static const OSMetaClass *originalIOAudio2DeviceClass = nullptr;

XiguaIOA2Device::MetaClass XiguaIOA2Device::gMetaClass;
const OSMetaClass *const XiguaIOA2Device::metaClass = &XiguaIOA2Device::gMetaClass;
XiguaIOA2Device::XiguaIOA2Device(const OSMetaClass *meta) : IOAudio2Device(meta) {}
XiguaIOA2Device::~XiguaIOA2Device() {}
const OSMetaClass *XiguaIOA2Device::getMetaClass() const { return &gMetaClass; }
XiguaIOA2Device::MetaClass::MetaClass()
    : OSMetaClass("XiguaIOA2Device", originalIOAudio2DeviceClass, sizeof(XiguaIOA2Device)) {}
OSDefineDefaultStructors(XiguaIOA2Device, IOAudio2Device)

namespace {

bool gMetaRegistered = false;
XiguaIOA2Device *gEndpoints[4] = {};
IOBufferMemoryDescriptor *gRingMems[4] = {};
thread_call_t gTickCall = nullptr;
volatile uint32_t gTickArmed = 0;

void ioa2TickCallback(thread_call_param_t, thread_call_param_t) {
    if (!__atomic_load_n(&g_xigua_ioa2_state.published, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&gTickArmed, 0u, __ATOMIC_RELEASE);
        return;
    }
    xigua_ioa2_audio_tick();
    const bool actRunning =
        __atomic_load_n(&g_xigua_ioa2_state.actuator_running, __ATOMIC_ACQUIRE) != 0;
    const bool anyRunning =
        actRunning ||
        __atomic_load_n(&g_xigua_ioa2_state.speaker_running, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_xigua_ioa2_state.receiver_running, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_xigua_ioa2_state.mic_running, __ATOMIC_ACQUIRE);
    if (anyRunning && gTickCall) {
        uint64_t next = 0;
        clock_interval_to_deadline(actRunning ? 2u : 5u, NSEC_PER_MSEC, &next);
        thread_call_enter_delayed(gTickCall, next);
    } else {
        __atomic_store_n(&gTickArmed, 0u, __ATOMIC_RELEASE);
    }
}

} // namespace

static void armTickCall() {
    if (!gTickCall) return;
    const bool actRunning =
        __atomic_load_n(&g_xigua_ioa2_state.actuator_running, __ATOMIC_ACQUIRE) != 0;
    if (!__atomic_exchange_n(&gTickArmed, 1u, __ATOMIC_ACQ_REL) || actRunning) {
        uint64_t next = 0;
        clock_interval_to_deadline(actRunning ? 2u : 5u, NSEC_PER_MSEC, &next);
        thread_call_enter_delayed(gTickCall, next);
    }
}

namespace {

bool registerMetaClassOnce() {
    if (gMetaRegistered) return true;
    const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IOAudio2Family");
    if (loaded != kOSReturnSuccess) {
        printf("XIGUA27 ioa2: failed loading com.apple.iokit.IOAudio2Family rc=%d\n", loaded);
        return false;
    }
    const OSSymbol *name = OSSymbol::withCString("IOAudio2Device");
    originalIOAudio2DeviceClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!originalIOAudio2DeviceClass ||
        originalIOAudio2DeviceClass->getClassSize() != sizeof(IOAudio2Device)) {
        printf("XIGUA27 ioa2: IOAudio2Device metaclass mismatch ptr=%p size=%u expected=%zu\n",
               originalIOAudio2DeviceClass,
               originalIOAudio2DeviceClass ? originalIOAudio2DeviceClass->getClassSize() : 0u,
               sizeof(IOAudio2Device));
        return false;
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        printf("XIGUA27 ioa2: preModLoad failed\n");
        return false;
    }
    xigua27_ioa2_meta_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) {
        printf("XIGUA27 ioa2: postModLoad failed\n");
        return false;
    }
    gMetaRegistered = true;
    return true;
}

XiguaIOA2Device *createEndpoint(IOService *provider, EndpointKind kind,
                                IOBufferMemoryDescriptor *mem, uint32_t channels) {
    XiguaIOA2Device *dev = OSDynamicCast(XiguaIOA2Device, OSMetaClass::allocClassWithName("XiguaIOA2Device"));
    if (!dev) return nullptr;
    if (!dev->init()) {
        dev->release();
        return nullptr;
    }
    dev->configureEndpoint(kind, mem, channels);
    if (!dev->attach(provider)) {
        dev->release();
        return nullptr;
    }
    if (!dev->start(provider)) {
        dev->detach(provider);
        dev->release();
        return nullptr;
    }
    return dev;
}

} // namespace

extern "C" int xigua_ioa2_audio_publish(uint32_t initial_route) {
    if (__atomic_load_n(&g_xigua_ioa2_state.published, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    if (!initTimebase()) return EIO;
    if (!registerMetaClassOnce()) return ENODEV;

    IOService *provider = IOService::getPlatform();
    if (!provider) return ENODEV;

    const IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                              static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
    const size_t spkBytes = size_t(XIGUA_IOA2_RING_FRAMES) * 2 * sizeof(int16_t);
    const size_t rcvBytes = size_t(XIGUA_IOA2_RING_FRAMES) * 1 * sizeof(int16_t);
    const size_t micBytes = size_t(XIGUA_IOA2_RING_FRAMES) * 1 * sizeof(int16_t);
    const size_t spkAlloc = spkBytes < PAGE_SIZE ? PAGE_SIZE : spkBytes;
    const size_t rcvAlloc = rcvBytes < PAGE_SIZE ? PAGE_SIZE : rcvBytes;
    const size_t micAlloc = micBytes < PAGE_SIZE ? PAGE_SIZE : micBytes;

    gRingMems[0] = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, opts, spkAlloc, PAGE_SIZE);
    gRingMems[1] = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, opts, rcvAlloc, PAGE_SIZE);
    gRingMems[2] = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, opts, micAlloc, PAGE_SIZE);
    if (!gRingMems[0] || !gRingMems[1] || !gRingMems[2]) {
        for (auto &m : gRingMems) OSSafeReleaseNULL(m);
        return ENOMEM;
    }

    auto *spkBuf = static_cast<int16_t *>(gRingMems[0]->getBytesNoCopy());
    auto *rcvBuf = static_cast<int16_t *>(gRingMems[1]->getBytesNoCopy());
    auto *micBuf = static_cast<int16_t *>(gRingMems[2]->getBytesNoCopy());
    if (!spkBuf || !rcvBuf || !micBuf) {
        for (auto &m : gRingMems) OSSafeReleaseNULL(m);
        return ENOMEM;
    }
    memset(spkBuf, 0, spkAlloc);
    memset(rcvBuf, 0, rcvAlloc);
    memset(micBuf, 0, micAlloc);

    g_xigua_ioa2_state.speaker_ring = spkBuf;
    g_xigua_ioa2_state.receiver_ring = rcvBuf;
    g_xigua_ioa2_state.mic_ring = micBuf;
    g_xigua_ioa2_state.wanted_route = initial_route;
    g_xigua_ioa2_state.active_route = initial_route;
    g_xigua_ioa2_state.speaker_volume = 100u;
    g_xigua_ioa2_state.receiver_volume = 100u;

    gEndpoints[0] = createEndpoint(provider, EndpointKind::Speaker, gRingMems[0], 2);
    gEndpoints[1] = createEndpoint(provider, EndpointKind::Receiver, gRingMems[1], 1);
    gEndpoints[2] = createEndpoint(provider, EndpointKind::HPMic, gRingMems[2], 1);
    if (!gEndpoints[0] || !gEndpoints[1] || !gEndpoints[2]) {
        printf("XIGUA27 ioa2: endpoint creation failed spk=%p rcv=%p mic=%p\n",
               gEndpoints[0], gEndpoints[1], gEndpoints[2]);
        for (auto &ep : gEndpoints) {
            if (ep) {
                ep->terminate();
                OSSafeReleaseNULL(ep);
            }
        }
        return EIO;
    }

    unsigned hapEnabled = 0;
    bool actuatorPublished = false;
    if (PE_parse_boot_argn("x27-hap", &hapEnabled, sizeof(hapEnabled)) && hapEnabled == 1u) {
        const int hapErr = xigua27_haptics_start_service();
        if (hapErr == 0) {
            const size_t actBytes = size_t(XIGUA_IOA2_RING_FRAMES) * sizeof(int16_t);
            const size_t actAlloc = actBytes < PAGE_SIZE ? PAGE_SIZE : actBytes;
            gRingMems[3] = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, opts, actAlloc, PAGE_SIZE);
            if (gRingMems[3] && gRingMems[3]->getBytesNoCopy()) {
                auto *actBuf = static_cast<int16_t *>(gRingMems[3]->getBytesNoCopy());
                memset(actBuf, 0, actAlloc);
                g_xigua_ioa2_state.actuator_ring = actBuf;
                gEndpoints[3] = createEndpoint(provider, EndpointKind::Actuator, gRingMems[3], 1);
                actuatorPublished = (gEndpoints[3] != nullptr);
            }
            if (!actuatorPublished) {
                printf("XIGUA27 ioa2: Actuator endpoint creation failed\n");
                OSSafeReleaseNULL(gRingMems[3]);
            }
        } else {
            printf("XIGUA27 ioa2: haptics start_service failed err=%d\n", hapErr);
        }
    }

    __atomic_store_n(&g_xigua_ioa2_state.published, 1u, __ATOMIC_RELEASE);
    if (!gTickCall) {
        gTickCall = thread_call_allocate(ioa2TickCallback, nullptr);
    }
    __atomic_store_n(&native_audio_service[0], 1, __ATOMIC_RELEASE);
    printf("XIGUA27 ioa2: published pure-kernel IOAudio2Device endpoints (Speaker, Receiver, HPMic%s) ring=%u\n",
           actuatorPublished ? ", Actuator" : "", unsigned(XIGUA_IOA2_RING_FRAMES));
    return 0;
}

extern "C" void xigua_ioa2_audio_withdraw(void) {
    __atomic_store_n(&g_xigua_ioa2_state.published, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_xigua_ioa2_state.speaker_running, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_xigua_ioa2_state.receiver_running, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_xigua_ioa2_state.mic_running, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_xigua_ioa2_state.actuator_running, 0u, __ATOMIC_RELEASE);
    xigua27_haptics_cancel();
    if (gTickCall) thread_call_cancel(gTickCall);
    __atomic_store_n(&gTickArmed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&native_audio_service[0], 0, __ATOMIC_RELEASE);
}

extern "C" void xigua_ioa2_audio_tick(void) {
    if (!__atomic_load_n(&g_xigua_ioa2_state.published, __ATOMIC_ACQUIRE)) return;
    for (unsigned i = 0; i < 4; ++i) {
        if (gEndpoints[i]) gEndpoints[i]->tickZeroTimeStamp();
    }
    if (gEndpoints[3]) gEndpoints[3]->consumeActuatorRing();
}

extern "C" void xigua_ioa2_on_output_dma(uint32_t route, uint64_t dma_frames, uint64_t now_host) {
    if (!__atomic_load_n(&g_xigua_ioa2_state.published, __ATOMIC_ACQUIRE)) return;
    const unsigned idx = (route == XIGUA_IOA2_ROUTE_RECEIVER) ? 1u : 0u;
    if (gEndpoints[idx]) gEndpoints[idx]->onHardwareDma(dma_frames, now_host);
}

extern "C" void xigua_ioa2_on_input_dma(uint64_t dma_frames, uint64_t now_host) {
    if (!__atomic_load_n(&g_xigua_ioa2_state.published, __ATOMIC_ACQUIRE)) return;
    if (gEndpoints[2]) gEndpoints[2]->onHardwareDma(dma_frames, now_host);
}

extern "C" uint64_t xigua_ioa2_client_output_pos(uint32_t route) {
    if (!__atomic_load_n(&g_xigua_ioa2_state.published, __ATOMIC_ACQUIRE)) return 0;
    const unsigned idx = (route == XIGUA_IOA2_ROUTE_RECEIVER) ? 1u : 0u;
    return gEndpoints[idx] ? gEndpoints[idx]->clientOutputPos() : 0;
}
