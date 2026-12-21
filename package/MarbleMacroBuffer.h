// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MARBLE_MACRO_BUFFER_H
#define MARBLE_MACRO_BUFFER_H
#include "ArmSmmu4K.h"

// One GC02M1 RAW10 exposure in an otherwise empty, translated IFE context.
// Accept only explicitly tested pitches. Page-table storage is separate
// from all XNU pages containing pixels, including the unmapped tail.
enum { MarbleRawRows=1200, MarbleRawPacked=2000, MarbleRawPadded=2048,
       MarbleRawCpuPage=16384, MarbleRawLeaf=4096, MarbleRawTablePages=4 };
struct MarbleRawPlan {
    ArmSmmu4KConfig config;
    ArmSmmu4KRange range;
    uint32_t stride, frame_bytes, allocation_bytes;
};
static inline int marble_raw_geometry(struct MarbleRawPlan *out, uint64_t iova,
                                  uint64_t pixels, uint64_t owned_bytes,
                                  uint64_t tables, uint32_t stride, uint32_t rows)
{
    const uint64_t limit=1ull<<36, poolStart=0x100000, poolEnd=0xfff00000;
    if (!out || !pixels || !tables || !((rows==1200 && (stride==2000 || stride==2048)) ||
        (rows==1080 && stride==2400) || (rows==1296 && stride==2880) ||
        (rows==928 && stride==2064)) ||
        (iova & ((1u<<21)-1)) || ((pixels|tables)&(MarbleRawCpuPage-1))) return 0;
    const uint32_t frame=stride*rows;
    const uint32_t mapped=(frame+MarbleRawLeaf-1)&~(MarbleRawLeaf-1u);
    const uint32_t allocated=(frame+MarbleRawCpuPage-1)&~(MarbleRawCpuPage-1u);
    if (owned_bytes<allocated || pixels>limit-allocated || tables>limit-MarbleRawCpuPage ||
        iova<poolStart+MarbleRawLeaf || iova>poolEnd-MarbleRawLeaf-mapped ||
        (pixels<tables+MarbleRawCpuPage && tables<pixels+allocated)) return 0;
    const ArmSmmu4KConfig config={32,36,tables,mapped/MarbleRawLeaf};
    const ArmSmmu4KRange range={iova,pixels,mapped,ArmSmmu4KRead|ArmSmmu4KWrite,0,3};
    out->config=config;
    out->range=range;
    out->stride=stride;
    out->frame_bytes=frame;
    out->allocation_bytes=allocated;
    return 1;
}
static inline int marble_raw_plan(struct MarbleRawPlan *out, uint64_t iova,
                                  uint64_t pixels, uint64_t owned_bytes,
                                  uint64_t tables, uint32_t stride)
{
    return marble_raw_geometry(out,iova,pixels,owned_bytes,tables,stride,1200);
}
#endif
