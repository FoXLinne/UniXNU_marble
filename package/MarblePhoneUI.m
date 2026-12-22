// SPDX-License-Identifier: MIT
// Phone UI integration for the marble display and battery services.
#import <Foundation/Foundation.h>
#include <CoreGraphics/CGGeometry.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include "MarbleScreenGeometry.h"

static IMP originalBatteryUpdate;
static IMP originalDictationAvailability;
static IMP originalResourceValue;
static IMP originalDisplayComposition;
static IMP originalAddDisplay;
static IMP originalAssertion;
static IMP originalWallpaperColor;
static Ivar wallpaperHomeController, wallpaperLockController;
static bool queued, installed;
static void installPhysicalIdlePolicy(void);
static bool signature(Method method, char result, unsigned count, const char *arguments)
{
    if (!method || method_getNumberOfArguments(method) != count + 2) return false;
    char *type = method_copyReturnType(method);
    bool valid = type && type[strspn(type, "rnNoORV")] == result;
    free(type);
    for (unsigned i = 0; valid && i < count; ++i) {
        type = method_copyArgumentType(method, i + 2);
        valid = type && type[strspn(type, "rnNoORV")] == arguments[i];
        free(type);
    }
    return valid;
}

static void assertionFailure(id self, SEL selector, NSString *function, NSString *file,
                             NSInteger line, NSString *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    NSString *message = [[[NSString alloc] initWithFormat:format arguments:arguments] autorelease];
    va_end(arguments);
    NSArray<NSNumber *> *frames = [NSThread callStackReturnAddresses];
    char text[64];
    unsigned long long callers[3] = {};
    for (NSUInteger i = 0; i < 3 && i + 3 < frames.count; ++i)
        callers[i] = frames[i + 3].unsignedLongLongValue;
    snprintf(text, sizeof(text), "assert %llx %llx %llx", callers[0], callers[1], callers[2]);
    void (*note)(const char *) = (void (*)(const char *))dlsym(RTLD_DEFAULT, "native_bridge_metal_note");
    if (note) note(text);
    ((void (*)(id, SEL, id, id, NSInteger, id, ...))originalAssertion)(self, selector,
        function, file, line, @"%@", message);
}

static void installAssertionCapture(void)
{
    if (originalAssertion) return;
    Method method = class_getInstanceMethod([NSAssertionHandler class],
        @selector(handleFailureInFunction:file:lineNumber:description:));
    if (signature(method, 'v', 4, "@@q@"))
        originalAssertion = method_setImplementation(method, (IMP)assertionFailure);
}

static void wallpaperProminentColor(id self, SEL selector, void (^completion)(id))
{
    id home = object_getIvar(self, wallpaperHomeController);
    id lock = object_getIvar(self, wallpaperLockController);
    if (home || lock) {
        ((void (*)(id, SEL, id))originalWallpaperColor)(self, selector, completion);
        return;
    }
    if (!completion) return;
    id colorClass = (id)objc_lookUpClass("UIColor");
    id color = ((id (*)(id, SEL))objc_msgSend)(colorClass, sel_registerName("blackColor"));
    if (((BOOL (*)(id, SEL))objc_msgSend)(self, sel_registerName("isViewLoaded"))) {
        id view = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("view"));
        id background = ((id (*)(id, SEL))objc_msgSend)(view, sel_registerName("backgroundColor"));
        if (background) color = background;
    }
    dispatch_async(dispatch_get_main_queue(), ^{ completion(color); });
}

static void installWallpaperColor(void)
{
    if (originalWallpaperColor || strcmp(getprogname(), "SpringBoard")) return;
    Class cls = objc_lookUpClass("PBUIPosterViewController");
    Method method = class_getInstanceMethod(cls, sel_registerName("fetchWallpaperProminentColor:"));
    Ivar home = class_getInstanceVariable(cls, "_homeViewController");
    Ivar lock = class_getInstanceVariable(cls, "_lockViewController");
    if (!home || !lock || !signature(method, 'v', 1, "@") ||
        !signature(class_getInstanceMethod(cls, sel_registerName("isViewLoaded")), 'B', 0, "")) return;
    wallpaperHomeController = home;
    wallpaperLockController = lock;
    originalWallpaperColor = method_setImplementation(method, (IMP)wallpaperProminentColor);
}

struct VisualProviderBinding {
    const char *factoryName, *islandName, *splitName;
    IMP original;
    Class provider;
};
static struct VisualProviderBinding visualBindings[] = {
    {"_UIStatusBarVisualProvider_iOS", "_UIStatusBarVisualProvider_DynamicSplit", "_UIStatusBarVisualProvider_Split", NULL, Nil},
    {"STUIStatusBarVisualProvider_iOS", "STUIStatusBarVisualProvider_DynamicSplit", "STUIStatusBarVisualProvider_Split", NULL, Nil},
};
uint32_t marble_phone_ui_state;
static unsigned visualInstalling, compositionInstalling;

