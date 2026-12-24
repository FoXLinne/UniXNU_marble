// SPDX-License-Identifier: MIT
// CoreBrightness registration and calibration follow UniXNU-sheng
// package/AppleARMBacklight.cpp. The marble OLED uses DCS through its display owner.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <sys/proc.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
bool native_marble_panel_control_available(void);
IOReturn native_marble_panel_set_brightness(uint32_t);
IOReturn native_legacy_panel_power(unsigned long);
void native_marble_display_backlight_state(bool);
bool native_marble_sample_als_patch(uint8_t rgbOut[3]) __attribute__((weak));
volatile uint32_t marble_backlight_stats[8];
volatile uint32_t marble_backlight_request[4];
void native_marble_backlight_start(void);
void native_backlight_static_init(void) __asm__("__GLOBAL__sub_I_MarbleBacklight.cpp");
}
namespace {
constexpr uint32_t kMin=4,kMax=4095,kInitial=0x133;
// Hardware calibration for m16t_36_0d_0b: 4..2047 covers 2..500 nits normal,
// 2048..4095 covers 500..1000 nits HBM (qcom,mdss-dsi-bl-max-level = 0xfff).
constexpr uint32_t kMinNits=2,kMidNits=140,kMaxNits=1000;
// 22H384 PLDisplayAgent's AppleARMBacklight interest callback.
constexpr uint32_t kBacklightOn=0xe0014100,kBacklightOff=0xe0014101;
const OSMetaClass *appleClass;
bool useAppleClass;
bool backlightOwnsPanel;
}
#if defined(MARBLE_IOS27)
class MarbleBacklight;
static MarbleBacklight *motionPanel;
static uint32_t motionWantsBlank;
extern "C" {
volatile uint32_t marble_motion_blank, marble_motion_panel[12];
void native_touch_publish(unsigned, const uint8_t *);
}
#endif
class MarbleBacklight : public IOService {
    OSDeclareDefaultStructors(MarbleBacklight)
    IOWorkLoop *loop=nullptr;
    IOTimerEventSource *timer=nullptr;
    uint64_t pendingBrightness=0;
    uint64_t autoFadeDeadline=0;
    uint32_t autoFadeMs=0;
    uint32_t level=kInitial,goal=kInitial,resumeLevel=kInitial;
    uint32_t rampStart=kInitial,rampStep=0,rampTotal=0;
    bool offRequested=false,asleep=false,systemOn=true;
    bool powerRegistered=false;
    unsigned wakeRetries=0;

    void retryWake() {
        if (systemOn && !offRequested && wakeRetries<2) {
            ++wakeRetries;
            timer->setTimeoutMS(16);
        }
    }

