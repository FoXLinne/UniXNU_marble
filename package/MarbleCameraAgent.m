// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "MarbleCameraSource.h"
#import "MarbleCameraABI.h"
#import <IOKit/IOKitLib.h>
#import <os/log.h>
#import <AVFoundation/AVFoundation.h>
#include <unistd.h>
#include <string.h>

@interface CMIOExtensionProvider : NSObject
+ (void)startServiceWithProvider:(CMIOExtensionProvider *)provider;
@end
@interface MarbleTransport : NSObject <MarbleCaptureTransport>
- (unsigned)available;
@end
@implementation MarbleTransport {
    io_connect_t _port;
    dispatch_queue_t _queue;
    dispatch_source_t _timer;
    mach_vm_address_t _pixels;
    mach_vm_size_t _capacity;
    unsigned _slot;
    uint64_t _last,_pts;
}
- (instancetype)init {
    if(!(self=[super init]))return nil;
    io_service_t service=IOServiceGetMatchingService(MACH_PORT_NULL,IOServiceNameMatching(MARBLE_CAMERA_IO_NAME));
    if(!service){os_log_error(OS_LOG_DEFAULT,"Marble camera resource unavailable");return nil;}
    kern_return_t rc=IOServiceOpen(service,mach_task_self(),MarbleCaptureType,&_port);
    IOObjectRelease(service);
    if(rc){os_log_error(OS_LOG_DEFAULT,"Marble camera open failed %x",rc);return nil;}
    _queue=dispatch_queue_create("org.unixnu.marble.camera.frames",DISPATCH_QUEUE_SERIAL);
    _slot=4;
    return self;
}
- (void)recordEvent:(enum MarbleCameraEvent)event {
    uint64_t code=event;
    if(_port && code<MarbleCameraEventCount)
        IOConnectCallScalarMethod(_port,MarbleCaptureEvent,&code,1,NULL,NULL);
}
- (unsigned)available {
    uint64_t mask=0;uint32_t count=1;
    return !IOConnectCallScalarMethod(_port,MarbleCaptureMask,NULL,0,&mask,&count) &&
        count==1 && mask<16 ? (unsigned)mask : 0;
}
- (void)next:(MarbleDeliver)deliver {
    if(!_timer || _slot>=4)return;
    uint64_t v[MarbleFrameWords]={0};uint32_t count=MarbleFrameWords;
    kern_return_t rc=IOConnectCallScalarMethod(_port,MarbleCaptureNext,NULL,0,v,&count);
    if(rc==kIOReturnNotReady || rc==kIOReturnBusy)return;
    if(rc || count!=MarbleFrameWords || !marbleFrameValid(_slot,v,_capacity,_last,_pts)){
        [self recordEvent:MarbleTransportFailed];
        os_log_error(OS_LOG_DEFAULT,"Marble camera invalid frame, result %x",rc);
        dispatch_source_cancel(_timer);
        IOConnectCallScalarMethod(_port,MarbleCaptureStop,NULL,0,NULL,NULL);
        return;
    }
    uint64_t duration=_pts && v[1]-_pts<=1000000000 ? v[1]-_pts : 33333333;
    _last=v[0];_pts=v[1];
    MarbleExposure e={_slot,(unsigned)v[2],(unsigned)v[3],(unsigned)v[4],v[0],v[1],
                      duration,(const uint8_t *)(uintptr_t)_pixels,v[5],1,0};
    deliver(&e);
}
- (BOOL)openLens:(unsigned)slot deliver:(MarbleDeliver)deliver error:(NSError **)error {
    if(slot>=4 || !deliver)return NO;
    @synchronized(self){
        if(_timer || _slot!=4 || !_port)return NO;
        uint64_t input=slot;
        kern_return_t rc=IOConnectCallScalarMethod(_port,MarbleCaptureStart,&input,1,NULL,NULL);
        if(!rc){
            rc=IOConnectMapMemory64(_port,MarbleCapturePixels,mach_task_self(),&_pixels,&_capacity,
                                    kIOMapAnywhere|kIOMapReadOnly);
            if(rc)IOConnectCallScalarMethod(_port,MarbleCaptureStop,NULL,0,NULL,NULL);
        }
        if(rc){
            if(error)*error=[NSError errorWithDomain:NSMachErrorDomain code:rc userInfo:nil];
            return NO;
        }
        _slot=slot;_last=_pts=0;
        _timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,_queue);
        __weak MarbleTransport *weak=self;
        dispatch_source_set_event_handler(_timer,^{@autoreleasepool{[weak next:deliver];}});
        dispatch_source_set_timer(_timer,DISPATCH_TIME_NOW,NSEC_PER_SEC/30,NSEC_PER_MSEC);
        dispatch_activate(_timer);
        return YES;
    }
}
- (BOOL)closeLens:(unsigned)slot error:(NSError **)error {
    @synchronized(self){
        if(!_timer || slot!=_slot)return NO;
        dispatch_source_cancel(_timer);
        dispatch_sync(_queue,^{});
        _timer=nil;_slot=4;
        kern_return_t rc=IOConnectCallScalarMethod(_port,MarbleCaptureStop,NULL,0,NULL,NULL);
        kern_return_t unmap=IOConnectUnmapMemory64(_port,MarbleCapturePixels,mach_task_self(),_pixels);
        _pixels=_capacity=0;
        if(rc || unmap){
            IOServiceClose(_port);_port=0;
            if(error)*error=[NSError errorWithDomain:NSMachErrorDomain code:rc?rc:unmap userInfo:nil];
            os_log_error(OS_LOG_DEFAULT,"Marble camera transport closed after stop failure");
        }
        return YES;
    }
}
- (void)dealloc {
    if(_timer)[self closeLens:_slot error:NULL];
    if(_port)IOServiceClose(_port);
}
@end

