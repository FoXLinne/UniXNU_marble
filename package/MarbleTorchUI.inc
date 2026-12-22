// SPDX-License-Identifier: MIT
// 24B119 FlashlightModule and the lock screen share SBUIFlashlightController.
// Keep its observer protocol. Expose no fictitious AVCaptureDevice or camera flash.
static unsigned torchStep, torchPrevious=2;
static bool torchInstalled;
static unsigned torchActual(void) {
    CFTypeRef value=IORegistryEntryCreateCFProperty(motionService,CFSTR("MarbleTorchActual"),NULL,0);
    int n=-1;
    if (value && CFGetTypeID(value)==CFNumberGetTypeID())
        CFNumberGetValue((CFNumberRef)value,kCFNumberIntType,&n);
    if (value) CFRelease(value);
    return n>=0 && n<=4?(unsigned)n:255;
}
static bool torchWrite(unsigned n) {
    typedef kern_return_t (*Write)(io_registry_entry_t,CFStringRef,CFTypeRef);
    Write write=(Write)dlsym(RTLD_DEFAULT,"IORegistryEntrySetCFProperty");
    return write && !write(motionService,CFSTR("MarbleTorchStep"),(CFTypeRef)@(n)) && torchActual()==n;
}
static void torchReport(id controller,unsigned n) {
    if (__atomic_exchange_n(&torchStep,n,__ATOMIC_ACQ_REL)==n) return;
    dispatch_async(dispatch_get_main_queue(),^{
        unsigned actual=__atomic_load_n(&torchStep,__ATOMIC_ACQUIRE);
        ((void(*)(id,SEL,unsigned long long))objc_msgSend)(controller,
            sel_registerName("_postLevelChangeNotification:"),actual);
    });
}
static void torchSet(id controller,SEL sel,unsigned long long n) {
    (void)sel;
    @synchronized([NSProcessInfo class]) {
        if (n>4) n=4;
        if (!torchWrite((unsigned)n)) {torchWrite(0);n=0;}
        if (n) torchPrevious=(unsigned)n;
        torchReport(controller,(unsigned)n);
    }
}
static void torchOn(id c,SEL s,id reason) {
    (void)reason;
    @synchronized([NSProcessInfo class]) {torchSet(c,s,torchPrevious);}
}
static void torchOff(id c,SEL s,id reason) {(void)reason;torchSet(c,s,0);}
static void torchCool(id c,SEL s,id reason,bool cool) {(void)cool;torchOff(c,s,reason);}
static unsigned long long torchGet(id c,SEL s) {
    (void)c;(void)s;return __atomic_load_n(&torchStep,__ATOMIC_ACQUIRE);
}
static float torchIntensity(id c,SEL s) {return (float)torchGet(c,s)*0.25f;}
static void torchChange(id c,SEL s,double v,double w,bool animate) {
    (void)w;(void)animate;
    torchSet(c,s,!(v>0)?0:v<=0.25?1:v<=0.50?2:v<=0.75?3:4);
}
static bool torchAvailable(id c,SEL s) {(void)c;(void)s;return torchActual()<=4;}
// 24B119 queues an AVFlashlight construction here even for a nil backend.
// On marble that worker aborts before the first frame. The PMIC is already
// initialized, and the controller's normal observer table remains in use.
static void torchBackendInit(id c,SEL s) {(void)c;(void)s;}
static bool torchDynamic(id c,SEL s) {(void)c;(void)s;return false;}
// 24B119. The SpringBoard process only reports booleans about this module.
// No layout, unrelated module names, screen pixels or user preferences.
static unsigned torchCCFlags;
static IMP torchCCOriginal;
static void torchCCReport(unsigned bits) {
    unsigned before=torchCCFlags;
    torchCCFlags|=bits;
    if (before!=torchCCFlags) motionAck(7,torchCCFlags);
}
static void torchCCGlyph(id vc,const char *get,const char *set,NSString *symbol,unsigned shift) {
    SEL setter=sel_registerName(set);
    if (!signature(class_getInstanceMethod(object_getClass(vc),sel_registerName(get)),'@',0,"") ||
        !signature(class_getInstanceMethod(object_getClass(vc),setter),'v',1,"@")) return;
    if (motionObject(vc,get)) {torchCCReport(1u<<shift);return;}
    Class image=objc_lookUpClass("UIImage");
    SEL lookup=sel_registerName("systemImageNamed:");
    if (!signature(class_getClassMethod(image,lookup),'@',1,"@")) return;
    id glyph=((id(*)(id,SEL,id))objc_msgSend)((id)image,lookup,symbol);
    if (!glyph) return;
    ((void(*)(id,SEL,id))objc_msgSend)(vc,setter,glyph);
    if (motionObject(vc,get)) torchCCReport(2u<<shift);
}
static void torchCCAppear(id vc,SEL sel,bool animated) {
    ((void(*)(id,SEL,bool))torchCCOriginal)(vc,sel,animated);
    if (![NSThread isMainThread]) return;
    @try {
        torchCCReport(1u<<7);
        torchCCGlyph(vc,"glyphImage","setGlyphImage:",@"flashlight.off.fill",8);
        torchCCGlyph(vc,"selectedGlyphImage","setSelectedGlyphImage:",@"flashlight.on.fill",10);
        if (motionObject(vc,"buttonView")) torchCCReport(1u<<12);
    } @catch (NSException *exception) {(void)exception;torchCCReport(1u<<15);}
}
static void torchCCInspect(void) {
    static unsigned checks;
    if (checks>=90 || ![NSThread isMainThread]) return;
    @try {
        unsigned tick=checks++;
        if (tick==0 || tick==5 || tick==15 || tick==45 || tick==89) {
            NSString *identifier=@"com.apple.control-center.FlashlightModule";
            id repo=motionObject((id)objc_lookUpClass("CCSModuleRepository"),"sharedInstance");
            if (repo) torchCCReport(1);
            id allowed=motionObject(repo,"loadableModuleIdentifiers");
            if ([allowed isKindOfClass:[NSSet class]] || [allowed isKindOfClass:[NSArray class]]) {
                torchCCReport(2);
                if ([allowed containsObject:identifier]) torchCCReport(4);
            }
            void *lib=dlopen("/usr/lib/libMobileGestalt.dylib",RTLD_NOW|RTLD_LOCAL);
            CFTypeRef (*copy)(CFStringRef)=lib?(CFTypeRef(*)(CFStringRef))dlsym(lib,"MGCopyAnswer"):NULL;
            if (copy) {
                CFTypeRef v=copy(CFSTR("camera-flash"));
                if (v) {
                    torchCCReport(8);
                    if (CFEqual(v,kCFBooleanTrue)) torchCCReport(16);
                    CFRelease(v);
                }
            }
            if (lib) dlclose(lib);
        }
        Class cls=objc_lookUpClass("CCUIFlashlightModuleViewController");
        if (!cls || torchCCOriginal) return;
        torchCCReport(32);
        SEL sel=sel_registerName("viewWillAppear:");
        Method m=class_getInstanceMethod(cls,sel);
        if (m==class_getInstanceMethod(class_getSuperclass(cls),sel) || !signature(m,'v',1,"B")) return;
        torchCCOriginal=method_setImplementation(m,(IMP)torchCCAppear);
        torchCCReport(64);
    } @catch (NSException *exception) {(void)exception;torchCCReport(1u<<15);}
}
static void torchReconcile(void) {
    if (!motionSB || !motionService) return;
    Class cls=objc_lookUpClass("SBUIFlashlightController");
    if (!cls) return;
    if (!torchInstalled) {
        if (torchActual()>4) return;
        struct Hook {const char *name;char ret;const char *args;IMP body;};
        const struct Hook hooks[]={
            {"_performAsyncDefaultInitalization",'v',"",(IMP)torchBackendInit},
            {"deviceSupportsDynamicFlashlightInterface",'B',"",(IMP)torchDynamic},
            {"isAvailable",'B',"",(IMP)torchAvailable},
            {"level",'Q',"",(IMP)torchGet},
            {"intensity",'f',"",(IMP)torchIntensity},
            {"setLevel:",'v',"Q",(IMP)torchSet},
            {"setIntensity:width:animated:",'v',"ddB",(IMP)torchChange},
            {"turnFlashlightOnForReason:",'v',"@",(IMP)torchOn},
            {"turnFlashlightOffForReason:",'v',"@",(IMP)torchOff},
            {"turnFlashlightOffForReason:withCoolDown:",'v',"@B",(IMP)torchCool}
        };
        Method methods[sizeof(hooks)/sizeof(*hooks)];
        Method avail=class_getClassMethod(cls,sel_registerName("deviceSupportsFlashlight"));
        if (!signature(avail,'B',0,"") ||
            !signature(class_getInstanceMethod(cls,sel_registerName("_postLevelChangeNotification:")),'v',1,"Q") ||
            !signature(class_getInstanceMethod(cls,sel_registerName("_postAvailabilityChangeNotification:")),'v',1,"B")) return;
        for (unsigned i=0;i<sizeof(hooks)/sizeof(*hooks);++i) {
            methods[i]=class_getInstanceMethod(cls,sel_registerName(hooks[i].name));
            if (!signature(methods[i],hooks[i].ret,(unsigned)strlen(hooks[i].args),hooks[i].args)) return;
        }
        for (unsigned i=0;i<sizeof(hooks)/sizeof(*hooks);++i) method_setImplementation(methods[i],hooks[i].body);
        method_setImplementation(avail,(IMP)torchAvailable);
        torchInstalled=true;
        torchWrite(0);
        id c=motionObject((id)cls,"sharedInstance");
        if (c) ((void(*)(id,SEL,bool))objc_msgSend)(c,sel_registerName("_postAvailabilityChangeNotification:"),true);
    }
    torchCCInspect();
    if (!torchGet(nil,NULL)) return;
    id controller=motionObject((id)cls,"sharedInstance");
    @synchronized([NSProcessInfo class]) {
        unsigned n=(unsigned)torchGet(nil,NULL);
        if (n && (torchActual()!=n || !torchWrite(n))) {
            torchWrite(0);torchReport(controller,0);
        }
    }
}
