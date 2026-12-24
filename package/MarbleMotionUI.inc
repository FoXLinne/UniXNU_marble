// SPDX-License-Identifier: MIT
// Only SpringBoard and backboardd consume the semantic snapshot. No raw
// accelerometer, gyro or telephony data are exposed through the UI layer.
#include <dlfcn.h>
#import <IOKit/IOKitLib.h>
#include "MarbleBrightnessPolicy.h"
#include <mach/mach_time.h>
static io_service_t motionService;
static io_object_t motionInterest;
static IONotificationPortRef motionPort;
static bool motionSB;
static uint32_t motionLastWake, motionDirection, motionCount;
static BOOL motionSeen;
static MarbleLightState motionLight;
static MarbleStockLightState stockLight;
static MarbleRelativeLight relativeLight;
static void motionAck(unsigned kind,unsigned n) {
    typedef kern_return_t (*WriteMetric)(io_registry_entry_t,CFStringRef,CFTypeRef);
    WriteMetric writeMetric=(WriteMetric)dlsym(RTLD_DEFAULT,"IORegistryEntrySetCFProperty");
    if (writeMetric) writeMetric(motionService,CFSTR("MarbleMotionAck26"),
        (CFTypeRef)@((kind<<24)|(n&0xffffff)));
}
static id motionObject(id target,const char *name) {
    SEL sel=sel_registerName(name);
    if (!target || !signature(class_getInstanceMethod(object_getClass(target),sel),'@',0,"")) return nil;
    return ((id(*)(id,SEL))objc_msgSend)(target,sel);
}
static bool motionPreference(CFStringRef key,CFStringRef domain) {
    Boolean present=false;
    Boolean flag=CFPreferencesGetAppBooleanValue(key,domain,&present);
    return !present || flag;
}
static bool motionAutoBrightnessEnabled(void) {
    typedef unsigned char (*AxAutoBrightFn)(void);
    static AxAutoBrightFn axFn;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        void *lib=dlopen("/usr/lib/libAccessibility.dylib",RTLD_LAZY|RTLD_LOCAL);
        if (lib) axFn=(AxAutoBrightFn)dlsym(lib,"_AXSAutoBrightnessEnabled");
        if (!axFn) axFn=(AxAutoBrightFn)dlsym(RTLD_DEFAULT,"_AXSAutoBrightnessEnabled");
    });
    if (axFn) return axFn()!=0;
    CFPreferencesAppSynchronize(CFSTR("com.apple.backboardd"));
    return motionPreference(CFSTR("BKEnableALS"),CFSTR("com.apple.backboardd"));
}
static unsigned motionRotate(unsigned d) {
    id hid=motionObject((id)objc_lookUpClass("BKHIDSystemInterface"),"sharedInstance");
    SEL change=sel_registerName("hidSystem:receivedUpdatedDeviceOrientation:");
    Method m=class_getInstanceMethod(object_getClass(hid),change);
    if (!hid || !m) return 1;
    id sys=motionObject(hid,"system");
    if (signature(m,'v',2,"@q") || signature(m,'v',2,"@Q"))
        ((void(*)(id,SEL,id,NSInteger))objc_msgSend)(hid,change,sys,d);
    else if (signature(m,'v',2,"@i") || signature(m,'v',2,"@I"))
        ((void(*)(id,SEL,id,int))objc_msgSend)(hid,change,sys,(int)d);
    else return 2;
    return 0;
}
static unsigned motionRaise(void) {
    if (!motionPreference(CFSTR("SBEnableLiftToWake"),CFSTR("com.apple.springboard")) ||
        !motionPreference(CFSTR("MotionToWakeEnabled"),CFSTR("com.apple.springboard"))) return 4;
    // 24B119 has display-specific accessors. Use the primary display only.
    id cls=(id)objc_lookUpClass("SBBacklightController");
    id bc=motionObject(cls,"sharedInstanceForMainDisplayIfExists");
    if (!bc) bc=motionObject(cls,"sharedInstanceForMainDisplay");
    if (!bc) bc=motionObject(cls,"sharedInstanceIfExists");
    if (!bc) return 1;
    SEL isOn=sel_registerName("screenIsOn");
    if (signature(class_getInstanceMethod(object_getClass(bc),isOn),'B',0,"") &&
        ((BOOL(*)(id,SEL))objc_msgSend)(bc,isOn)) return 3;
    SEL sel=sel_registerName("turnOnScreenFullyWithBacklightSource:");
    Method m=class_getInstanceMethod(object_getClass(bc),sel);
    if (signature(m,'v',1,"q") || signature(m,'v',1,"Q"))
        ((void(*)(id,SEL,NSInteger))objc_msgSend)(bc,sel,1);
    else if (signature(m,'v',1,"i") || signature(m,'v',1,"I"))
        ((void(*)(id,SEL,int))objc_msgSend)(bc,sel,1);
    else return 2;
    return 0;
}
// 24B119 DisplayModule uses these same BackBoardServices calls for its slider.
// A transaction owns exactly one update. Do not change auto-brightness settings.
typedef struct {
    float (*read)(void);
    bool (*available)(void);
    CFTypeRef (*begin)(CFAllocatorRef);
    void (*set)(float, bool);
} MarbleDisplayLight;
static const MarbleDisplayLight *motionDisplayLight(void) {
    static MarbleDisplayLight api;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        void *bks=dlopen("/System/Library/PrivateFrameworks/BackBoardServices.framework/BackBoardServices",
                         RTLD_LAZY|RTLD_LOCAL);
        if (!bks) return;
        api.read=(float (*)(void))dlsym(bks,"BKSDisplayBrightnessGetCurrent");
        api.available=(bool (*)(void))dlsym(bks,"BKSDisplayBrightnessIsBrightnessLevelControlAvailable");
        api.begin=(CFTypeRef (*)(CFAllocatorRef))dlsym(bks,"BKSDisplayBrightnessTransactionCreate");
        api.set=(void (*)(float,bool))dlsym(bks,"BKSDisplayBrightnessSet");
    });
    return api.read && api.available && api.begin && api.set ? &api : NULL;
}
// Ack 6 bytes, low to high: decision, last readback percentage + 1, last outcome.
// 1 preference, 2 missing API, 3 stale, 4 hold, 5 sent, 6 covered/call, 7 off,
// 8 match, 9 mismatch, 10 unavailable, 11 no transaction, 12 invalid, 13 exception.
static unsigned motionLightPercent;
static void motionLightStatus(unsigned status) {
    static unsigned last,readback;
    if (status==8 || status==9 || status>=11) readback=status;
    unsigned packed=(readback<<16)|(motionLightPercent<<8)|status;
    if (last!=packed) {motionAck(6,packed);last=packed;}
}
static void motionBrightness(int32_t lux) {
    if (!motionAutoBrightnessEnabled()) {
        relativeLight=(MarbleRelativeLight){0};motionLight=(MarbleLightState){0};
        stockLight=(MarbleStockLightState){0};
        motionLightStatus(1);return;
    }
    const MarbleDisplayLight *api=motionDisplayLight();
    if (!api) {motionLightStatus(2);return;}
    if (!api->available()) {relativeLight.direction=0;motionLightStatus(10);return;}
    double now=NSProcessInfo.processInfo.systemUptime;
    double slider=api->read();
    if (!(slider>=0 && slider<=1)) {motionLightPercent=0;motionLightStatus(12);return;}
    const MarbleRelativeLight previousRelative=relativeLight;
    const MarbleLightState previousLight=motionLight;
    const MarbleStockLightState previousStock=stockLight;
    double target=-1;
    uint32_t alsCrgb[8]={};
    uint32_t sample[3]={};
    if (lux==0) {
        CFTypeRef rawCrgb=IORegistryEntryCreateCFProperty(motionService,CFSTR("MarbleAlsChannels"),NULL,0);
        if (rawCrgb) {
            if (CFGetTypeID(rawCrgb)==CFDataGetTypeID()) {
                CFIndex len=CFDataGetLength(rawCrgb);
                if (len==sizeof(alsCrgb) || len==7*sizeof(uint32_t))
                    CFDataGetBytes(rawCrgb,CFRangeMake(0,len),(UInt8 *)alsCrgb);
            }
            CFRelease(rawCrgb);
        }
        if (!alsCrgb[0]) {
            CFTypeRef raw=IORegistryEntryCreateCFProperty(motionService,CFSTR("MarbleRelativeLight"),NULL,0);
            if (raw) {
                if (CFGetTypeID(raw)==CFDataGetTypeID() && CFDataGetLength(raw)==sizeof(sample))
                    CFDataGetBytes(raw,CFRangeMake(0,sizeof(sample)),(UInt8 *)sample);
                CFRelease(raw);
            }
        }
    }
    const uint32_t ageCrgb=(uint32_t)(uint64_t)(now*1000)-alsCrgb[1];
    const uint32_t age=(uint32_t)(uint64_t)(now*1000)-sample[1];
    if (alsCrgb[0] && ageCrgb<=2500) {
        relativeLight=(MarbleRelativeLight){0};
        const int havePatch=(alsCrgb[7]>>24)!=0;
        const int32_t estLux=marbleStockEstimateAmbientLuxMilliRgb(
            (double)alsCrgb[3]/1000.0,(double)alsCrgb[4]/1000.0,
            (double)alsCrgb[5]/1000.0,(double)alsCrgb[6]/1000.0,
            alsCrgb[2],0,havePatch,
            (uint8_t)((alsCrgb[7]>>16)&0xffu),
            (uint8_t)((alsCrgb[7]>>8)&0xffu),
            (uint8_t)(alsCrgb[7]&0xffu));
        target=marbleStockAdjust(&stockLight,now,slider,estLux);
    } else if (sample[0] && age<=2500) {
        target=marbleRelativeAdjust(&relativeLight,now,slider,sample[0],sample[2]);
    } else if (lux<=0 && (sample[0] || relativeLight.initialized)) {
        target=marbleRelativeExpire(&relativeLight,now,slider);
        if (target<0) {motionLightStatus(3);return;}
    } else if (lux>=0) {
        relativeLight=(MarbleRelativeLight){0};
        target=marbleStockAdjust(&stockLight,now,slider,lux);
    } else {motionLightStatus(3);return;}
    if (target<0) {motionLightStatus(4);return;}
    CFTypeRef transaction=api->begin(NULL);
    if (!transaction) {
        relativeLight=previousRelative;motionLight=previousLight;stockLight=previousStock;
        motionLightPercent=0;motionLightStatus(11);return;
    }
    typedef kern_return_t (*WriteProp)(io_registry_entry_t,CFStringRef,CFTypeRef);
    WriteProp writeProp=(WriteProp)dlsym(RTLD_DEFAULT,"IORegistryEntrySetCFProperty");
    if (writeProp) {
        uint32_t fadeMs=marbleStockFadeMs(slider,target);
        writeProp(motionService,CFSTR("MarbleAutoFadeMs"),(CFTypeRef)@(fadeMs));
    }
    @try {
        api->set((float)target,true);
    } @finally {
        CFRelease(transaction);
    }
    motionAck(4,(unsigned)(target*1000+0.5)+1);
    motionLightStatus(5);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC/2),dispatch_get_main_queue(),^{
        motionLightPercent=0;
        @try {
            double actual=api->read();
            if (!(actual>=0 && actual<=1)) {motionLightStatus(12);return;}
            motionLightPercent=(unsigned)(actual*100+0.5)+1;
            motionLightStatus(marbleAbs(actual-target)<0.035?8:9);
        } @catch (NSException *exception) {(void)exception;motionLightStatus(13);}
    });
}
static void motionRead(void) {
    @autoreleasepool {
        CFTypeRef data=IORegistryEntryCreateCFProperty(motionService,CFSTR("MarbleMotion26"),NULL,0);
        if (!data) return;
        uint32_t v[9]={};
        if (CFGetTypeID(data)==CFDataGetTypeID() && CFDataGetLength(data)==sizeof(v))
            CFDataGetBytes(data,CFRangeMake(0,sizeof(v)),(UInt8 *)v);
        CFRelease(data);
        if (v[0]!=0x4d533236) return;
        @try {
            if (!motionSeen) {motionLastWake=v[5];motionSeen=YES;motionAck(motionSB?1:0,1);}
            if (!motionSB) {
                if (!v[4] || v[8]) {motionDirection=0;return;}
                if (v[1]>=1 && v[1]<=4 && v[1]!=motionDirection) {
                    unsigned status=motionRotate(v[1]);
                    if (!status) motionDirection=v[1];
                    motionAck(2,(status<<16)|((++motionCount&4095)<<4)|v[1]);
                }
                return;
            }
            if (v[5]!=motionLastWake) {
                motionLastWake=v[5];
                uint32_t now=(uint32_t)(uint64_t)(NSProcessInfo.processInfo.systemUptime*1000);
                if (!v[3] && !v[4] && !v[7] && (uint32_t)(now-v[6])<1800)
                    motionAck(3,(motionRaise()<<16)|(v[5]&65535));
            }
            static bool motionWasCallBlank;
            static double motionCallUnblankUntil;
            if (!v[4]) {
                motionLight=(MarbleLightState){0};stockLight=(MarbleStockLightState){0};relativeLight.direction=0;
                motionWasCallBlank=false;motionCallUnblankUntil=0;
                motionLightStatus(7);return;
            }
            if (v[7] || v[8]) {
                motionWasCallBlank=true;
                relativeLight.direction=0;motionLightStatus(6);
            } else {
                double nowSec=NSProcessInfo.processInfo.systemUptime;
                if (motionWasCallBlank) {
                    motionWasCallBlank=false;
                    motionCallUnblankUntil=nowSec+0.6;
                }
                if (nowSec>=motionCallUnblankUntil) motionBrightness((int32_t)v[2]);
                else motionLightStatus(6);
            }
        } @catch (NSException *exception) { (void)exception;motionAck(5,motionSB?2:1); }
    }
}
static void motionChanged(void *ctx,io_service_t svc,natural_t type,void *arg) {
    (void)ctx;(void)svc;(void)arg;
    if (type==0xe04d5326u || type==0xe04d5327u) motionRead();
}
#if defined(MARBLE_TORCH)
#include "MarbleTorchUI.inc"
#endif
static void motionAttach(void) {
    if (!motionService) {
        motionService=IOServiceGetMatchingService(0,IOServiceNameMatching("AppleARMBacklight"));
        if (!motionService) motionService=IOServiceGetMatchingService(0,IOServiceMatching("AppleARMBacklight"));
        if (motionService) {
            motionPort=IONotificationPortCreate(0);
            if (motionPort) {
                IONotificationPortSetDispatchQueue(motionPort,dispatch_get_main_queue());
                IOServiceAddInterestNotification(motionPort,motionService,kIOGeneralInterest,
                    motionChanged,NULL,&motionInterest);
            }
        }
    }
    if (motionService) {
        motionRead();
#if defined(MARBLE_TORCH)
        torchReconcile();
#endif
    }
    // Pure event-driven once IOKit interest notification is registered.
    // Only retry attachment during early boot before AppleARMBacklight appears.
#if defined(MARBLE_TORCH)
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,(int64_t)(motionInterest?NSEC_PER_SEC:NSEC_PER_SEC/2)),
                   dispatch_get_main_queue(),^{motionAttach();});
#else
    if (!motionInterest) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,(int64_t)(NSEC_PER_SEC/2)),
                       dispatch_get_main_queue(),^{motionAttach();});
    }
#endif
}
static void installMotionUI(void) {
    motionSB=!strcmp(getprogname(),"SpringBoard");
    if (!motionSB && strcmp(getprogname(),"backboardd")) return;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,4*NSEC_PER_SEC),dispatch_get_main_queue(),^{motionAttach();});
}
