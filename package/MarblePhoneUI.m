// SPDX-License-Identifier: MIT
// Single-surface composition for the board display backend.
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static IMP originalDisplayComposition, originalAddDisplay;
static unsigned compositionInstalling;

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

// QuartzCore iOS 27.3.1 (24C101): enable CAEnableFramebufferCompression in
// backboardd so CA::OGL::MetalContext::get_surface skips AGX hardware
// tile-store rotation (bit 0x400 / setRotation:) and landscape apps render via
// standard GPU shader rotation (matching iOS 18.7.11 22H384 behavior).
static bool hwRotDisabled;
static void installDisableHardwareSurfaceRotation(const struct mach_header *header, intptr_t slide)
{
    if (__atomic_load_n(&hwRotDisabled, __ATOMIC_ACQUIRE)) return;
    if (!header || header->magic != MH_MAGIC_64) return;
    if (strcmp(getprogname(), "backboardd") != 0) return;
    static const uint8_t kQuartzCoreUUID[16] = {
        0xf4, 0x90, 0xad, 0x80, 0x44, 0x16, 0x30, 0xa1,
        0xb0, 0x81, 0xd7, 0xcd, 0x13, 0x86, 0xac, 0x61
    };
    const struct mach_header_64 *mh = (const struct mach_header_64 *)header;
    const uint8_t *cmd = (const uint8_t *)(mh + 1);
    bool matched = false;
    for (uint32_t i = 0; i < mh->ncmds; ++i) {
        const struct load_command *lc = (const struct load_command *)cmd;
        if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(struct uuid_command)) {
            const struct uuid_command *uc = (const struct uuid_command *)lc;
            if (memcmp(uc->uuid, kQuartzCoreUUID, 16) == 0) matched = true;
            break;
        }
        if (lc->cmdsize == 0) break;
        cmd += lc->cmdsize;
    }
    if (!matched) return;
    const uint32_t *helper = (const uint32_t *)((uintptr_t)0x18438890cULL + (uintptr_t)slide);
    const uint32_t *callSite = (const uint32_t *)((uintptr_t)0x18438a5dcULL + (uintptr_t)slide);
    if (helper[0] != 0x90335e48u || helper[1] != 0xf943ed08u ||
        helper[7] != 0x395f8129u || helper[8] != 0x0a280128u ||
        *callSite != 0x97fff8ccu) return;
    volatile uint8_t *fbcFlag = (volatile uint8_t *)((uintptr_t)0x1eaf507e0ULL + (uintptr_t)slide);
    volatile int64_t *fbcOnce = (volatile int64_t *)((uintptr_t)0x1eaf507d8ULL + (uintptr_t)slide);
    __atomic_store_n(fbcFlag, (uint8_t)1u, __ATOMIC_RELEASE);
    __atomic_store_n(fbcOnce, (int64_t)-1LL, __ATOMIC_RELEASE);
    __atomic_store_n(&hwRotDisabled, true, __ATOMIC_RELEASE);
}

// 24C101 checks Campo while constructing the cover sheet, including
// registration of the lock-state observers. Keep that choice local to
// the setter. A global override sends Spotlight gestures to Siri AI.app,
// which is absent on the N104 system volume.
static bool wantsCornerPocket;
static _Thread_local unsigned coverSheetDepth;
static IMP originalWorkspaceEnabled, originalLockEnvironment;

static BOOL coverSheetWorkspace(id object, SEL selector)
{
    return coverSheetDepth || ((BOOL (*)(id, SEL))originalWorkspaceEnabled)(object, selector);
}

static BOOL coverSheetGrabber(id object, SEL selector)
{
    (void)object;
    (void)selector;
    return YES;
}

static void setLockEnvironment(id object, SEL selector, id environment)
{
    ++coverSheetDepth;
    @try {
        ((void (*)(id, SEL, id))originalLockEnvironment)(object, selector, environment);
    } @finally {
        --coverSheetDepth;
    }
}

