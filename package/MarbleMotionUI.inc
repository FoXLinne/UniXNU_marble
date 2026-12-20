// SPDX-License-Identifier: MIT
// Only SpringBoard and backboardd consume the semantic snapshot. No raw
// accelerometer, gyro or telephony data are exposed through the UI layer.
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
static void motionBrightness(int32_t lux) {
    if (lux<0 || !motionPreference(CFSTR("AutoBrightnessEnable"),CFSTR("com.apple.CoreBrightness")) ||
        !motionPreference(CFSTR("AutoBrightness"),CFSTR("com.apple.springboard"))) return;
    id screen=motionObject((id)objc_lookUpClass("UIScreen"),"mainScreen");
    SEL read=sel_registerName("brightness"),write=sel_registerName("setBrightness:");
    if (!screen || !signature(class_getInstanceMethod(object_getClass(screen),read),'d',0,"") ||
        !signature(class_getInstanceMethod(object_getClass(screen),write),'v',1,"d")) return;
    double slider=((double(*)(id,SEL))objc_msgSend)(screen,read);
    double target=marbleAdjust(&motionLight,NSProcessInfo.processInfo.systemUptime,slider,lux);
    if (target<0) return;
    ((void(*)(id,SEL,double))objc_msgSend)(screen,write,target);
    motionAck(4,(unsigned)(target*1000)+1);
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
            if (!v[4]) {motionLight=(MarbleLightState){0};return;}
            if (!v[3] && !v[7] && !v[8]) motionBrightness((int32_t)v[2]);
        } @catch (NSException *exception) { (void)exception;motionAck(5,motionSB?2:1); }
    }
}
static void motionChanged(void *ctx,io_service_t svc,natural_t type,void *arg) {
    (void)ctx;(void)svc;(void)arg;
    if (type==0xe04d5326u) motionRead();
}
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
    if (motionService) motionRead();
    // Slow reconciliation also covers late HID startup and missed/coalesced edges.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,(int64_t)(motionInterest?2*NSEC_PER_SEC:NSEC_PER_SEC/2)),
                   dispatch_get_main_queue(),^{motionAttach();});
}
static void installMotionUI(void) {
    motionSB=!strcmp(getprogname(),"SpringBoard");
    if (!motionSB && strcmp(getprogname(),"backboardd")) return;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,4*NSEC_PER_SEC),dispatch_get_main_queue(),^{motionAttach();});
}