    // Only this work loop changes panel power, the fade state and the level
    // published to CoreBrightness. PM callbacks enter through the same gate.
    IOReturn setPanelPower(bool on) {
        if (on!=asleep) return kIOReturnSuccess;
        // Pre-boost CPU/L3/SSC before the ~120 ms OLED Sleep-Out wait so
        // SpringBoard and PosterBoard render the wake frame at full speed.
        if (on) native_marble_display_backlight_state(true);
        const IOReturn status=native_legacy_panel_power(on);
        marble_backlight_stats[6]=status;
        if (status!=kIOReturnSuccess) {
            if (on) native_marble_display_backlight_state(false);
            return status;
        }
        asleep=!on;
        if (!on) level=0;
        __atomic_store_n(&marble_backlight_stats[7],uint32_t(on),__ATOMIC_RELEASE);
        publishLevel(on?level:0);
        if (!on) native_marble_display_backlight_state(false);
        return status;
    }
    IOReturn writeLevel(uint32_t next) {
        if (level==next) return kIOReturnSuccess;
        const IOReturn status=native_marble_panel_set_brightness(next);
        marble_backlight_stats[3]=status;
        if (status==kIOReturnSuccess) {
            level=next;
            marble_backlight_stats[2]=next;
            ++marble_backlight_stats[4];
            publishLevel(next);
        }
        return status;
    }
    static uint32_t clamp(uint64_t value) {return value<kMin?kMin:value>kMax?kMax:uint32_t(value);}
    void publishLevel(uint32_t value) {
        auto *brightness=OSDictionary::withCapacity(3);
        auto *nits=OSDictionary::withCapacity(3);
        auto *parameters=OSDictionary::withCapacity(2);
        // Logical zero reserves CoreBrightness's display-blank request. Every
        // positive hardware write retains kMin, including the slider floor.
        const uint32_t levels[]={0,kMax,value};
        const uint32_t nominal=value ? kMinNits*1000+uint32_t(uint64_t(clamp(value)-kMin)*(kMaxNits-kMinNits)*1000/(kMax-kMin)) : 0;
        const uint32_t luminance[]={0,kMaxNits*1000,nominal};
        const char *keys[]={"min","max","value"};
        if (brightness && nits && parameters) {
            for (unsigned i=0;i<3;++i) {
                if (auto *number=OSNumber::withNumber(levels[i],32)) {brightness->setObject(keys[i],number);number->release();}
                if (auto *number=OSNumber::withNumber(luminance[i],32)) {nits->setObject(keys[i],number);number->release();}
            }
            parameters->setObject("brightness",brightness);parameters->setObject("BrightnessMilliNits",nits);
            setProperty("IODisplayParameters",parameters);
        }
        OSSafeReleaseNULL(brightness);OSSafeReleaseNULL(nits);OSSafeReleaseNULL(parameters);
    }
    void calibration() {
        const int32_t table[]={int32_t(kMinNits<<16),int32_t(kMidNits<<16),int32_t(kMaxNits<<16)};
        if (auto *data=OSData::withBytes(table,sizeof(table))) {setProperty("backlight-marketing-table",data);data->release();}
        if (auto *data=OSData::withBytes(&table[2],4)) {setProperty("LmaxProduct",data);data->release();}
        setProperty("LminProduct",kMinNits,32);setProperty("LmidProduct",kMidNits,32);
        // iOS 18 reads all nine entries as 16.16 CFNumbers during display
        // discovery. OLED DCS has no independently programmable current rail:
        // use the same nominal control units for its current/luminance model.
        // These values are not electrical measurements; hardware writes remain
        // bounded by the panel's DT brightness range.
        auto *values=OSDictionary::withCapacity(9);
        const char *keys[]={"lMinProduct","lMidProduct","lMaxProduct","lMinPanel","lMidPanel","lMaxPanel",
                            "current-for-max-backlight","current-for-mid-backlight","hardware-max-current-limit"};
        const uint32_t fixed[]={kMinNits<<16,kMidNits<<16,kMaxNits<<16,kMinNits<<16,kMidNits<<16,kMaxNits<<16,
                                kMaxNits<<16,kMidNits<<16,kMaxNits<<16};
        if (values) {
            for (unsigned i=0;i<9;++i) if (auto *n=OSNumber::withNumber(fixed[i],32)) {values->setObject(keys[i],n);n->release();}
            setProperty("backlight-calibration-parameters",values);values->release();
        }
    }
    static void update(OSObject *owner,IOTimerEventSource *) {
        auto *self=static_cast<MarbleBacklight *>(owner);
        const uint64_t request=__atomic_exchange_n(&self->pendingBrightness,0,__ATOMIC_ACQ_REL);
#if defined(MARBLE_IOS27)
        // Proximity is a temporary cover. Keep the OS power request and target
        // separate, including a lock/brightness change while at the ear.
        const bool cover=__atomic_load_n(&motionWantsBlank,__ATOMIC_ACQUIRE);
        if (cover && !__atomic_load_n(&marble_motion_blank,__ATOMIC_ACQUIRE) && !self->asleep) {
            const auto rc=native_legacy_panel_power(0);
            marble_motion_panel[0]=rc;
            if (!rc) {
                __atomic_store_n(&marble_motion_blank,1,__ATOMIC_RELEASE);
                native_touch_publish(0,nullptr);++marble_motion_panel[1];
            }
        }
        if (cover && __atomic_load_n(&marble_motion_blank,__ATOMIC_ACQUIRE)) {
            if (request>>63) {
                self->goal=clamp(uint32_t(request));self->rampTotal=0;self->rampStep=0;
                self->offRequested=(request&(1ULL<<62))!=0;
                if (self->offRequested) {
                    self->asleep=true;
                    __atomic_store_n(&marble_backlight_stats[7],0u,__ATOMIC_RELEASE);
                    self->publishLevel(0);
                } else {
                    self->resumeLevel=self->goal;
                }
            }
            return;
        }
        if (!cover && __atomic_load_n(&marble_motion_blank,__ATOMIC_ACQUIRE)) {
            if (self->asleep && !(request>>63)) {
                __atomic_store_n(&marble_motion_blank,0,__ATOMIC_RELEASE);return;
            }
            if (!self->offRequested && !(request>>63)) {
                const auto rc=native_legacy_panel_power(1);
                marble_motion_panel[0]=rc;
                if (rc && ++marble_motion_panel[3]<=3) {self->timer->setTimeoutMS(80);return;}
            }
            marble_motion_panel[3]=0;++marble_motion_panel[2];
            __atomic_store_n(&marble_motion_blank,0,__ATOMIC_RELEASE);
        }
#endif
        if (request>>63) {
            self->wakeRetries=0;
            self->goal=clamp(uint32_t(request));
            const uint32_t fadeMs=uint32_t((request>>32)&0x3fffffff);
            self->rampStart=self->level;
            self->rampStep=0;
            self->rampTotal=(fadeMs>=16 && self->goal!=self->level)?(fadeMs/16):0;
            self->offRequested=(request&(1ULL<<62))!=0;
            if (!self->offRequested) self->resumeLevel=self->goal;
            const uint32_t info[]={fadeMs,self->rampStart,self->goal,self->level,self->rampTotal,self->rampStep};
            if (auto *d=OSData::withBytes(info,sizeof(info))) {self->setProperty("MarbleFadeInfo",d);d->release();}
        }
        // A slider update received during system sleep supplies the resume
        // level. Only the PM wake may turn the panel on in that state.
        if (!self->systemOn || (self->asleep && self->offRequested)) {
            self->rampTotal=0;self->rampStep=0;
            return;
        }
        if (self->asleep && self->setPanelPower(true)!=kIOReturnSuccess) {
            self->retryWake();
            return;
        }
        uint32_t next=self->goal;
        if (self->rampTotal) {
            ++self->rampStep;
            if (self->rampStep>=self->rampTotal) {
                self->rampTotal=0;self->rampStep=0;next=self->goal;
            } else {
                // Smooth 60 Hz cubic ease-out: f(t) = 1 - (1 - t/T)^3.
                const int64_t T=int64_t(self->rampTotal);
                const int64_t rem=T-int64_t(self->rampStep);
                const int64_t den=T*T*T;
                const int64_t num=den-rem*rem*rem;
                const int64_t delta=int64_t(self->goal)-int64_t(self->rampStart);
                const int64_t offset=(delta*num+(delta>=0?den/2:-den/2))/den;
                next=clamp(int64_t(self->rampStart)+offset);
            }
        }
        const IOReturn status=self->writeLevel(next);
        if (status!=kIOReturnSuccess && !self->offRequested) {
            self->retryWake();
            return;
        }
        if (!self->rampTotal && self->offRequested) self->setPanelPower(false);
        if ((status==kIOReturnSuccess && self->rampTotal) ||
            __atomic_load_n(&self->pendingBrightness,__ATOMIC_ACQUIRE)) self->timer->setTimeoutMS(16);
    }
    static IOReturn setSystemPower(OSObject *owner,void *state,void *,void *,void *) {
        auto *self=static_cast<MarbleBacklight *>(owner);
        const bool on=state!=nullptr;
        if (self->systemOn==on) return kIOReturnSuccess;
        self->systemOn=on;
        self->wakeRetries=0;
        self->rampTotal=0;self->rampStep=0;
        // A dark wake restores device power, not the user's display state.
        // Only a positive brightness request clears a CoreBrightness blank.
        const bool panelOn = on && !self->offRequested;
        if (panelOn) self->goal=self->resumeLevel;
        IOReturn status=self->setPanelPower(panelOn);
        if (status==kIOReturnSuccess && panelOn) status=self->writeLevel(self->goal);
        if (status!=kIOReturnSuccess && panelOn) self->retryWake();
        return status;
    }

public:
#if defined(MARBLE_IOS27)
    void motion(const uint32_t *state,bool cover) {
        if (auto *v=OSData::withBytes(state,36)) {
            setProperty("MarbleMotion26",v);v->release();
            messageClients(0xe04d5326u);++marble_motion_panel[4];
        }
        if (__atomic_exchange_n(&motionWantsBlank,uint32_t(cover),__ATOMIC_ACQ_REL)!=cover)
            timer->setTimeoutUS(1);
    }
#endif
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        loop=IOWorkLoop::workLoop();timer=IOTimerEventSource::timerEventSource(this,&MarbleBacklight::update);
        if (!loop || !timer || loop->addEventSource(timer)!=kIOReturnSuccess) return false;
        const OSSymbol *name=OSSymbol::withCString("AppleARMBacklight");
        appleClass=name?OSMetaClass::getMetaClassWithName(name):nullptr;OSSafeReleaseNULL(name);
        if (!appleClass) {marble_backlight_stats[0]=2;return false;}
        calibration();publishLevel(level);
        setName("AppleARMBacklight");setProperty("NativeSandboxGrantProcess","*");
        __atomic_store_n(&useAppleClass,true,__ATOMIC_RELEASE);
        setProperty("backlight-control",true);setProperty("built-in",true);
        static IOPMPowerState states[2]={};
        states[0].version=states[1].version=1;
        states[1].capabilityFlags=kIOPMDeviceUsable;
        states[1].outputPowerCharacter=kIOPMPowerOn;
        states[1].inputPowerRequirement=kIOPMPowerOn;
        PMinit();
        if (!initialized) return false;
        provider->joinPMtree(this);
        if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) {PMstop();return false;}
        powerRegistered=true;
        if (changePowerStateToPriv(1)!=kIOReturnSuccess) return false;
        marble_backlight_stats[2]=level;
        __atomic_store_n(&marble_backlight_stats[7],1u,__ATOMIC_RELEASE);
        __atomic_store_n(&marble_backlight_stats[0],3u,__ATOMIC_RELEASE);
        __atomic_store_n(&backlightOwnsPanel,true,__ATOMIC_RELEASE);
