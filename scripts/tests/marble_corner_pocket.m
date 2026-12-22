// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#include <assert.h>
#include <objc/runtime.h>
@interface SBAssistantIslandWorkspace : NSObject
+ (BOOL)isEnabled;
@end
@implementation SBAssistantIslandWorkspace
+ (BOOL)isEnabled { return NO; }
@end
@interface SBCoverSheetGrabberManager : NSObject
+ (BOOL)_isCampoEnabled;
@end
@implementation SBCoverSheetGrabberManager
+ (BOOL)_isCampoEnabled {return NO;}
@end
@interface SBCoverSheetPresentationManager : NSObject
- (void)setLockScreenEnvironment:(id)obj;
@end
@implementation SBCoverSheetPresentationManager
- (void)setLockScreenEnvironment:(id)obj {
 assert([SBAssistantIslandWorkspace isEnabled]);
 if (!obj) @throw [NSException exceptionWithName:@"test" reason:nil userInfo:nil];
}
@end
#include "MarblePhoneUI.m"
int main(void) {
 @autoreleasepool {
  wantsCornerPocket = true;
  installCornerPocket();
  assert([SBCoverSheetGrabberManager _isCampoEnabled]);
  assert(![SBAssistantIslandWorkspace isEnabled]);
  id obj=[SBCoverSheetPresentationManager new];
  [obj setLockScreenEnvironment:obj];
  assert(![SBAssistantIslandWorkspace isEnabled]);
  @try { [obj setLockScreenEnvironment:nil]; } @catch(NSException *e) {}
  assert(![SBAssistantIslandWorkspace isEnabled]);
  puts("PASS: scoped cover sheet selection and unwind");
 }
}
