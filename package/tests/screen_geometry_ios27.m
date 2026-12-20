// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#include <CoreGraphics/CGGeometry.h>
#include <assert.h>
#include <math.h>
#include "MarbleScreenGeometry.h"
#include "MarbleScreenGeometryProfile.h"
#import <objc/runtime.h>
#include <string.h>
@class TestPanelDisplay;
static Class testLookup(const char *name) {
    return objc_lookUpClass(strcmp(name, "CADisplay") ? name : "TestPanelDisplay");
}
#define objc_lookUpClass testLookup
#include "../MarbleScreenGeometry.m"
#undef objc_lookUpClass

@interface UIScreen : NSObject {
@public
    NSInteger _screenType;
    CGFloat _pointsPerInch, _nativePointsPerMillimeter;
    NSUInteger densityQueries;
}
@property BOOL embedded;
@property CGRect nativeBounds, bounds;
@property CGFloat scale, nativeScale;
- (BOOL)_isEmbeddedScreen;
- (NSInteger)_screenType;
- (void)_ensureComputedMainScreenDPI;
- (CGFloat)_nativePointsPerMillimeter;
- (id)_exclusionArea;
- (MarbleEdgeInsets)_displayPeripheryInsets;
- (CGFloat)_displayCornerRadius;
- (CGFloat)_displayCornerRadiusIgnoringZoom;
@end
@implementation UIScreen
- (id)init {
    if ((self = [super init])) {
        _screenType = -1; self.embedded = YES;
        self.nativeBounds = CGRectMake(0, 0, 1080, 2400);
        self.scale = MARBLE_UI_DISPLAY_SCALE; self.nativeScale = 3.0;
    }
    return self;
}
- (BOOL)_isEmbeddedScreen { return self.embedded; }
- (NSInteger)_screenType { return _screenType; }
- (void)_ensureComputedMainScreenDPI { ++densityQueries; }
- (CGFloat)_nativePointsPerMillimeter { [self _ensureComputedMainScreenDPI]; return _nativePointsPerMillimeter; }
- (MarbleEdgeInsets)_displayPeripheryInsets { return (MarbleEdgeInsets){43,1,34,2}; }
- (id)_exclusionArea { return [NSNull null]; }
- (CGFloat)_displayCornerRadius { return 62; }
- (CGFloat)_displayCornerRadiusIgnoringZoom { return 62; }
@end

@interface UISDisplaySingleRectShape : NSObject
@property CGRect rect;
+ (UISDisplaySingleRectShape *)sb_thisDeviceDisplayShape;
- (id)initWithRect:(CGRect)rect;
@end
@implementation UISDisplaySingleRectShape
+ (UISDisplaySingleRectShape *)sb_thisDeviceDisplayShape { return [[[self alloc] initWithRect:CGRectMake(0, 0, 125, 37)] autorelease]; }
- (id)initWithRect:(CGRect)rect { if ((self = [super init])) self.rect = rect; return self; }
@end

@interface SBUISystemApertureLayoutMetrics : NSObject
+ (CGSize)_deviceNativeScreenSizeInPoints;
- (CGSize)sensorRegionSize;
- (CGRect)interSensorRegionInWindowSpace;
- (CGFloat)_minimumScreenEdgeInset;
@end
@implementation SBUISystemApertureLayoutMetrics
+ (CGSize)_deviceNativeScreenSizeInPoints { return CGSizeMake(402, 874); }
- (CGSize)sensorRegionSize { return CGSizeMake(125, 37); }
- (CGRect)interSensorRegionInWindowSpace { return CGRectMake(210, 11, 9, 37); }
- (CGFloat)_minimumScreenEdgeInset { return 11; }
@end

@interface TestPanelDisplay : NSObject
@property NSUInteger width, height, pointScale;
+ (instancetype)mainDisplay;
- (instancetype)currentMode;
@end
@implementation TestPanelDisplay
+ (instancetype)mainDisplay { static TestPanelDisplay *panel; if (!panel) panel = [self new]; return panel; }
- (instancetype)currentMode { return self; }
@end
@interface DBSDisplayZoomMode : NSObject
@property CGSize size;
- (id)initWithDisplayZoomOption:(NSUInteger)option localizedName:(NSString *)name size:(CGSize)size;
@end
@implementation DBSDisplayZoomMode
- (id)initWithDisplayZoomOption:(NSUInteger)option localizedName:(NSString *)name size:(CGSize)size {
    (void)option; (void)name;
    if ((self = [super init])) self.size = size;
    return self;
}
@end
@interface TestKeyboardWindow : NSObject
@property (assign) UIScreen *screen;
@property CGRect bounds;
@end
@implementation TestKeyboardWindow
@end

@interface UIKBBackdropView : NSObject
@property (assign) TestKeyboardWindow *window;
@property CGRect bounds;
@property CGFloat bottom, observedRadius;
@property _Bool observedDevice;
@end
@implementation UIKBBackdropView
- (CGRect)convertRect:(CGRect)rect toView:(id)window {
    assert(window == self.window);
    rect.origin.y = self.bottom - rect.size.height;
    return rect;
}
- (void)_updateCornerRadiiIfNecessaryWithTopRadius:(CGFloat)radius useDeviceCorners:(_Bool)device {
    self.observedDevice = device;
    self.observedRadius = radius;
}
@end

