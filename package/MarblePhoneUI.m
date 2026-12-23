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
typedef struct { double width, height; } MarbleSize;
typedef struct { double x, y, width, height; } MarbleRect;
typedef struct { double top, leading, bottom, trailing; } MarbleInsets;
static IMP screenRadius, unscaledRadius, screenExclusionArea, displayInfoExclusionArea;
static IMP statusBarExtraInsets[3];
static SEL isEmbedded;
static unsigned installedRadii;

// marble 1080x2400 panel metrics mapped onto the 393x852 @ 3x logical canvas:
//   - physical punch-hole spans y ~ 8.5..25.5 pt (center ~ 17.0 pt)
//   - outer panel radius = 70 px -> 25.5 pt
//   - edge inset 4.0 pt encloses the hole cleanly with 21.5 pt concentric corners
//   - 284x110 px (94.67x36.67 pt) matches 24C101's short Dynamic Island and
//     selects STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland
//   - rounded_corner_content_padding = 47 px -> 17.10 pt (17.0 pt)
#define MARBLE_APERTURE_EDGE_INSET 4.0
#define MARBLE_APERTURE_HEIGHT (110.0 / 3.0)
#define MARBLE_APERTURE_IDLE_WIDTH (284.0 / 3.0)
#define MARBLE_STATUS_BAR_HEIGHT (MARBLE_APERTURE_HEIGHT + MARBLE_APERTURE_EDGE_INSET * 2.0)
#define MARBLE_STATUS_BAR_EDGE_PADDING 17.0

static bool structReturnMatches(Method method, const char *expected)
{
    if (!signature(method, '{', 0, "")) return false;
    char *type = method_copyReturnType(method);
    const char *fields = type ? strchr(type, '=') : NULL;
    bool matches = fields && !strcmp(fields, expected);
    free(type);
    return matches;
}

static bool statusBarIsPortrait(id provider)
{
    SEL statusBarSel = sel_registerName("statusBar");
    if (!class_getInstanceMethod(object_getClass(provider), statusBarSel)) return true;
    id statusBar = ((id (*)(id, SEL))objc_msgSend)(provider, statusBarSel);
    if (!statusBar) return true;
    Class cls = object_getClass(statusBar);
    Method orientMethod = class_getInstanceMethod(cls, sel_registerName("orientation"));
    if (signature(orientMethod, 'q', 0, "")) {
        long orient = ((long (*)(id, SEL))objc_msgSend)(statusBar, sel_registerName("orientation"));
        if (orient != 0) return orient == 1 || orient == 2;
    }
    Method boundsMethod = class_getInstanceMethod(cls, sel_registerName("bounds"));
    if (structReturnMatches(boundsMethod, "={CGPoint=dd}{CGSize=dd}}")) {
        MarbleRect bounds = ((MarbleRect (*)(id, SEL))objc_msgSend)(statusBar, sel_registerName("bounds"));
        if (bounds.width > 0.0) return bounds.width <= 500.0;
    }
    return true;
}

static id makeMarbleExclusionShape(double width)
{
    Class shapeClass = objc_lookUpClass("UISDisplaySingleRectShape");
    Method initRect = shapeClass ? class_getInstanceMethod(shapeClass, sel_registerName("initWithRect:")) : NULL;
    if (!shapeClass || !initRect) return nil;
    if (width <= 0.0) width = 393.0;
    MarbleRect hole = {
        (width - MARBLE_APERTURE_IDLE_WIDTH) * 0.5,
        MARBLE_APERTURE_EDGE_INSET,
        MARBLE_APERTURE_IDLE_WIDTH,
        MARBLE_APERTURE_HEIGHT
    };
    id obj = ((id (*)(id, SEL))objc_msgSend)((id)shapeClass, sel_registerName("alloc"));
    obj = ((id (*)(id, SEL, MarbleRect))objc_msgSend)(obj, sel_registerName("initWithRect:"), hole);
    return obj ? [obj autorelease] : nil;
}

static double deviceRadius(id screen, SEL selector)
{
    if (((BOOL (*)(id, SEL))objc_msgSend)(screen, isEmbedded))
        return MARBLE_DISPLAY_RADIUS;
    IMP original = selector == sel_registerName("_displayCornerRadius") ? screenRadius : unscaledRadius;
    return ((double (*)(id, SEL))original)(screen, selector);
}

