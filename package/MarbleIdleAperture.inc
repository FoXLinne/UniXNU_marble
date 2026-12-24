// Keep a passive, non-key backing below SpringBoard's live activity window.
// UIKit is looked up at runtime because the Metal plugin also loads in daemons.
#import <UIKit/UIKit.h>
#import <QuartzCore/CALayer.h>

static UIWindow *marbleIdleWindow;
static bool marbleIdleScheduled;

static void refreshIdleAperture(void)
{
    Class appClass = objc_lookUpClass("UIApplication");
    Class windowClass = objc_lookUpClass("UIWindow");
    Class sceneClass = objc_lookUpClass("UIWindowScene");
    if (!appClass || !windowClass || !sceneClass) return;
    UIApplication *app = ((id (*)(id,SEL))objc_msgSend)((id)appClass, sel_registerName("sharedApplication"));
    UIWindowScene *selected = nil;
    NSInteger priority = -1;
    CGFloat level = 999;
    for (UIScene *candidate in app.connectedScenes) {
        if (![candidate isKindOfClass:sceneClass] ||
            candidate.activationState == UISceneActivationStateUnattached) continue;
        UIWindowScene *scene = (UIWindowScene *)candidate;
        UIScreen *screen = scene.screen;
        if (![screen respondsToSelector:sel_registerName("_isEmbeddedScreen")] ||
            !((BOOL (*)(id,SEL))objc_msgSend)(screen, sel_registerName("_isEmbeddedScreen"))) continue;
        NSInteger rank = scene.activationState == UISceneActivationStateForegroundActive ? 1 : 0;
        CGFloat sceneLevel = 999;
        for (UIWindow *window in scene.windows) {
            if (window == marbleIdleWindow) continue;
            NSString *name = NSStringFromClass(object_getClass(window));
            if ([name containsString:@"Aperture"]) {
                rank = 4;
                sceneLevel = window.windowLevel - 1;
                break;
            }
            if ([name containsString:@"StatusBar"]) {
                rank = 3;
                sceneLevel = window.windowLevel - 1;
            }
        }
        if (rank > priority || (rank == priority && scene == marbleIdleWindow.windowScene)) {
            priority = rank;
            selected = scene;
            level = sceneLevel;
        }
    }
    if (!selected) return;
    id<UICoordinateSpace> fixed = selected.screen.fixedCoordinateSpace;
    CGRect capsule = CGRectMake((fixed.bounds.size.width - MARBLE_APERTURE_IDLE_WIDTH) * 0.5,
        MARBLE_APERTURE_EDGE_INSET, MARBLE_APERTURE_IDLE_WIDTH, MARBLE_APERTURE_HEIGHT);
    CGRect target = [selected.effectiveGeometry.coordinateSpace convertRect:capsule fromCoordinateSpace:fixed];
    if (!__builtin_isfinite(target.origin.x) || !__builtin_isfinite(target.origin.y) ||
        !__builtin_isfinite(target.size.width) || !__builtin_isfinite(target.size.height) ||
        target.size.width <= 0 || target.size.height <= 0) return;
    // Keep the backing in panel coordinates. UIKit may publish multiple scene
    // geometry notifications during a single rotation.
    void (^place)(void) = ^{
        if (marbleIdleWindow.windowScene != selected) {
            marbleIdleWindow.hidden = YES;
            [marbleIdleWindow release];
            marbleIdleWindow = [(UIWindow *)[windowClass alloc] initWithWindowScene:selected];
            marbleIdleWindow.userInteractionEnabled = NO;
            marbleIdleWindow.accessibilityElementsHidden = YES;
            marbleIdleWindow.opaque = NO;
            marbleIdleWindow.clipsToBounds = YES;
            Class color = objc_lookUpClass("UIColor");
            marbleIdleWindow.backgroundColor = ((id (*)(id,SEL))objc_msgSend)((id)color, sel_registerName("blackColor"));
        }
        if (marbleIdleWindow.windowLevel != level) marbleIdleWindow.windowLevel = level;
        CGRect frame = marbleIdleWindow.frame;
        if (frame.origin.x != target.origin.x || frame.origin.y != target.origin.y ||
            frame.size.width != target.size.width || frame.size.height != target.size.height)
            marbleIdleWindow.frame = target;
        CGFloat radius = MARBLE_APERTURE_HEIGHT * 0.5;
        if (marbleIdleWindow.layer.cornerRadius != radius) marbleIdleWindow.layer.cornerRadius = radius;
        if (marbleIdleWindow.hidden) marbleIdleWindow.hidden = NO;
    };
    ((void (*)(id, SEL, void (^)(void)))objc_msgSend)((id)windowClass,
        sel_registerName("performWithoutAnimation:"), place);
}

static void scheduleIdleAperture(void)
{
    if (marbleIdleScheduled) return;
    marbleIdleScheduled = true;
    dispatch_async(dispatch_get_main_queue(), ^{
        refreshIdleAperture();
        marbleIdleScheduled = false;
    });
}

static void installIdleAperture(void)
{
    if (strcmp(getprogname(), "SpringBoard") != 0) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        for (NSString *name in @[@"UIApplicationDidFinishLaunchingNotification",
                                 @"UISceneDidActivateNotification", @"UISceneDidDisconnectNotification",
                                 @"UIWindowDidBecomeVisibleNotification", @"UIWindowDidBecomeHiddenNotification",
                                 @"UIApplicationDidChangeStatusBarOrientationNotification",
                                 @"UIWindowSceneDidUpdateCoordinateSpaceNotification"]) {
            [center addObserverForName:name object:nil queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification *note) {
                    if (note.object != marbleIdleWindow) scheduleIdleAperture();
                }];
        }
        scheduleIdleAperture();
    });
}
