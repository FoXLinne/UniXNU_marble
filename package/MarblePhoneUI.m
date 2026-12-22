// SPDX-License-Identifier: MIT
// Single-surface composition for the board display backend.
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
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

static void imageAdded(const struct mach_header *header, intptr_t slide)
{
    (void)header;
    (void)slide;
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
    purgeStaleIconCacheOnce();
    installComposition();
    _dyld_register_func_for_add_image(imageAdded);
}
