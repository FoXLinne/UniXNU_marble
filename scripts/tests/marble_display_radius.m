// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#include <assert.h>
#include <math.h>
typedef struct { double tl, tr, bl, br; } TestRadii;
typedef CGPoint TestPoint;
typedef CGSize TestSize;
typedef CGRect TestRect;
typedef struct { double top, leading, bottom, trailing; } TestInsets;
@interface UISDisplaySingleRectShape : NSObject
@property(nonatomic) TestRect rect;
- (instancetype)initWithRect:(TestRect)rect;
@end
@implementation UISDisplaySingleRectShape
- (instancetype)initWithRect:(TestRect)rect {
    if ((self = [super init])) _rect = rect;
    return self;
}
@end
@interface TestDisplayConfig : NSObject
@property(nonatomic) BOOL mainDisplay;
@property(nonatomic) TestRect bounds;
@end
@implementation TestDisplayConfig
- (BOOL)isMainDisplay { return _mainDisplay; }
@end
@interface _UIDisplayInfoProvider : NSObject
@property(nonatomic, retain) TestDisplayConfig *displayConfiguration;
@end
@implementation _UIDisplayInfoProvider
- (id)exclusionArea { return [[[UISDisplaySingleRectShape alloc] initWithRect:(TestRect){{134, 11}, {125, 37}}] autorelease]; }
@end
@interface UIScreen : NSObject
@property(nonatomic) BOOL embedded;
@end
@implementation UIScreen
- (BOOL)_isEmbeddedScreen { return _embedded; }
- (double)_displayCornerRadius { return 55; }
- (double)_displayCornerRadiusIgnoringZoom { return 56; }
- (TestRect)_referenceBounds { return (TestRect){{0, 0}, {393, 852}}; }
- (id)_exclusionArea { return [[[UISDisplaySingleRectShape alloc] initWithRect:(TestRect){{134, 11}, {125, 37}}] autorelease]; }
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
@interface SBSystemApertureSettings : NSObject
@end
@implementation SBSystemApertureSettings
- (BOOL)backgroundBlurEnabled { return YES; }
@end
@interface SBSystemApertureViewController : NSObject
@property(nonatomic) BOOL blurViewConfigured;
@end
@implementation SBSystemApertureViewController
- (void)_configureVariableBlur { self.blurViewConfigured = YES; }
@end
@interface SBUISystemApertureLayoutMetrics : NSObject
@end
@implementation SBUISystemApertureLayoutMetrics
- (TestSize)sensorRegionSize { return (TestSize){125.0, 36.6667}; }
- (double)_minimumScreenEdgeInset { return 11.3333; }
@end
@interface TestStatusBar : NSObject
@property(nonatomic) TestRect bounds;
@property(nonatomic) long orientation;
@end
@implementation TestStatusBar
@end
@interface STUIStatusBarVisualProvider_DynamicSplit : NSObject
@property(nonatomic, retain) TestStatusBar *statusBar;
@end
@implementation STUIStatusBarVisualProvider_DynamicSplit
+ (double)height { return 53.6667; }
- (TestInsets)additionalEdgeInsetAdjustments { return (TestInsets){9, 8, 7, 6}; }
@end
@interface STUIStatusBarVisualProvider_DynamicSplitSmallIsland : STUIStatusBarVisualProvider_DynamicSplit
@end
@implementation STUIStatusBarVisualProvider_DynamicSplitSmallIsland
- (TestInsets)additionalEdgeInsetAdjustments { return (TestInsets){-0.3333, 0, 0, 0.6667}; }
@end
@interface STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland : STUIStatusBarVisualProvider_DynamicSplit
@end
@implementation STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland
- (TestInsets)additionalEdgeInsetAdjustments { return (TestInsets){-0.3333, 0, 0, 0.3333}; }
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
        TestRect extHole = [[screen _exclusionArea] rect];
        assert(extHole.origin.x == 134 && extHole.origin.y == 11 && extHole.size.width == 125 && extHole.size.height == 37);
        screen.embedded = YES;
        assert([screen _displayCornerRadius] == 25.5 && [screen _displayCornerRadiusIgnoringZoom] == 25.5);
        double expectedW = 284.0 / 3.0, expectedH = 110.0 / 3.0, expectedX = (393.0 - expectedW) * 0.5;
        TestRect hole = [[screen _exclusionArea] rect];
        assert(fabs(hole.origin.x - expectedX) < 1e-6 && fabs(hole.origin.y - 4.0) < 1e-6);
        assert(fabs(hole.size.width - expectedW) < 1e-6 && fabs(hole.size.height - expectedH) < 1e-6);
        _UIDisplayInfoProvider *info = [_UIDisplayInfoProvider new];
        TestDisplayConfig *cfg = [TestDisplayConfig new];
        cfg.bounds = (TestRect){{0, 0}, {393, 852}};
        info.displayConfiguration = cfg;
        TestRect extInfoHole = [[info exclusionArea] rect];
        assert(extInfoHole.size.width == 125);
        cfg.mainDisplay = YES;
        TestRect infoHole = [[info exclusionArea] rect];
        assert(fabs(infoHole.origin.x - expectedX) < 1e-6 && fabs(infoHole.size.width - expectedW) < 1e-6);
        TestRadii a = [[SBFluidSwitcherViewController new] displayCornerRadii];
        TestRadii b = [[SBDeviceApplicationSceneViewController new] _displayCornerRadii];
        assert(a.tl == 25.5 && a.tr == 25.5 && a.bl == 25.5 && a.br == 25.5);
        assert(!memcmp(&a, &b, sizeof(a)));
        assert(installedRadii == 255);
        SBSystemApertureViewController *island = [SBSystemApertureViewController new];
        [island _configureVariableBlur];
        assert(island.blurViewConfigured);
        assert(![[SBSystemApertureSettings new] backgroundBlurEnabled]);
        SBUISystemApertureLayoutMetrics *metrics = [SBUISystemApertureLayoutMetrics new];
        TestSize s = [metrics sensorRegionSize];
        assert(fabs(s.width - expectedW) < 1e-6 && fabs(s.height - expectedH) < 1e-6);
        assert([metrics _minimumScreenEdgeInset] == 4.0);
        assert(fabs([STUIStatusBarVisualProvider_DynamicSplit height] - (expectedH + 8.0)) < 1e-6);
        TestStatusBar *bar = [TestStatusBar new];
        bar.bounds = (TestRect){{0, 0}, {393, 45}};
        bar.orientation = 1;
        STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland *provider = [STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland new];
        provider.statusBar = bar;
        TestInsets extra = [provider additionalEdgeInsetAdjustments];
        assert(fabs(extra.top - 3.0) < 1e-6 && fabs(extra.leading - 3.0) < 1e-6 && extra.bottom == 0.0 && fabs(extra.trailing - 2.0) < 1e-6);
        bar.bounds = (TestRect){{0, 0}, {852, 45}};
        bar.orientation = 3;
        TestInsets landExtra = [provider additionalEdgeInsetAdjustments];
        assert(fabs(landExtra.top + 0.3333) < 1e-6 && landExtra.leading == 0 && landExtra.bottom == 0 && fabs(landExtra.trailing - 0.3333) < 1e-6);
        puts("PASS: preserve variable blur view and disable backdrop via settings");
        puts("PASS: 24C101 short island (284x110 px), displayInfo exclusionArea, and MediumSmallIsland insets");
        puts("PASS: embedded display, external display, switcher and launch radii");
    }
}