static void installCornerPocket(void)
{
    if (!wantsCornerPocket) return;
    Class workspace = objc_lookUpClass("SBAssistantIslandWorkspace");
    Class manager = objc_lookUpClass("SBCoverSheetPresentationManager");
    Class grabber = objc_lookUpClass("SBCoverSheetGrabberManager");
    if (!workspace || !manager || !grabber) return;
    Method enabled = class_getClassMethod(workspace, sel_registerName("isEnabled"));
    Method setter = class_getInstanceMethod(manager, sel_registerName("setLockScreenEnvironment:"));
    Method campo = class_getClassMethod(grabber, sel_registerName("_isCampoEnabled"));
    if (!signature(enabled, 'B', 0, "") || !signature(setter, 'v', 1, "@") ||
        !signature(campo, 'B', 0, "")) return;
    wantsCornerPocket = false;
    originalWorkspaceEnabled = method_getImplementation(enabled);
    originalLockEnvironment = method_getImplementation(setter);
    method_setImplementation(enabled, (IMP)coverSheetWorkspace);
    method_setImplementation(campo, (IMP)coverSheetGrabber);
    method_setImplementation(setter, (IMP)setLockEnvironment);
}

#ifdef MARBLE_DISPLAY_RADIUS
// 24C101 also derives corners from SBHDisplayCornerMetricsForScreenType.
// Its four CGFloat results are used independently of the product ADT.
typedef struct { double a, b, c, d; } MarbleCorners;
static IMP screenRadius, unscaledRadius;
static SEL isEmbedded;
static unsigned installedRadii;

static double deviceRadius(id screen, SEL selector)
{
    if (((BOOL (*)(id, SEL))objc_msgSend)(screen, isEmbedded))
        return MARBLE_DISPLAY_RADIUS;
    IMP original = selector == sel_registerName("_displayCornerRadius") ? screenRadius : unscaledRadius;
    return ((double (*)(id, SEL))original)(screen, selector);
}

static MarbleCorners displayCorners(id object, SEL selector)
{
    (void)object;
    (void)selector;
    const double radius = MARBLE_DISPLAY_RADIUS;
    return (MarbleCorners){radius, radius, radius, radius};
}

// 24C101 introduced a full-width masked backdrop behind live activities.
// On marble its falloff renders as a solid rectangle. Leave the system's
// element sizing, clipping, sensor cover and touch targets untouched.
static void omitApertureBackdrop(id object, SEL selector)
{
    (void)object;
    (void)selector;
}

static void installApertureBackdropPolicy(void)
{
    if (!objc_lookUpClass("SBSystemApertureBackgroundBlurView")) return;
    Class controller = objc_lookUpClass("SBSystemApertureViewController");
    if (!controller) return;
    Method configure = class_getInstanceMethod(controller, sel_registerName("_configureVariableBlur"));
    if (!signature(configure, 'v', 0, "")) return;
    method_setImplementation(configure, (IMP)omitApertureBackdrop);
    installedRadii |= 8;
}