static bool selectedDeviceHasIsland(void)
{
    static bool queried, island;
    if (!queried) {
        void *library = dlopen("/usr/lib/libMobileGestalt.dylib", RTLD_NOW | RTLD_LOCAL);
        CFTypeRef (*copy)(CFStringRef) = library ? (CFTypeRef (*)(CFStringRef))dlsym(library, "MGCopyAnswer") : NULL;
        if (copy) {
            CFTypeRef value = copy(CFSTR("DeviceSupportsDynamicIsland"));
            island = value && CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue(value);
            if (value) CFRelease(value);
        }
        if (library) dlclose(library);
        queried = true;
    }
    return island;
}

static Class visualProvider(id self, SEL selector, id screen, id info)
{
    unsigned index = !strncmp(class_getName((Class)self), "STUI", 4);
    struct VisualProviderBinding *binding = &visualBindings[index];
    if (binding->provider && [screen respondsToSelector:sel_registerName("_isEmbeddedScreen")] &&
        ((BOOL (*)(id, SEL))objc_msgSend)(screen, sel_registerName("_isEmbeddedScreen"))) {
        Class provider = ((Class (*)(id, SEL, id, id))objc_msgSend)(binding->provider, selector, screen, info);
        if (provider) return provider;
    }
    return ((Class (*)(id, SEL, id, id))binding->original)(self, selector, screen, info);
}

static void installNativeScreen(void)
{
    marble_screen_geometry_install();
    for (unsigned i = 0; i < sizeof(visualBindings) / sizeof(visualBindings[0]); ++i) {
        struct VisualProviderBinding *binding = &visualBindings[i];
        if (binding->original) continue;
        Class factory = objc_lookUpClass(binding->factoryName);
        Class provider = objc_lookUpClass(selectedDeviceHasIsland() ? binding->islandName : binding->splitName);
        Method method = class_getClassMethod(factory,
            sel_registerName("visualProviderSubclassForScreen:visualProviderInfo:"));
        if (!provider || !signature(method, '#', 2, "@@")) continue;
        if (__atomic_fetch_or(&visualInstalling, 1u << i, __ATOMIC_ACQ_REL) & (1u << i)) continue;
        binding->provider = provider;
        binding->original = method_getImplementation(method);
        method_setImplementation(method, (IMP)visualProvider);
        __atomic_fetch_or(&marble_phone_ui_state, 1u << i, __ATOMIC_RELEASE);
    }
}

static BOOL dictationAvailable(id self, SEL selector)
{
    CFPropertyListRef enabled = CFPreferencesCopyAppValue(CFSTR("Dictation Enabled"),
        CFSTR("com.apple.assistant.support"));
    bool disabled = enabled && CFEqual(enabled, kCFBooleanFalse);
    if (enabled) CFRelease(enabled);
    if (disabled) return NO;
    return ((BOOL (*)(id, SEL))originalDictationAvailability)(self, selector);
}

static void installDictation(void)
{
    if (originalDictationAvailability) return;
    Method method = class_getClassMethod(objc_lookUpClass("UIDictationController"),
        sel_registerName("dictationIsFunctional"));
    // Respect the opt-out before UIKit refreshes unavailable speech languages for the keyboard dock.
    if (signature(method, 'B', 0, ""))
        originalDictationAvailability = method_setImplementation(method, (IMP)dictationAvailable);
}

static BOOL resourceValue(id self, SEL selector, id *value, NSString *key, NSError **error)
{
    BOOL result = ((BOOL (*)(id, SEL, id *, NSString *, NSError **))originalResourceValue)(self, selector, value, key, error);
    if (result && value && !*value && [key isEqualToString:NSURLFileProtectionKey]) {
        NSNumber *encrypted = nil;
        BOOL known = ((BOOL (*)(id, SEL, id *, NSString *, NSError **))originalResourceValue)(self,
            selector, (id *)&encrypted, NSURLVolumeIsEncryptedKey, NULL);
        if (known && [encrypted isKindOfClass:[NSNumber class]] && !encrypted.boolValue)
            *value = NSURLFileProtectionNone;
    }
    return result;
}

static void installFileProtection(void)
{
    // An unencrypted volume has no file protection even when its resource value is absent.
    Method method = class_getInstanceMethod([NSURL class], sel_registerName("getResourceValue:forKey:error:"));
    if (signature(method, 'B', 3, "^@^"))
        originalResourceValue = method_setImplementation(method, (IMP)resourceValue);
}