static void checkBackdrop(UIScreen *panel) {
    TestKeyboardWindow *win = [TestKeyboardWindow new];
    UIKBBackdropView *view = [UIKBBackdropView new];
    win.screen = panel;
    win.bounds = panel.bounds = CGRectMake(0, 0, 360, 800);
    view.window = win;
    view.bounds = CGRectMake(0, 0, 360, 329);
    view.bottom = 800;
    for (int i = 0; i < 7; i++) {
        view.bottom = i == 1 ? 710 : 800;
        view.bounds = CGRectMake(0, 0, i == 2 ? 270 : 360, i == 3 ? 45 : 329);
        panel.embedded = i != 4;
        view.window = i == 5 ? nil : win;
        CGFloat radius = i == 6 ? 37 : 27;
        [view _updateCornerRadiiIfNecessaryWithTopRadius:radius useDeviceCorners:1];
        assert(view.observedDevice == (i != 0) && view.observedRadius == radius);
    }
    [view _updateCornerRadiiIfNecessaryWithTopRadius:27 useDeviceCorners:0];
    assert(!view.observedDevice);
    [view release]; [win release];
}

static void checkCanvas(UIScreen *panel, NSUInteger width, NSUInteger height, BOOL landscape) {
    TestPanelDisplay *d = [TestPanelDisplay mainDisplay];
    d.width = landscape ? height : width;
    d.height = landscape ? width : height;
    d.pointScale = 3;
    panel.bounds = CGRectMake(0, 0, d.width / 3., d.height / 3.);
    panel.nativeBounds = CGRectMake(0, 0, d.width, d.height);
    assert([panel _screenType] == (width < 1050 ? 12 : 11));
    CGFloat scale = 3240.0 / width;
    assert(fabs([panel _displayCornerRadius] * scale - 70) < 0.001);
    assert(fabs([panel _displayCornerRadiusIgnoringZoom] * 3 - 70) < 0.001);
    CGRect cutout = [(UISDisplaySingleRectShape *)[panel _exclusionArea] rect];
    assert(fabs(CGRectGetMidX(cutout) * scale - 540) < 0.001);
    assert(fabs(cutout.size.width * scale - 288) < 0.001);
    assert(fabs(CGRectGetMaxY(cutout) * 7200.0 / height - 102) < 0.001);
    SBUISystemApertureLayoutMetrics *m = [SBUISystemApertureLayoutMetrics new];
    CGFloat yScale = 7200.0 / height;
    assert(fabs([m _minimumScreenEdgeInset] * yScale - 18) < 0.001);
    assert(CGSizeEqualToSize([m sensorRegionSize], cutout.size));
    assert(cutout.size.width > 3 * cutout.size.height);
    CGRect slot = [m interSensorRegionInWindowSpace];
    assert(!CGRectIsEmpty(slot) && CGRectContainsRect(cutout, slot));
    assert(CGRectGetMinX(slot) * scale > 540 + 28);
    MarbleEdgeInsets edges = [panel _displayPeripheryInsets];
    assert(fabs(edges.top * yScale - 120) < 0.001);
    assert(edges.left == 1 && edges.bottom == 34 && edges.right == 2);
    [m release];
}
int main(void) {
    @autoreleasepool {
        marble_screen_geometry_install();
        marble_screen_geometry_install();
        assert(marble_screen_geometry_state == 2);
        UIScreen *panel = [UIScreen new];
        assert(fabs([panel _displayCornerRadius] * 3 - 70) < 0.001);
        checkBackdrop(panel);
        for (NSUInteger i = 0; i < 3; ++i) {
            DBSDisplayZoomMode *mode = [[DBSDisplayZoomMode alloc] initWithDisplayZoomOption:i
                localizedName:@"test" size:CGSizeMake(800, 600)];
            CGSize expected[] = {{1080,2400},{972,2160},{800,600}};
            assert(CGSizeEqualToSize(mode.size, expected[i]));
            if (i < 2) {
                assert(mode.size.width * 20 == mode.size.height * 9);
                checkCanvas(panel, mode.size.width, mode.size.height, NO);
                checkCanvas(panel, mode.size.width, mode.size.height, YES);
            }
            [mode release];
        }
        checkCanvas(panel, 1125, 2436, NO);
        checkCanvas(panel, 960, 2079, NO);
        panel.embedded = NO;
        assert([panel _displayCornerRadius] == 62 && [panel _displayCornerRadiusIgnoringZoom] == 62);
        assert([panel _exclusionArea] == [NSNull null]);
        assert([panel _displayPeripheryInsets].top == 43);
        [panel release];
        puts("PASS docked and floating keyboard, standard, zoom, legacy, rotation, radius, horizontal island, off-center indicator, insets and external-screen fallback");
    }
}