#if defined(MARBLE_IOS27)
        __atomic_store_n(&motionPanel,this,__ATOMIC_RELEASE);
#endif
        registerService();IOLog("MarbleBacklight: DCS range=%u..%u initial=%u\n",kMin,kMax,level);
        return true;
    }
    IOReturn setPowerState(unsigned long state,IOService *) override {
        if (state>1 || !loop) return kIOPMAckImplied;
#if defined(MARBLE_IOS27)
        if (state && __atomic_load_n(&marble_motion_blank,__ATOMIC_ACQUIRE)) return kIOPMAckImplied;
#endif
        (void)loop->runAction(setSystemPower,this,reinterpret_cast<void *>(state));
        return kIOPMAckImplied;
    }
    void free() override {
        __atomic_store_n(&backlightOwnsPanel,false,__ATOMIC_RELEASE);
        if (powerRegistered) PMstop();
        if (timer) timer->cancelTimeout();
        if (loop && timer) loop->removeEventSource(timer);
        OSSafeReleaseNULL(timer);OSSafeReleaseNULL(loop);
        IOService::free();
    }
    IOReturn setProperties(OSObject *object) override {
        auto *properties=OSDynamicCast(OSDictionary,object);
        if (!properties) return kIOReturnBadArgument;
#if defined(MARBLE_IOS27)
        // Aggregate diagnostics only, never use acknowledgements to drive hardware.
        if (auto *ack=OSDynamicCast(OSNumber,properties->getObject("MarbleMotionAck26"))) {
            const unsigned v=ack->unsigned32BitValue(),idx=v>>24;
            if (idx<7) marble_motion_panel[5+idx]=v&0xffffff;
            return kIOReturnSuccess;
        }
        if (auto *autoFade=OSDynamicCast(OSNumber,properties->getObject("MarbleAutoFadeMs"))) {
            uint32_t f=autoFade->unsigned32BitValue();
            if (f>5000) f=5000;
            uint64_t nowNs=0;absolutetime_to_nanoseconds(mach_absolute_time(),&nowNs);
            __atomic_store_n(&autoFadeDeadline,nowNs+500000000ULL,__ATOMIC_RELEASE);
            __atomic_store_n(&autoFadeMs,f,__ATOMIC_RELEASE);
            return kIOReturnSuccess;
        }
#endif
        uint32_t target,raw,kind;bool off=false;
        if (auto *number=OSDynamicCast(OSNumber,properties->getObject("brightness-nits"))) {
            const int32_t fixed=int32_t(number->unsigned32BitValue());
            raw=uint32_t(fixed);kind=1;off=fixed==0;
            target=fixed<=int32_t(kMinNits<<16)?kMin:
                clamp(kMin+uint64_t(fixed-(kMinNits<<16))*(kMax-kMin)/((kMaxNits-kMinNits)<<16));
        } else if (auto *number=OSDynamicCast(OSNumber,properties->getObject("brightness"))) {
            const int32_t value=int32_t(number->unsigned32BitValue());target=clamp(value<0?kMin:uint32_t(value));
            raw=uint32_t(value);kind=2;off=value==0;
        } else return kIOReturnSuccess;
        uint32_t ms=0;
        if (auto *fade=OSDynamicCast(OSNumber,properties->getObject("FadePeriod"))) {
            const uint64_t value=(uint64_t(fade->unsigned32BitValue())*1000)>>16;ms=value>5000?5000:uint32_t(value);
        }
#if defined(MARBLE_IOS27)
        if (!ms && !off) {
            const uint32_t pendingFade=__atomic_load_n(&autoFadeMs,__ATOMIC_ACQUIRE);
            if (pendingFade) {
                uint64_t nowNs=0;absolutetime_to_nanoseconds(mach_absolute_time(),&nowNs);
                if (nowNs<=__atomic_load_n(&autoFadeDeadline,__ATOMIC_ACQUIRE)) ms=pendingFade;
                else __atomic_store_n(&autoFadeMs,0u,__ATOMIC_RELEASE);
            }
        } else {
            __atomic_store_n(&autoFadeMs,0u,__ATOMIC_RELEASE);
        }
#endif
        __atomic_add_fetch(&marble_backlight_stats[1],1u,__ATOMIC_RELAXED);
        marble_backlight_stats[5]=target;
        // CoreBrightness blanks the display with zero. Positive slider values
        // keep the panel's nonzero floor; a zero finishes its fade, then sleeps.
        marble_backlight_request[0]=kind;marble_backlight_request[1]=raw;
        marble_backlight_request[2]=ms;marble_backlight_request[3]=off;
        __atomic_store_n(&pendingBrightness,(1ULL<<63)|(off?(1ULL<<62):0)|(uint64_t(ms)<<32)|target,__ATOMIC_RELEASE);
        timer->setTimeoutUS(1);return kIOReturnSuccess;
    }
};
// Preserve authenticated virtual-method entries while answering the original
// backlight class identity used by CoreBrightness's built-in-display discovery.
MarbleBacklight::MetaClass MarbleBacklight::gMetaClass;
const OSMetaClass *const MarbleBacklight::metaClass=&MarbleBacklight::gMetaClass;
const OSMetaClass *const MarbleBacklight::superClass=&IOService::gMetaClass;
MarbleBacklight::MarbleBacklight(const OSMetaClass *meta):IOService(meta) {}
MarbleBacklight::~MarbleBacklight() {}
const OSMetaClass *MarbleBacklight::getMetaClass() const {
    return __atomic_load_n(&useAppleClass,__ATOMIC_ACQUIRE)&&appleClass?appleClass:&gMetaClass;
}
OSMetaClassConstructorInit(MarbleBacklight,IOService,)
OSDefineDefaultStructors(MarbleBacklight,IOService)