static void displayComposition(id self, SEL selector, BOOL enabled)
{
    (void)enabled;
    ((void (*)(id, SEL, BOOL))originalDisplayComposition)(self, selector, NO);
}

static void addDisplay(id self, SEL selector, id display)
{
    ((void (*)(id, SEL, BOOL))objc_msgSend)(display, sel_registerName("setAllowsDisplayCompositing:"), NO);
    ((void (*)(id, SEL, id))originalAddDisplay)(self, selector, display);
}

static void configureDisplays(void *context)
{
    (void)context;
    @autoreleasepool {
        id server = ((id (*)(id, SEL))objc_msgSend)((id)objc_lookUpClass("CAWindowServer"),
            sel_registerName("serverIfRunning"));
        NSArray *displays = ((id (*)(id, SEL))objc_msgSend)(server, sel_registerName("displays"));
        for (id display in displays) {
            ((void (*)(id, SEL, BOOL))objc_msgSend)(display,
                sel_registerName("setAllowsDisplayCompositing:"), NO);
        }
    }
}

static void installComposition(void)
{
    if (originalDisplayComposition) return;
    // The virtual framebuffer consumes one surface composed by the render server.
    Class display = objc_lookUpClass("CAWindowServerDisplay");
    Class server = objc_lookUpClass("CAWindowServer");
    Method composition = class_getInstanceMethod(display, sel_registerName("setAllowsDisplayCompositing:"));
    Method add = class_getInstanceMethod(server, sel_registerName("addDisplay:"));
    if (!signature(composition, 'v', 1, "B") || !signature(add, 'v', 1, "@") ||
        !signature(class_getClassMethod(server, sel_registerName("serverIfRunning")), '@', 0, "") ||
        !signature(class_getInstanceMethod(server, sel_registerName("displays")), '@', 0, "")) return;
    unsigned expected = 0;
    if (!__atomic_compare_exchange_n(&compositionInstalling, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    originalDisplayComposition = method_getImplementation(composition);
    originalAddDisplay = method_getImplementation(add);
    method_setImplementation(composition, (IMP)displayComposition);
    method_setImplementation(add, (IMP)addDisplay);
    dispatch_async_f(dispatch_get_main_queue(), NULL, configureDisplays);
}

static id batteryUpdate(id self, SEL selector, id update, id item)
{
    id result = ((id (*)(id, SEL, id, id))originalBatteryUpdate)(self, selector, update, item);
    id battery = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("batteryView"));
    ((void (*)(id, SEL, BOOL))objc_msgSend)(battery, sel_registerName("setShowsPercentage:"), YES);
    return result;
}

static unsigned photoInstallState;
static IMP originalPhotoTiling, originalPhotoUpdate;

static void photoTiling(id self, SEL selector, BOOL enabled)
{
    (void)enabled;
    ((void (*)(id, SEL, BOOL))originalPhotoTiling)(self, selector, NO);
}

static char photoRefreshKey;

static id photoObject(id object, const char *selector)
{
    return ((id (*)(id, SEL))objc_msgSend)(object, sel_registerName(selector));
}

static BOOL photoActive(id controller)
{
    return ((BOOL (*)(id, SEL))objc_msgSend)(controller, sel_registerName("isActive")) &&
        photoObject(photoObject(controller, "view"), "window") != nil;
}

static void photoUpdate(id self, SEL selector)
{
    if (((BOOL (*)(id, SEL))objc_msgSend)(self, sel_registerName("canUseFullSizeTiledLayer"))) {
        ((void (*)(id, SEL, BOOL))originalPhotoTiling)(self, sel_registerName("setCanUseFullSizeTiledLayer:"), NO);
        ((void (*)(id, SEL))objc_msgSend)(self, sel_registerName("_invalidateImage"));
    }
    ((void (*)(id, SEL))originalPhotoUpdate)(self, selector);
    id asset = photoObject(self, "asset");
    if (!asset || !photoActive(self)) {
        objc_setAssociatedObject(self, &photoRefreshKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        return;
    }
    id requester = photoObject(self, "_imageRequester");
    if (photoObject(requester, "image") || photoObject(requester, "error")) return;
    NSArray *previous = objc_getAssociatedObject(self, &photoRefreshKey);
    if (previous.firstObject == asset) return;
    NSArray *ticket = @[asset];
    objc_setAssociatedObject(self, &photoRefreshKey, ticket, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (objc_getAssociatedObject(self, &photoRefreshKey) != ticket ||
            photoObject(self, "asset") != asset || !photoActive(self)) return;
        id pending = photoObject(self, "_imageRequester");
        if (photoObject(pending, "image") || photoObject(pending, "error")) return;
        ((void (*)(id, SEL))objc_msgSend)(self, sel_registerName("_invalidateImage"));
        photoUpdate(self, selector);
    });
}

static void installPhotoRendering(void)
{
    if (strcmp(getprogname(), "MobileSlideShow")) return;
    unsigned expected = 0;
    if (!__atomic_compare_exchange_n(&photoInstallState, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    // PhotoKit supplies decoded images for the single-surface display backend.
    Class controller = objc_lookUpClass("PUImageTileViewController");
    Method method = class_getInstanceMethod(controller, sel_registerName("setCanUseFullSizeTiledLayer:"));
    Method update = class_getInstanceMethod(controller, sel_registerName("_updateIfNeeded"));
    if (!signature(method, 'v', 1, "B") || !signature(update, 'v', 0, "") ||
        !signature(class_getInstanceMethod(controller, sel_registerName("canUseFullSizeTiledLayer")), 'B', 0, "") ||
        !signature(class_getInstanceMethod(controller, sel_registerName("_invalidateImage")), 'v', 0, "") ||
        !signature(class_getInstanceMethod(controller, sel_registerName("isActive")), 'B', 0, "") ||
        !signature(class_getInstanceMethod(controller, sel_registerName("asset")), '@', 0, "") ||
        !signature(class_getInstanceMethod(controller, sel_registerName("_imageRequester")), '@', 0, "") ||
        !signature(class_getInstanceMethod(controller, sel_registerName("view")), '@', 0, "")) {
        __atomic_store_n(&photoInstallState, 0u, __ATOMIC_RELEASE);
        return;
    }
    originalPhotoTiling = method_setImplementation(method, (IMP)photoTiling);
    originalPhotoUpdate = method_setImplementation(update, (IMP)photoUpdate);
    __atomic_store_n(&photoInstallState, 2u, __ATOMIC_RELEASE);
}

static void install(void *context)
{
    (void)context;
    installPhysicalIdlePolicy();
    installWallpaperColor();
    installPhotoRendering();
    installComposition();
    __atomic_store_n(&queued, false, __ATOMIC_RELEASE);
    installNativeScreen();
    installDictation();
    if (installed) return;
    Class item = objc_lookUpClass("_UIStatusBarBatteryItem"), view = objc_lookUpClass("_UIBatteryView");
    Method update = class_getInstanceMethod(item, sel_registerName("applyUpdate:toDisplayItem:"));
    if (!signature(update, '@', 2, "@@") ||
        !signature(class_getInstanceMethod(item, sel_registerName("batteryView")), '@', 0, "") ||
        !signature(class_getInstanceMethod(view, sel_registerName("setShowsPercentage:")), 'v', 1, "B")) return;
    originalBatteryUpdate = method_setImplementation(update, (IMP)batteryUpdate);
    installed = true;
}

static void imageAdded(const struct mach_header *header, intptr_t slide)
{
    (void)header; (void)slide;
    installNativeScreen();
    installPhysicalIdlePolicy();
    installWallpaperColor();
    installPhotoRendering();
    installComposition();
    bool expected = false;
    if (__atomic_compare_exchange_n(&queued, &expected, true, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        dispatch_async_f(dispatch_get_main_queue(), NULL, install);
}

// The board has a physical display. Keep native timeout/client requests and
// select physical idle behavior independently of its virtual AMFI identity.
struct NativeIdleFlag {const char *className;const char *selector;IMP original;unsigned reported;};
static struct NativeIdleFlag nativeIdleFlags[] = {
    {"SBIdleTimerDefaults","disableAutoDim",NULL,0},
    {"SBIdleTimerGlobalStateMonitor","isAutoDimDisabled",NULL,0},
    {"SBIdleTimerGlobalStateMonitor","dontDimOrLockOnAC",NULL,0},
    {"SBIdleTimerGlobalStateMonitor","dontLockEver",NULL,0},
};
static IMP originalIdleUpdate;
static bool cellularServiceDisabled;
static unsigned cellularIdleUpdates;
static BOOL physicalIdleUpdate(id self, SEL command, NSString *reason)
{
    // CommCenter is absent in the board's Wi-Fi-only boot profile. Its retry
    // notification otherwise resets the native attention timer every second.
    // Retain the first state update and all real input/policy transitions.
    if (cellularServiceDisabled && [reason isEqualToString:@"TelephonyManager:UpdateSB"] &&
        cellularIdleUpdates++) {
        if (cellularIdleUpdates == 2)
            NSLog(@"[MarbleIdle] suppressed repeated disabled-cellular idle refresh");
        // The caller resets the timer when this method reports no update.
        // Acknowledge the handled notification to retain the running deadline.
        return YES;
    }
    return ((BOOL (*)(id, SEL, id))originalIdleUpdate)(self, command, reason);
}
static BOOL physicalIdleDisableFlag(id self,SEL command)
{
    for(unsigned i=0;i<sizeof(nativeIdleFlags)/sizeof(nativeIdleFlags[0]);++i) {
        struct NativeIdleFlag *flag=&nativeIdleFlags[i];
        if(command!=sel_registerName(flag->selector))continue;
        if(!__atomic_exchange_n(&flag->reported,1u,__ATOMIC_ACQ_REL)) {
            const BOOL original=flag->original?((BOOL (*)(id,SEL))flag->original)(self,command):NO;
            NSLog(@"[MarbleIdle] %s original=%d physical=0",flag->selector,original);
        }
        break;
    }
    return NO;
}
static void installPhysicalIdlePolicy(void)
{
    if(strcmp(getprogname(),"SpringBoard"))return;
    if (!originalIdleUpdate && cellularServiceDisabled) {
        Method method = class_getInstanceMethod(objc_lookUpClass("SBIdleTimerGlobalCoordinator"),
            sel_registerName("_updateIdleTimerForReason:"));
        if (signature(method, 'B', 1, "@") || signature(method, 'c', 1, "@"))
            originalIdleUpdate = method_setImplementation(method, (IMP)physicalIdleUpdate);
    }
    for(unsigned i=0;i<sizeof(nativeIdleFlags)/sizeof(nativeIdleFlags[0]);++i) {
        struct NativeIdleFlag *flag=&nativeIdleFlags[i];
        if(flag->original)continue;
        Method method=class_getInstanceMethod(objc_lookUpClass(flag->className),sel_registerName(flag->selector));
        if(signature(method,'B',0,"") || signature(method,'c',0,""))
            flag->original=method_setImplementation(method,(IMP)physicalIdleDisableFlag);
    }
}

static void restoreNativeIdlePolicy(void)
{
    if (strcmp(getprogname(), "SpringBoard")) return;
    char bootargs[4096] = {};
    size_t bootargsSize = sizeof(bootargs) - 1;
    if (!sysctlbyname("kern.bootargs", bootargs, &bootargsSize, NULL, 0)) {
        char *disabled = strstr(bootargs, "sheng-disable-jobs=");
        if (disabled) {
            char *end = strchr(disabled, ' ');
            if (end) *end = 0;
            cellularServiceDisabled = strstr(disabled, "com.apple.CommCenter") != NULL;
        }
    }
    @autoreleasepool {
        NSUserDefaults *defaults = [[NSUserDefaults standardUserDefaults] retain];
        if ([defaults integerForKey:@"MarbleNativeIdlePolicyVersion"] < 2) {
            // The bring-up Data seed's --no-auto-dim option persisted these
            // developer switches. Keep the native user's auto-lock timeout;
            // remove the seed override so SpringBoard owns dim/lock/sleep.
            NSArray<NSString *> *keys = @[@"SBDisableAutoDim", @"SBDontDimOrLockOnAC", @"SBDisableIdleSleep"];
            NSMutableDictionary *before = [NSMutableDictionary dictionary];
            for (NSString *key in keys) {
                before[key] = [defaults objectForKey:key] ?: @"unset";
                [defaults setBool:NO forKey:key];
                CFPreferencesSetValue((CFStringRef)key, kCFBooleanFalse,
                    CFSTR("com.apple.springboard"), kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
            }
            [defaults setInteger:2 forKey:@"MarbleNativeIdlePolicyVersion"];
            CFPreferencesSynchronize(CFSTR("com.apple.springboard"),
                kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
            [defaults synchronize];
            NSLog(@"[MarbleIdle] native idle policy migration: %@", before);
        }
        [defaults release];
    }
}

#if defined(MARBLE_SYSTEM26)
#include "MarbleMotionUI.inc"
#endif
__attribute__((constructor)) static void initialize(void)
{
#if defined(MARBLE_SYSTEM26)
    installMotionUI();
#endif
    restoreNativeIdlePolicy();
    installPhysicalIdlePolicy();
    installAssertionCapture();
    installWallpaperColor();
    installComposition();
    installPhotoRendering();
    if (!strcmp(getprogname(), "PosterBoard")) installFileProtection();
    // Use UIKit's official Dynamic Island provider at the panel's native bounds.
    installNativeScreen();
    _dyld_register_func_for_add_image(imageAdded);
}
