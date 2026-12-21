// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import <Foundation/Foundation.h>
#import "MarbleCameraSample.h"
#import "MarbleCameraABI.h"

// A serial producer retains its DMA slot until the deliver callback returns.
// close must stop new callbacks and drain the worker before it returns.
typedef void (^MarbleDeliver)(const MarbleExposure *exposure);
@protocol MarbleCaptureTransport <NSObject>
- (void)recordEvent:(enum MarbleCameraEvent)event;
- (BOOL)openLens:(unsigned)slot deliver:(MarbleDeliver)deliver error:(NSError **)error;
- (BOOL)closeLens:(unsigned)slot error:(NSError **)error;
@end
@class CMIOExtensionStream;
@interface MarbleCameraSource : NSObject
- (instancetype)initWithLens:(unsigned)slot transport:(id<MarbleCaptureTransport>)transport;
@property(nonatomic,readonly) CMIOExtensionStream *stream;
@end

@class CMIOExtensionProvider;
@interface MarbleCameraProvider : NSObject
// Only publish lenses for which the caller has verified a complete frame.
- (instancetype)initWithTransport:(id<MarbleCaptureTransport>)transport verifiedMask:(unsigned)mask;
@property(nonatomic,readonly) CMIOExtensionProvider *provider;
@property(nonatomic,readonly) NSArray<MarbleCameraSource *> *sources;
@end
