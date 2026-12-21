// SPDX-License-Identifier: BSD-2-Clause-Patent
// The 24B119 CoreMediaIO binaries and iPhoneOS SDK export these classes,
// but the iPhoneOS SDK does not ship their Objective-C headers.
#import "MarbleCameraSource.h"
#import <AVFoundation/AVFoundation.h>
extern NSString *const CMIOExtensionPropertyStreamActiveFormatIndex;
extern NSString *const CMIOExtensionPropertyStreamFrameDuration;
extern NSString *const CMIOExtensionPropertyStreamPosition;
extern NSString *const CMIOExtensionPropertyDeviceTransportType;
extern NSString *const CMIOExtensionPropertyDeviceCanBeDefaultInputDevice;
@interface CMIOExtensionPropertyState : NSObject
+ (instancetype)propertyStateWithValue:(id)value;
@end
@interface CMIOExtensionClient : NSObject
- (NSInteger)authorizationStatusForMediaType:(uint32_t)mediaType;
@end
@interface CMIOExtensionStreamProperties : NSObject
+ (instancetype)streamPropertiesWithDictionary:(NSDictionary *)dict;
- (void)setPropertyState:(CMIOExtensionPropertyState *)state forProperty:(NSString *)property;
@property(atomic,strong) NSNumber *activeFormatIndex;
@property(atomic,strong) NSDictionary *frameDuration;
@end
@interface CMIOExtensionStreamFormat : NSObject
+ (instancetype)streamFormatWithFormatDescription:(CMFormatDescriptionRef)desc
        maxFrameDuration:(CMTime)maximum minFrameDuration:(CMTime)minimum
        validFrameDurations:(NSArray *)durations;
@end
@interface CMIOExtensionStream : NSObject
@property(atomic,readonly) NSArray *streamingClients;
+ (instancetype)streamWithLocalizedName:(NSString *)name streamID:(NSUUID *)uuid
        direction:(NSInteger)direction clockType:(NSInteger)clockType source:(id)source;
- (void)sendSampleBuffer:(CMSampleBufferRef)sample discontinuity:(NSUInteger)flags
        hostTimeInNanoseconds:(uint64_t)pts;
@end