extern "C" bool native_marble_backlight_owns_panel(void) {
    return __atomic_load_n(&backlightOwnsPanel,__ATOMIC_ACQUIRE);
}

extern "C" void native_marble_backlight_start(void) {
    if (marble_backlight_stats[0] || !native_marble_panel_control_available()) return;
    marble_backlight_stats[0]=1;
    void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return;
    native_backlight_static_init();
    if (OSMetaClass::postModLoad(handle)) return;
    auto *service=OSTypeAlloc(MarbleBacklight);
    auto *provider=IOService::getPlatform();
    if (!service || !service->init() || !service->attach(provider) || !service->start(provider))
        IOLog("MarbleBacklight: publication stage=%u\n",marble_backlight_stats[0]);
}

#if defined(MARBLE_IOS27)
#if MARBLE_ALS_BRIDGE
extern "C" bool marble_light_publish(uint32_t seq,uint32_t now,uint32_t signal) {
    auto *p=__atomic_load_n(&motionPanel,__ATOMIC_ACQUIRE);
    if (!p) return false;
    const uint32_t sample[]={seq,now,signal};
    auto *data=OSData::withBytes(sample,sizeof(sample));
    if (!data) return false;
    const bool ok=p->setProperty("MarbleRelativeLight",data);
    data->release();
    return ok;
}
extern "C" bool marble_als_publish(uint32_t seq,uint32_t now,const uint32_t crgb[8]) {
    auto *p=__atomic_load_n(&motionPanel,__ATOMIC_ACQUIRE);
    if (!p || !crgb) return false;
    const uint32_t panelLevel=marble_backlight_stats[2];
    uint8_t rgb[3]={};
    const bool haveRgb=&native_marble_sample_als_patch && native_marble_sample_als_patch(rgb);
    const uint32_t patchWord=(haveRgb?0x01000000u:0u)|(uint32_t(rgb[0])<<16)|(uint32_t(rgb[1])<<8)|uint32_t(rgb[2]);
    const uint32_t sample[]={seq,now,panelLevel,crgb[2],crgb[3],crgb[4],crgb[5],patchWord};
    auto *data=OSData::withBytes(sample,sizeof(sample));
    if (!data) return false;
    const bool ok=p->setProperty("MarbleAlsChannels",data);
    data->release();
    if (ok) p->messageClients(0xe04d5327u);
    return ok;
}
#endif
extern "C" void marble_motion_publish(const uint32_t *state,bool cover) {
    if (auto *p=__atomic_load_n(&motionPanel,__ATOMIC_ACQUIRE)) p->motion(state,cover);
}
#endif
