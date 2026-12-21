#import <Foundation/Foundation.h>
#include "../MarbleCameraSample.h"
#include <assert.h>
#include "../MarbleCameraABI.h"
int main(int argc,char **argv){@autoreleasepool{
    assert(argc>=2 && !MarbleSamplePoolCreate(4));
    const unsigned widths[]={1920,2304,1640,1600},heights[]={1080,1296,928,1200};
    for(unsigned i=0;i<4;i++){
        unsigned w=widths[i],h=heights[i],stride=(w*5/4+15u)&~15u;
        NSMutableData *data=[NSMutableData dataWithLength:stride*h];
        const char *path=i==3?argv[1]:(argc>=(int)i+3?argv[i+2]:NULL);
        if(path && strcmp(path,"-")){
            NSData *raw=[NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path]];
            assert(raw.length==data.length);[data setData:raw];
        }else memset(data.mutableBytes,96,data.length);
        uint64_t v[]={1,1000000000,w,h,stride,data.length};
        assert(marbleFrameValid(i,v,data.length,0,0));
        assert(!marbleFrameValid(i,v,data.length,1,0));
        assert(!marbleFrameValid(i,v,data.length,0,v[1]));
        assert(!marbleFrameValid(i,v,data.length-1,0,0));
        assert(!marbleFrameValid(4,v,data.length,0,0));
        v[4]++;assert(!marbleFrameValid(i,v,data.length,0,0));
        MarbleSamplePool *p=MarbleSamplePoolCreate(i);assert(p);
        MarbleExposure e={i,w,h,stride,1,1000000000,33333333,data.bytes,data.length,0,0};
        assert(!MarbleSampleCreate(p,&e));e.complete=1;e.errors=1;
        assert(!MarbleSampleCreate(p,&e));e.errors=0;--e.bytes;
        assert(!MarbleSampleCreate(p,&e));++e.bytes;
        CMSampleBufferRef samples[4];
        for(unsigned k=0;k<4;k++){
            samples[k]=MarbleSampleCreate(p,&e);
            assert(samples[k] && CMSampleBufferDataIsReady(samples[k]));
            assert(!MarbleSampleCreate(p,&e));++e.sequence;e.pts_ns+=e.duration_ns;
        }
        assert(!MarbleSampleCreate(p,&e));
        MarbleSamplePoolDestroy(p);
        CVPixelBufferRef image=CMSampleBufferGetImageBuffer(samples[0]);
        assert(image && CVPixelBufferGetWidth(image)==w/2 && CVPixelBufferGetHeight(image)==h/2);
        assert(CVPixelBufferGetPixelFormatType(image)==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
        assert(CVPixelBufferGetIOSurface(image));
        assert(!CVPixelBufferLockBaseAddress(image,kCVPixelBufferLock_ReadOnly));
        if(path && strcmp(path,"-")){
            uint8_t *y=CVPixelBufferGetBaseAddressOfPlane(image,0);
            unsigned lo=255,hi=0;
            for(unsigned j=0;j<h/2;j++)for(unsigned x=0;x<w/2;x++){
                unsigned n=y[j*CVPixelBufferGetBytesPerRowOfPlane(image,0)+x];lo=MIN(lo,n);hi=MAX(hi,n);
            }
            assert(hi-lo>32);printf("real RAW10 luma %u..%u ",lo,hi);
        }
        CVPixelBufferUnlockBaseAddress(image,kCVPixelBufferLock_ReadOnly);
        for(unsigned k=0;k<4;k++)CFRelease(samples[k]);
        printf("PASS slot %u, %ux%u, IOSurface NV12, monotonic PTS, pool cap and lifetime\n",i,w/2,h/2);
    }
}return 0;}