@interface MarbleCameraSource ()
@property(nonatomic) BOOL bound;
@end
@implementation MarbleCameraSource {
    unsigned _slot;
    id<MarbleCaptureTransport> _transport;
    MarbleSamplePool *_pool;
    NSArray *_formats;
    CMTime _duration;
    BOOL _active;
}
- (instancetype)initWithLens:(unsigned)n transport:(id<MarbleCaptureTransport>)transport {
    if(n>=4 || !transport)return nil;
    if(!(self=[super init]))return nil;
    _slot=n;_transport=transport;
    const int widths[]={960,1152,820,800},heights[]={540,648,464,600};
    NSString *names[] = {@"Marble Wide",@"Marble Front",@"Marble Ultra Wide",@"Marble Macro"};
    NSString *identifier=[NSString stringWithFormat:@"368c0c3d-3121-4e11-8507-82e435ce303%u",n];
    _duration=CMTimeMake(1,30);
    CMVideoFormatDescriptionRef desc=NULL;
    if(CMVideoFormatDescriptionCreate(NULL,kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                     widths[n],heights[n],NULL,&desc))return nil;
    CMIOExtensionStreamFormat *format=[CMIOExtensionStreamFormat
        streamFormatWithFormatDescription:desc maxFrameDuration:_duration
        minFrameDuration:_duration validFrameDurations:nil];
    CFRelease(desc);
    if(!format)return nil;
    _formats=@[format];
    _stream=[CMIOExtensionStream streamWithLocalizedName:names[n]
        streamID:[[NSUUID alloc] initWithUUIDString:identifier] direction:0 clockType:0 source:self];
    return _stream?self:nil;
}
- (NSArray *)formats{return _formats;}
- (NSSet *)availableProperties{
    return [NSSet setWithObjects:CMIOExtensionPropertyStreamActiveFormatIndex,
                                CMIOExtensionPropertyStreamFrameDuration,CMIOExtensionPropertyStreamPosition,nil];
}
- (CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet *)requested error:(NSError **)error {
    (void)error;
    [_transport recordEvent:MarbleStreamQueried];
    CMIOExtensionStreamProperties *p=[CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
    // 24B119 CMIOExtensionFigCaptureStreamCreate falls back to a front
    // external port for an absent position. The rear port requires NSNumber 1.
    if([requested containsObject:CMIOExtensionPropertyStreamPosition]){
        NSNumber *position=@(_slot==1 ? AVCaptureDevicePositionFront : AVCaptureDevicePositionBack);
        [p setPropertyState:[CMIOExtensionPropertyState propertyStateWithValue:position]
                forProperty:CMIOExtensionPropertyStreamPosition];
    }
    if([requested containsObject:CMIOExtensionPropertyStreamActiveFormatIndex])p.activeFormatIndex=@0;
    if([requested containsObject:CMIOExtensionPropertyStreamFrameDuration])
        p.frameDuration=CFBridgingRelease(CMTimeCopyAsDictionary(_duration,NULL));
    return p;
}
- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)p error:(NSError **)error {
    if(p.activeFormatIndex.unsignedIntegerValue==0 && (!p.frameDuration ||
       CMTimeCompare(CMTimeMakeFromDictionary((__bridge CFDictionaryRef)p.frameDuration),_duration)==0)){
        [_transport recordEvent:MarbleStreamConfigured];
        return YES;
    }
    [_transport recordEvent:MarbleStreamConfigRejected];
    if(error)*error=[NSError errorWithDomain:NSCocoaErrorDomain code:NSFeatureUnsupportedError userInfo:nil];
    return NO;
}
- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client {
    // The cached getter can still be undetermined. On 24B119 this query
    // checks the CMIO client's audit token with TCC for video.
    BOOL allowed=client && [client respondsToSelector:@selector(authorizationStatusForMediaType:)] &&
        [client authorizationStatusForMediaType:kCMMediaType_Video]==AVAuthorizationStatusAuthorized;
    [_transport recordEvent:allowed?MarbleClientAllowed:MarbleClientDenied];
    return allowed;
}
- (void)deliver:(const MarbleExposure *)e {
    @autoreleasepool {
        // An unattached CMIO stream has no dispatch queue. Do not send a
        // frame until the provider owns it and a client is actually streaming.
        if(!self.bound || !_stream.streamingClients.count)return;
        CMSampleBufferRef s=MarbleSampleCreate(_pool,e);
        if(!s){[_transport recordEvent:MarbleSampleFailed];return;}
        [_stream sendSampleBuffer:s discontinuity:0 hostTimeInNanoseconds:e->pts_ns];
        [_transport recordEvent:MarbleSampleSent];
        CFRelease(s);
    }
}
- (BOOL)startStreamAndReturnError:(NSError **)error {
    @synchronized(self){
        if(!self.bound)return NO;
        if(_active)return YES;
        [_transport recordEvent:MarbleStartRequested];
        _pool=MarbleSamplePoolCreate(_slot);
        if(!_pool)return NO;
        __weak MarbleCameraSource *weak=self;
        _active=[_transport openLens:_slot deliver:^(const MarbleExposure *e){[weak deliver:e];} error:error];
        if(!_active){[_transport recordEvent:MarbleOpenFailed];MarbleSamplePoolDestroy(_pool);_pool=NULL;}
        return _active;
    }
}
- (BOOL)stopStreamAndReturnError:(NSError **)error {
    @synchronized(self){
        if(!_active)return YES;
        [_transport recordEvent:MarbleStopRequested];
        if(![_transport closeLens:_slot error:error])return NO;
        _active=NO;MarbleSamplePoolDestroy(_pool);_pool=NULL;return YES;
    }
}
- (void)dealloc {
    if(_active)[_transport closeLens:_slot error:NULL];
    MarbleSamplePoolDestroy(_pool);
}
@end