static void installDisplayRadii(void)
{
    if (installedRadii == 15) return;
    if (!(installedRadii & 1)) {
        Class screen = objc_lookUpClass("UIScreen");
        if (screen) {
            isEmbedded = sel_registerName("_isEmbeddedScreen");
            Method scaled = class_getInstanceMethod(screen, sel_registerName("_displayCornerRadius"));
            Method raw = class_getInstanceMethod(screen, sel_registerName("_displayCornerRadiusIgnoringZoom"));
            if (class_getInstanceMethod(screen, isEmbedded) && signature(scaled, 'd', 0, "") &&
                signature(raw, 'd', 0, "")) {
                screenRadius = method_getImplementation(scaled);
                unscaledRadius = method_getImplementation(raw);
                method_setImplementation(scaled, (IMP)deviceRadius);
                method_setImplementation(raw, (IMP)deviceRadius);
                installedRadii |= 1;
            }
        }
    }
    if (strcmp(getprogname(), "SpringBoard")) { installedRadii |= 14; return; }
    if (!(installedRadii & 8)) installApertureBackdropPolicy();
    static const char *const targets[][2] = {
        {"SBFluidSwitcherViewController", "displayCornerRadii"},
        {"SBDeviceApplicationSceneViewController", "_displayCornerRadii"},
    };
    for (unsigned i = 0; i < 2; ++i) {
        unsigned bit = 2u << i;
        if (installedRadii & bit) continue;
        Class cls = objc_lookUpClass(targets[i][0]);
        if (!cls) continue;
        Method method = class_getInstanceMethod(cls, sel_registerName(targets[i][1]));
        if (!signature(method, '{', 0, "")) continue;
        char *type = method_copyReturnType(method);
        const char *fields = type ? strchr(type, '=') : NULL;
        bool matches = fields && !strcmp(fields, "=dddd}");
        free(type);
        if (!matches) continue;
        method_setImplementation(method, (IMP)displayCorners);
        installedRadii |= bit;
    }
}
#endif

static void imageAdded(const struct mach_header *header, intptr_t slide)
{
#ifdef MARBLE_DISPLAY_RADIUS
    installDisplayRadii();
#endif
    installCornerPocket();
    installDisableHardwareSurfaceRotation(header, slide);
    installComposition();
}

static void clearDirContents(NSFileManager *fm, NSString *dir, unsigned long *removed, unsigned long *failed)
{
    BOOL isDir = NO;
    if (![fm fileExistsAtPath:dir isDirectory:&isDir] || !isDir) return;
    NSArray<NSString *> *items = [fm contentsOfDirectoryAtPath:dir error:nil];
    for (NSString *name in items) {
        NSString *path = [dir stringByAppendingPathComponent:name];
        if ([fm removeItemAtPath:path error:nil]) {
            (*removed)++;
        } else {
            (*failed)++;
        }
    }
}

static void purgeStaleIconCacheOnce(void)
{
    const char *prog = getprogname();
    if (!prog) return;
    if (strcmp(prog, "SpringBoard") != 0 &&
        strcmp(prog, "lsd") != 0 &&
        strcmp(prog, "iconservicesagent") != 0) return;
    const char *stampDir = "/private/var/mobile/Library/Caches/org.unixnu.metal";
    const char *stampPath = "/private/var/mobile/Library/Caches/org.unixnu.metal/.iconscache-purged-v117";
    (void)mkdir(stampDir, 0755);
    int fd = open(stampPath, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return;
    unsigned long removed = 0;
    unsigned long failed = 0;
    @autoreleasepool {
        NSFileManager *fm = [NSFileManager defaultManager];
        NSArray<NSString *> *dirs = @[
            @"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache",
            @"/private/var/mobile/Library/Caches/com.apple.IconsCache",
            @"/private/var/mobile/Library/Caches/com.apple.SpringBoard/IconCache",
        ];
        for (NSString *dir in dirs) {
            clearDirContents(fm, dir, &removed, &failed);
        }
    }
    char buf[160];
    int n = snprintf(buf, sizeof(buf), "proc=%s removed=%lu failed=%lu\n", prog, removed, failed);
    if (n > 0) (void)write(fd, buf, (size_t)n);
    close(fd);
}

__attribute__((constructor)) static void initialize(void)
{
    const char *flags = getenv("FEATUREFLAGS_ENABLED");
    wantsCornerPocket = flags && !strcmp(getprogname(), "SpringBoard") &&
        strstr(flags, "SpringBoard/CornerPocket") && strstr(flags, "IntelligenceFlow/Campo");
#ifdef MARBLE_DISPLAY_RADIUS
    installDisplayRadii();
#endif
    installCornerPocket();
    purgeStaleIconCacheOnce();
    installComposition();
    _dyld_register_func_for_add_image(imageAdded);
}