static MarbleCameraProvider *currentProvider;
// RAM diagnostics only. No AVCaptureSession, device input, permission request
// or frame access. The exit status is collected by the existing boot observer.
static int inventory(void){
    sleep(45);
    NSArray *names=@[@"Marble Wide",@"Marble Front",@"Marble Ultra Wide",@"Marble Macro"];
    unsigned result=0x80;
    @autoreleasepool {
        NSArray *types=@[AVCaptureDeviceTypeBuiltInWideAngleCamera,
                         AVCaptureDeviceTypeBuiltInUltraWideCamera,AVCaptureDeviceTypeExternal];
        AVCaptureDeviceDiscoverySession *query=[AVCaptureDeviceDiscoverySession
            discoverySessionWithDeviceTypes:types mediaType:AVMediaTypeVideo
            position:AVCaptureDevicePositionUnspecified];
        // Give asynchronous extension discovery a chance to complete.
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:3]];
        NSArray *devices=query.devices;
        for(AVCaptureDevice *d in devices){
            if(!d.connected || !d.formats.count)continue;
            result|=0x40;
            NSUInteger n=[names indexOfObject:d.localizedName];
            for(unsigned i=0;i<4;i++){
                NSString *uuid=[NSString stringWithFormat:@"392da493-fc62-4999-9711-4459a984be9%u",i];
                if([d.uniqueID.lowercaseString containsString:uuid]){n=i;break;}
            }
            if(n==NSNotFound)continue;
            result|=1u<<n;
            if(n==0 && d.position==AVCaptureDevicePositionBack)result|=0x10;
            if(n==1 && d.position==AVCaptureDevicePositionFront)result|=0x20;
        }
    }
    return (int)result;
}
int main(int argc,const char *argv[]){
    if(argc==2 && !strcmp(argv[1],"--inventory"))return inventory();
    if(argc!=1)return 64;
    @autoreleasepool {
        MarbleTransport *transport=[MarbleTransport new];
        if(!transport)return 69;
        unsigned mask=[transport available];
        if(!mask)return 71;
        currentProvider=[[MarbleCameraProvider alloc] initWithTransport:transport verifiedMask:mask];
        if(!currentProvider)return 70;
        [CMIOExtensionProvider startServiceWithProvider:currentProvider.provider];
        [transport recordEvent:MarbleProviderReady];
        os_log_info(OS_LOG_DEFAULT,"Marble camera provider started, mask %u",mask);
    }
    dispatch_main();
}
