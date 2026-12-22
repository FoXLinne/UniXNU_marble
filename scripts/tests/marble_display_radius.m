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
#define MARBLE_DISPLAY_RADIUS 33
#include "MarblePhoneUI.m"
int main(void) {
    @autoreleasepool {
        setprogname("SpringBoard");
        installedRadii &= 1;
        installDisplayRadii();
        UIScreen *screen = [UIScreen new];
        assert([screen _displayCornerRadius] == 55 && [screen _displayCornerRadiusIgnoringZoom] == 56);
        screen.embedded = YES;
        assert([screen _displayCornerRadius] == 33 && [screen _displayCornerRadiusIgnoringZoom] == 33);
        TestRadii a = [[SBFluidSwitcherViewController new] displayCornerRadii];
        TestRadii b = [[SBDeviceApplicationSceneViewController new] _displayCornerRadii];
        assert(a.tl == 33 && a.tr == 33 && a.bl == 33 && a.br == 33);
        assert(!memcmp(&a, &b, sizeof(a)));
        puts("PASS: embedded display, external display, switcher and launch radii");
    }
}
