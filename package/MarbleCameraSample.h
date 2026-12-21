// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    unsigned slot, width, height, stride;
    uint64_t sequence, pts_ns, duration_ns;
    const uint8_t *data;
    size_t bytes;
    unsigned complete, errors;
} MarbleExposure;
typedef struct MarbleSamplePool MarbleSamplePool;
MarbleSamplePool *MarbleSamplePoolCreate(unsigned slot);
void MarbleSamplePoolDestroy(MarbleSamplePool *pool);
// Serial capture queue. The returned sample owns its image independently
// of the DMA slot, scratch image, and pool. The caller must CFRelease it.
CMSampleBufferRef MarbleSampleCreate(MarbleSamplePool *pool,const MarbleExposure *exposure);
#ifdef __cplusplus
}
#endif