static id deviceExclusionArea(id screen, SEL selector)
{
    if (((BOOL (*)(id, SEL))objc_msgSend)(screen, isEmbedded)) {
        double width = 393.0;
        Method refBounds = class_getInstanceMethod(object_getClass(screen), sel_registerName("_referenceBounds"));
        if (!structReturnMatches(refBounds, "={CGPoint=dd}{CGSize=dd}}"))
            refBounds = class_getInstanceMethod(object_getClass(screen), sel_registerName("bounds"));
        if (structReturnMatches(refBounds, "={CGPoint=dd}{CGSize=dd}}")) {
            MarbleRect b = ((MarbleRect (*)(id, SEL))objc_msgSend)(screen, method_getName(refBounds));
            double shortSide = (b.width > 0.0 && b.height > 0.0) ? (b.width < b.height ? b.width : b.height) : b.width;
            if (shortSide > 0.0) width = shortSide;
        }
        id shape = makeMarbleExclusionShape(width);
        if (shape) return shape;
    }
    return ((id (*)(id, SEL))screenExclusionArea)(screen, selector);
}

static id displayInfoExclusion(id provider, SEL selector)
{
    SEL configSel = sel_registerName("displayConfiguration");
    if (class_getInstanceMethod(object_getClass(provider), configSel)) {
        id config = ((id (*)(id, SEL))objc_msgSend)(provider, configSel);
        if (config) {
            SEL mainSel = sel_registerName("isMainDisplay");
            Method isMain = class_getInstanceMethod(object_getClass(config), mainSel);
            if (signature(isMain, 'B', 0, "") && ((BOOL (*)(id, SEL))objc_msgSend)(config, mainSel)) {
                double width = 393.0;
                Method boundsMethod = class_getInstanceMethod(object_getClass(config), sel_registerName("bounds"));
                if (structReturnMatches(boundsMethod, "={CGPoint=dd}{CGSize=dd}}")) {
                    MarbleRect b = ((MarbleRect (*)(id, SEL))objc_msgSend)(config, sel_registerName("bounds"));
                    double shortSide = (b.width > 0.0 && b.height > 0.0) ? (b.width < b.height ? b.width : b.height) : b.width;
                    if (shortSide > 0.0) width = shortSide;
                }
                id shape = makeMarbleExclusionShape(width);
                if (shape) return shape;
            }
        }
    }
    return ((id (*)(id, SEL))displayInfoExclusionArea)(provider, selector);
}

static MarbleCorners displayCorners(id object, SEL selector)
{
    (void)object;
    (void)selector;
    const double radius = MARBLE_DISPLAY_RADIUS;
    return (MarbleCorners){radius, radius, radius, radius};
}

// Keep SBSystemApertureViewController._configureVariableBlur intact so
// variableBlurView exists and blurFrame animations settle immediately.
// Disable the full-width backdrop through SBSystemApertureSettings instead.
static BOOL disableApertureBackgroundBlur(id object, SEL selector)
{
    (void)object;
    (void)selector;
    return NO;
}

static MarbleSize marbleSensorRegionSize(id object, SEL selector)
{
    (void)object;
    (void)selector;
    return (MarbleSize){MARBLE_APERTURE_IDLE_WIDTH, MARBLE_APERTURE_HEIGHT};
}

static double marbleMinimumScreenEdgeInset(id object, SEL selector)
{
    (void)object;
    (void)selector;
    return MARBLE_APERTURE_EDGE_INSET;
}

static double marbleStatusBarHeight(id object, SEL selector)
{
    (void)object;
    (void)selector;
    return MARBLE_STATUS_BAR_HEIGHT;
}

// STUIStatusBarVisualProvider_DynamicSplit.setupInContainerView: calls
// edgeInsets directly (bypassing objc_msgSend), while edgeInsets itself
// queries additionalEdgeInsetAdjustments via objc_msgSend. With 25.5 pt
// corner radius, topDelta = floor((25.5 - 55) * 3 / 10) / 3 = -3.0 pt,
// so adding {3, 3, 0, 2} yields exact {0, 17, 0, 17} pt insets.
static MarbleInsets marbleStatusBarExtraInsetsFor(id object, SEL selector, unsigned slot)
{
    if (!statusBarIsPortrait(object) && statusBarExtraInsets[slot])
        return ((MarbleInsets (*)(id, SEL))statusBarExtraInsets[slot])(object, selector);
    double topDelta = __builtin_floor((MARBLE_DISPLAY_RADIUS - 55.0) * 3.0 / 10.0) / 3.0;
    return (MarbleInsets){
        -topDelta,
        MARBLE_STATUS_BAR_EDGE_PADDING - (17.0 + topDelta),
        0.0,
        MARBLE_STATUS_BAR_EDGE_PADDING - (18.0 + topDelta)
    };
}