extern NSString *const CMIOExtensionPropertyProviderManufacturer;
extern NSString *const CMIOExtensionPropertyDeviceModel;
@interface CMIOExtensionProviderProperties : NSObject
+ (instancetype)providerPropertiesWithDictionary:(NSDictionary *)dict;
@property(atomic,copy) NSString *manufacturer;
@end
@interface CMIOExtensionDeviceProperties : NSObject
+ (instancetype)devicePropertiesWithDictionary:(NSDictionary *)dict;
@property(atomic,copy) NSString *model;
@property(atomic,strong) NSNumber *transportType;
- (void)setPropertyState:(CMIOExtensionPropertyState *)state forProperty:(NSString *)property;
@end
@interface CMIOExtensionDevice : NSObject
+ (instancetype)deviceWithLocalizedName:(NSString *)name deviceID:(NSUUID *)uuid source:(id)source;
- (BOOL)addStream:(CMIOExtensionStream *)stream error:(NSError **)error;
@end
@interface CMIOExtensionProvider : NSObject
+ (instancetype)providerWithSource:(id)source clientQueue:(dispatch_queue_t)queue;
- (BOOL)addDevice:(CMIOExtensionDevice *)device error:(NSError **)error;
@end
@interface MarbleDeviceInfo : NSObject
@property(nonatomic,copy) NSString *model;
@property(nonatomic) BOOL primary;
@property(nonatomic,strong) id<MarbleCaptureTransport> transport;
@end
@implementation MarbleDeviceInfo
- (NSSet *)availableProperties{return [NSSet setWithObjects:CMIOExtensionPropertyDeviceModel,CMIOExtensionPropertyDeviceTransportType,CMIOExtensionPropertyDeviceCanBeDefaultInputDevice,nil];}
- (CMIOExtensionDeviceProperties *)devicePropertiesForProperties:(NSSet *)props error:(NSError **)error {
    (void)error;
    CMIOExtensionDeviceProperties *p=[CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
    [self.transport recordEvent:MarbleDeviceQueried];
    if([props containsObject:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice])
        [p setPropertyState:[CMIOExtensionPropertyState propertyStateWithValue:@(self.primary)]
                forProperty:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice];
    if([props containsObject:CMIOExtensionPropertyDeviceTransportType])p.transportType=@(0x626c746eU); // 'bltn'
    if([props containsObject:CMIOExtensionPropertyDeviceModel])p.model=self.model;
    return p;
}
- (BOOL)setDeviceProperties:(id)props error:(NSError **)error {(void)props;(void)error;return NO;}
@end
@implementation MarbleCameraProvider {
    NSArray *_info;
    id<MarbleCaptureTransport> _transport;
}
- (instancetype)initWithTransport:(id<MarbleCaptureTransport>)t verifiedMask:(unsigned)mask {
    if(!t || !mask || (mask&~15u))return nil;
    if(!(self=[super init]))return nil;
    dispatch_queue_t queue=dispatch_queue_create("org.unixnu.marble.camera.clients",DISPATCH_QUEUE_SERIAL);
    _transport=t;
    _provider=[CMIOExtensionProvider providerWithSource:self clientQueue:queue];
    if(!_provider)return nil;
    NSMutableArray *info=[NSMutableArray array],*sources=[NSMutableArray array];
    NSString *names[]={@"Marble Wide",@"Marble Front",@"Marble Ultra Wide",@"Marble Macro"};
    NSString *models[]={@"OV64B40",@"S5K3P9SP04",@"IMX355",@"GC02M1"};
    for(unsigned i=0;i<4;i++){
        if(!(mask&(1u<<i)))continue;
        MarbleCameraSource *source=[[MarbleCameraSource alloc] initWithLens:i transport:t];
        MarbleDeviceInfo *details=[MarbleDeviceInfo new];details.model=models[i];
        details.primary=(i<=1);details.transport=t;
        NSString *identifier=[NSString stringWithFormat:@"392da493-fc62-4999-9711-4459a984be9%u",i];
        CMIOExtensionDevice *device=[CMIOExtensionDevice deviceWithLocalizedName:names[i]
            deviceID:[[NSUUID alloc] initWithUUIDString:identifier] source:details];
        if(!source || ![device addStream:source.stream error:NULL] ||
           ![_provider addDevice:device error:NULL])return nil;
        source.bound=YES;
        [info addObject:details];[sources addObject:source];
    }
    _info=[info copy];_sources=[sources copy];
    return self;
}
- (BOOL)connectClient:(CMIOExtensionClient *)client error:(NSError **)error {
    (void)error;if(client)[_transport recordEvent:MarbleClientConnected];return client!=nil;
}
- (void)disconnectClient:(CMIOExtensionClient *)client {(void)client;[_transport recordEvent:MarbleClientDisconnected];}
- (NSSet *)availableProperties{return [NSSet setWithObject:CMIOExtensionPropertyProviderManufacturer];}
- (CMIOExtensionProviderProperties *)providerPropertiesForProperties:(NSSet *)props error:(NSError **)error {
    (void)error;
    [_transport recordEvent:MarbleProviderQueried];
    CMIOExtensionProviderProperties *p=[CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
    if([props containsObject:CMIOExtensionPropertyProviderManufacturer])p.manufacturer=@"Xiaomi";
    return p;
}
- (BOOL)setProviderProperties:(id)props error:(NSError **)error {(void)props;(void)error;return NO;}
- (void)dealloc {
    for(MarbleCameraSource *source in _sources){
        [source stopStreamAndReturnError:NULL];source.bound=NO;
    }
}
@end
