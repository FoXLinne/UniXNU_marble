// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Foundation/Foundation.h>
#include "MarbleCameraSample.h"
#include "QcomCamIsp.h"

typedef struct {unsigned width,height;QcomCamBayerFmt bayer;} Mode;
// ColorFilterArrangement in the matching QTI resolution data, entry 4.
static const Mode modes[]={
    {1920,1080,QCOM_CAM_BAYER_BGGR},{2304,1296,QCOM_CAM_BAYER_GBRG},
    {1640,928,QCOM_CAM_BAYER_BGGR},{1600,1200,QCOM_CAM_BAYER_RGGB}
};
struct MarbleSamplePool {
    CVPixelBufferPoolRef pool;
    CMVideoFormatDescriptionRef format;
    uint8_t *scratch;
    unsigned slot;
    uint64_t lastSequence,lastPTS;
};
void MarbleSamplePoolDestroy(MarbleSamplePool *p){
    if(!p)return;
    if(p->format)CFRelease(p->format);
    if(p->pool)CVPixelBufferPoolRelease(p->pool);
    free(p->scratch);free(p);
}
MarbleSamplePool *MarbleSamplePoolCreate(unsigned slot){
    if(slot>=sizeof(modes)/sizeof(modes[0]))return NULL;
    const unsigned w=modes[slot].width/2,h=modes[slot].height/2;
    MarbleSamplePool *p=calloc(1,sizeof(*p));
    if(!p)return NULL;
    p->slot=slot;
    p->scratch=malloc(qcom_cam_nv12_bytes(w,h));
    NSDictionary *attrs=@{
        (id)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
        (id)kCVPixelBufferWidthKey:@(w),(id)kCVPixelBufferHeightKey:@(h),
        (id)kCVPixelBufferIOSurfacePropertiesKey:@{},(id)kCVPixelBufferMetalCompatibilityKey:@YES
    };
    if(!p->scratch || CVPixelBufferPoolCreate(NULL,NULL,(CFDictionaryRef)attrs,&p->pool)){
        MarbleSamplePoolDestroy(p);return NULL;
    }
    return p;
}
CMSampleBufferRef MarbleSampleCreate(MarbleSamplePool *p,const MarbleExposure *e){
    if(!p || !e || !e->data || e->slot!=p->slot || e->complete!=1 || e->errors ||
       e->sequence<=p->lastSequence || e->pts_ns<=p->lastPTS || e->pts_ns>INT64_MAX ||
       !e->duration_ns || e->duration_ns>1000000000)return NULL;
    Mode m=modes[p->slot];
    const unsigned w=m.width/2,h=m.height/2;
    if(e->width!=m.width || e->height!=m.height || e->stride!=((m.width*5/4+15u)&~15u) ||
       e->bytes!=(size_t)e->stride*m.height)return NULL;
    CVPixelBufferRef image=NULL;
    NSDictionary *limits=@{(id)kCVPixelBufferPoolAllocationThresholdKey:@4};
    if(CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(NULL,p->pool,(CFDictionaryRef)limits,&image))
        return NULL;
    CMSampleBufferRef sample=NULL;
    if(qcom_cam_debayer_raw10_to_nv12(e->data,m.width,m.height,e->stride,m.bayer,p->scratch,w,h) ||
       CVPixelBufferGetPlaneCount(image)!=2 || CVPixelBufferLockBaseAddress(image,0))goto done;
    bool ok=true;
    for(unsigned plane=0;plane<2;plane++){
        uint8_t *dst=CVPixelBufferGetBaseAddressOfPlane(image,plane);
        const size_t stride=CVPixelBufferGetBytesPerRowOfPlane(image,plane);
        const uint8_t *src=p->scratch+(plane?w*h:0);
        if(!dst || stride<w || CVPixelBufferGetHeightOfPlane(image,plane)!=(h>>plane)){
            ok=false;break;
        }
        for(unsigned y=0;y<(h>>plane);y++){
            memcpy(dst+y*stride,src+y*w,w);
            if(stride>w)memset(dst+y*stride+w,plane?128:16,stride-w);
        }
    }
    if(CVPixelBufferUnlockBaseAddress(image,0) || !ok)goto done;
    CVBufferSetAttachment(image,kCVImageBufferYCbCrMatrixKey,kCVImageBufferYCbCrMatrix_ITU_R_601_4,
                          kCVAttachmentMode_ShouldPropagate);
    if(!p->format && CMVideoFormatDescriptionCreateForImageBuffer(NULL,image,&p->format))goto done;
    CMSampleTimingInfo t={CMTimeMake(e->duration_ns,1000000000),CMTimeMake(e->pts_ns,1000000000),kCMTimeInvalid};
    if(!CMSampleBufferCreateReadyWithImageBuffer(NULL,image,p->format,&t,&sample)){
        p->lastSequence=e->sequence;p->lastPTS=e->pts_ns;
    }
done:
    CVPixelBufferRelease(image);
    return sample;
}
