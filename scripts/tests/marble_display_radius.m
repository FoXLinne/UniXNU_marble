// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#include <assert.h>
typedef struct { double tl, tr, bl, br; } TestRadii;
@interface UIScreen : NSObject
@property(nonatomic) BOOL embedded;
@end
@implementation UIScreen
- (BOOL)_isEmbeddedScreen { return _embedded; }
- (double)_displayCornerRadius { return 55; }
- (double)_displayCornerRadiusIgnoringZoom { return 56; }
@end
@interface SBFluidSwitcherViewController : NSObject
@end
@implementation SBFluidSwitcherViewController
- (TestRadii)displayCornerRadii { return (TestRadii){55,55,55,55}; }
@end
@interface SBDeviceApplicationSceneViewController : NSObject
@end
@implementation SBDeviceApplicationSceneViewController
- (TestRadii)_displayCornerRadii { return (TestRadii){55,55,55,55}; }
@end
@interface SBSystemApertureBackgroundBlurView : NSObject
@end
@implementation SBSystemApertureBackgroundBlurView
@end
@interface SBSystemApertureViewController : NSObject
@property(nonatomic) BOOL backdropCreated;
@end
@implementation SBSystemApertureViewController
- (void)_configureVariableBlur { self.backdropCreated = YES; }
@end
#define MARBLE_DISPLAY_RADIUS 25.5
#include "MarblePhoneUI.m"
int main(void) {
    @autoreleasepool {
        setprogname("SpringBoard");
        installedRadii &= 1;
        installDisplayRadii();
        UIScreen *screen = [UIScreen new];
        assert([screen _displayCornerRadius] == 55 && [screen _displayCornerRadiusIgnoringZoom] == 56);
        screen.embedded = YES;
        assert([screen _displayCornerRadius] == 25.5 && [screen _displayCornerRadiusIgnoringZoom] == 25.5);
        TestRadii a = [[SBFluidSwitcherViewController new] displayCornerRadii];
        TestRadii b = [[SBDeviceApplicationSceneViewController new] _displayCornerRadii];
        assert(a.tl == 25.5 && a.tr == 25.5 && a.bl == 25.5 && a.br == 25.5);
        assert(!memcmp(&a, &b, sizeof(a)));
        assert(installedRadii == 15);
        SBSystemApertureViewController *island = [SBSystemApertureViewController new];
        [island _configureVariableBlur];
        assert(!island.backdropCreated);
        puts("PASS: omit the 24C101 full-width aperture backdrop");
        puts("PASS: embedded display, external display, switcher and launch radii");
    }
}
