// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#define MARBLE_CAMERA_IO_NAME "MarbleCameraResource"
#define MARBLE_CAMERA_ENTITLEMENT "org.unixnu.marble.camera.capture"
enum {
    MarbleCaptureType=0x4d430001, MarbleCaptureMask=0, MarbleCaptureStart=1,
    MarbleCaptureNext=2, MarbleCaptureStop=3, MarbleCaptureEvent=4, MarbleCapturePixels=0,
    MarbleFrameWords=6, MarbleFrameSequence=0, MarbleFrameTime=1,
    MarbleFrameWidth=2, MarbleFrameHeight=3, MarbleFramePitch=4, MarbleFrameBytes=5
};
// Only the completed pixel copy is mappable. It remains unchanged until
// the next successful Next on this same connection. No DMA or register access.
static inline int marbleFrameValid(unsigned lens,const uint64_t *v,uint64_t capacity,
                                    uint64_t previous,uint64_t previousTime){
    static const uint32_t w[]={1920,2304,1640,1600},h[]={1080,1296,928,1200};
    if(!v || lens>=4 || v[0]<=previous || v[1]<=previousTime || v[1]>INT64_MAX)return 0;
    return v[2]==w[lens] && v[3]==h[lens] && v[4]==((w[lens]*5/4+15u)&~15u) &&
           v[5]==v[4]*h[lens] && v[5]<=capacity;
}

// Diagnostic events are counts only. No caller-controlled index, address,
// camera state or pixel data crosses this interface.
enum MarbleCameraEvent {
    MarbleProviderReady=0, MarbleClientConnected, MarbleClientDisconnected,
    MarbleProviderQueried, MarbleDeviceQueried, MarbleStreamQueried,
    MarbleClientAllowed, MarbleClientDenied, MarbleStartRequested,
    MarbleOpenFailed, MarbleSampleFailed, MarbleSampleSent, MarbleStopRequested,
    MarbleTransportFailed, MarbleStreamConfigured, MarbleStreamConfigRejected,
    MarbleCameraEventCount
};
