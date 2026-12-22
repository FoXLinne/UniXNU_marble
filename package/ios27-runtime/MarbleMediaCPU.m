// SPDX-License-Identifier: BSD-2-Clause-Patent
// Loaded in mediaanalysisd. The SM7475 has no Apple Neural Engine, and
// the 24C101 scene request batch uses unavailable Metal slice kernels.
#import <Vision/Vision.h>
#import <CoreML/CoreML.h>
#import <objc/runtime.h>

typedef BOOL (*PerformRequests)(id, SEL, NSArray<VNRequest *> *, NSError **);
static PerformRequests originalPerform;

static BOOL performOnCPU(id handler, SEL selector, NSArray<VNRequest *> *requests, NSError **error)
{
    for (VNRequest *request in requests) {
        NSDictionary *stages = [request supportedComputeStageDevicesAndReturnError:NULL];
        for (VNComputeStage stage in stages) {
            for (id device in stages[stage]) {
                if ([device isKindOfClass:MLCPUComputeDevice.class]) {
                    [request setComputeDevice:device forComputeStage:stage];
                    break;
                }
            }
        }
    }
    return originalPerform(handler, selector, requests, error);
}

__attribute__((constructor)) static void installMediaCPU(void)
{
    Method perform = class_getInstanceMethod(VNImageRequestHandler.class, @selector(performRequests:error:));
    originalPerform = (PerformRequests)method_getImplementation(perform);
    method_setImplementation(perform, (IMP)performOnCPU);
}
