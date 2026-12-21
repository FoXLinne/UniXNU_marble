#import "../MarbleCameraSource.h"
#include <assert.h>
extern NSString *const CMIOExtensionPropertyStreamPosition;
@interface MarbleCameraSource (HostChecks)
- (NSSet *)availableProperties;
- (id)streamPropertiesForProperties:(NSSet *)requested error:(NSError **)error;
- (NSArray *)formats;
- (BOOL)authorizedToStartStreamForClient:(id)client;
- (BOOL)startStreamAndReturnError:(NSError **)error;
- (BOOL)stopStreamAndReturnError:(NSError **)error;
@end
@interface Transport : NSObject <MarbleCaptureTransport>
@property unsigned starts,stops;
@property BOOL reject;
@property(nonatomic,copy) MarbleDeliver push;
@end
@interface TestClient : NSObject
@property NSInteger status;
@end
@implementation TestClient
- (NSInteger)authorizationStatusForMediaType:(uint32_t)media {
    assert(media==kCMMediaType_Video);return self.status;
}
@end
static unsigned events[MarbleCameraEventCount];
@implementation Transport
- (void)recordEvent:(enum MarbleCameraEvent)event {
    assert((unsigned)event<MarbleCameraEventCount);events[event]++;
}
- (BOOL)openLens:(unsigned)n deliver:(MarbleDeliver)deliver error:(NSError **)error {
    (void)error;assert(n<4);self.starts++;if(self.reject)return NO;
    self.push=deliver;return YES;
}
- (BOOL)closeLens:(unsigned)n error:(NSError **)error {
    (void)error;assert(n<4);self.stops++;self.push=nil;return YES;
}
@end
int main(int argc,char **argv){@autoreleasepool{
    assert(argc==2);
    Transport *t=[Transport new];
    assert(![[MarbleCameraSource alloc] initWithLens:4 transport:t]);
    assert(![[MarbleCameraProvider alloc] initWithTransport:t verifiedMask:0]);
    assert(![[MarbleCameraProvider alloc] initWithTransport:t verifiedMask:16]);
    MarbleCameraProvider *provider=[[MarbleCameraProvider alloc] initWithTransport:t verifiedMask:15];
    assert(provider && provider.sources.count==4);
    for(unsigned n=0;n<4;n++){
        MarbleCameraSource *source=[[MarbleCameraSource alloc] initWithLens:n transport:t];
        assert(![source startStreamAndReturnError:NULL]);
        source=provider.sources[n];
        assert(source && source.stream && [source formats].count==1);
        assert([source.availableProperties containsObject:CMIOExtensionPropertyStreamPosition]);
        id properties=[source streamPropertiesForProperties:source.availableProperties error:NULL];
        NSDictionary *states=[properties valueForKey:@"propertiesDictionary"];
        NSNumber *position=[states[CMIOExtensionPropertyStreamPosition] valueForKey:@"value"];
        assert(position.integerValue==(n==1?2:1));
        assert(![source authorizedToStartStreamForClient:nil]);
        assert(![source authorizedToStartStreamForClient:[NSObject new]]);
        TestClient *client=[TestClient new];
        for(NSInteger status=0;status<=4;status++){
            client.status=status;
            assert([source authorizedToStartStreamForClient:client]==(status==3));
        }
        t.reject=YES;assert(![source startStreamAndReturnError:NULL] && !t.push);
        t.reject=NO;assert([source startStreamAndReturnError:NULL] && t.push);
        assert([source startStreamAndReturnError:NULL] && t.starts==2*n+2);
        if(n==3){
            NSData *raw=[NSData dataWithContentsOfFile:[NSString stringWithUTF8String:argv[1]]];
            assert(raw.length==2400000);
            MarbleExposure exp={3,1600,1200,2000,1,1000000000,33333333,raw.bytes,raw.length,1,0};
            t.push(&exp);
        }
        assert([source stopStreamAndReturnError:NULL] && !t.push);
        assert([source stopStreamAndReturnError:NULL] && t.stops==n+1);
        printf("PASS CMIO slot %u, stream creation, unknown client rejection, open failure, start/stop idempotence\n",n);
    }
    assert(events[MarbleClientAllowed]==4 && events[MarbleClientDenied]==24);
    assert(events[MarbleStartRequested]==8 && events[MarbleOpenFailed]==4);
    assert(events[MarbleStopRequested]==4 && !events[MarbleSampleSent]);
}return 0;}