static MarbleInsets marbleStatusBarExtraBase(id o, SEL s) { return marbleStatusBarExtraInsetsFor(o, s, 0); }
static MarbleInsets marbleStatusBarExtraSmall(id o, SEL s) { return marbleStatusBarExtraInsetsFor(o, s, 1); }
static MarbleInsets marbleStatusBarExtraMediumSmall(id o, SEL s) { return marbleStatusBarExtraInsetsFor(o, s, 2); }

static void installAperturePolicy(void)
{
    if (!(installedRadii & 8)) {
        Class settings = objc_lookUpClass("SBSystemApertureSettings");
        Method blur = settings ? class_getInstanceMethod(settings, sel_registerName("backgroundBlurEnabled")) : NULL;
        if (signature(blur, 'B', 0, "")) {
            method_setImplementation(blur, (IMP)disableApertureBackgroundBlur);
            installedRadii |= 8;
        }
    }
    if (!(installedRadii & 16)) {
        Class metrics = objc_lookUpClass("SBUISystemApertureLayoutMetrics");
        Method size = metrics ? class_getInstanceMethod(metrics, sel_registerName("sensorRegionSize")) : NULL;
        Method inset = metrics ? class_getInstanceMethod(metrics, sel_registerName("_minimumScreenEdgeInset")) : NULL;
        if (structReturnMatches(size, "=dd}") && signature(inset, 'd', 0, "")) {
            method_setImplementation(size, (IMP)marbleSensorRegionSize);
            method_setImplementation(inset, (IMP)marbleMinimumScreenEdgeInset);
            installedRadii |= 16;
        }
    }
}

static void installStatusBarPolicy(void)
{
    if (installedRadii & 32) return;
    static const char *const names[3] = {
        "STUIStatusBarVisualProvider_DynamicSplit",
        "STUIStatusBarVisualProvider_DynamicSplitSmallIsland",
        "STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland",
    };
    static const IMP hooks[3] = {
        (IMP)marbleStatusBarExtraBase,
        (IMP)marbleStatusBarExtraSmall,
        (IMP)marbleStatusBarExtraMediumSmall,
    };
    Class base = objc_lookUpClass(names[0]);
    if (!base) return;
    Method height = class_getClassMethod(base, sel_registerName("height"));
    if (!signature(height, 'd', 0, "")) return;
    method_setImplementation(height, (IMP)marbleStatusBarHeight);
    for (unsigned i = 0; i < 3; ++i) {
        Class cls = objc_lookUpClass(names[i]);
        if (!cls) continue;
        Method extra = class_getInstanceMethod(cls, sel_registerName("additionalEdgeInsetAdjustments"));
        if (!structReturnMatches(extra, "=dddd}")) continue;
        IMP current = method_getImplementation(extra);
        if (current != hooks[i])
            statusBarExtraInsets[i] = current;
        method_setImplementation(extra, hooks[i]);
    }
    installedRadii |= 32;
}

static void installDisplayRadii(void)
{
    if (installedRadii == 255) return;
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
    if (!(installedRadii & 64)) {
        Class screen = objc_lookUpClass("UIScreen");
        Method excl = screen ? class_getInstanceMethod(screen, sel_registerName("_exclusionArea")) : NULL;
        if (screen && class_getInstanceMethod(screen, isEmbedded) &&
            objc_lookUpClass("UISDisplaySingleRectShape") && signature(excl, '@', 0, "")) {
            if (method_getImplementation(excl) != (IMP)deviceExclusionArea)
                screenExclusionArea = method_getImplementation(excl);
            method_setImplementation(excl, (IMP)deviceExclusionArea);
            installedRadii |= 64;
        }
    }
    if (!(installedRadii & 128)) {
        Class info = objc_lookUpClass("_UIDisplayInfoProvider");
        Method excl = info ? class_getInstanceMethod(info, sel_registerName("exclusionArea")) : NULL;
        if (info && objc_lookUpClass("UISDisplaySingleRectShape") && signature(excl, '@', 0, "")) {
            if (method_getImplementation(excl) != (IMP)displayInfoExclusion)
                displayInfoExclusionArea = method_getImplementation(excl);
            method_setImplementation(excl, (IMP)displayInfoExclusion);
            installedRadii |= 128;
        }
    }
    installStatusBarPolicy();
    if (strcmp(getprogname(), "SpringBoard")) { installedRadii |= 30; return; }
    installAperturePolicy();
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
        if (!structReturnMatches(method, "=dddd}")) continue;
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
