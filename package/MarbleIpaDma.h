#pragma once
#include "ArmSmmu4K.h"

// AP SID 0x5c0 only. Never give the uC (0x5c2) the AP's mappings.
// Caller owns the contiguous DMA arena and verifies the SMEM partition/item.
static inline int marble_ipa_ap_ranges(ArmSmmu4KRange *out, uint64_t arena,
                                       uint32_t bytes, uint32_t smem_offset,
                                       uint32_t smem_size)
{
    if (!out || !arena || !bytes || ((arena | bytes) & 4095) ||
        bytes > 0x20000000 || arena > (UINT64_C(1)<<48) - bytes ||
        !smem_offset || (smem_offset & 7) || smem_size != 0x9000 ||
        smem_offset > 0x200000 - smem_size) return -1;
    if ((arena < 0x80b00000 && arena + bytes > 0x80900000) ||
        (arena < 0x146aa000 && arena + bytes > 0x146a8000)) return -1;
    const unsigned rw = ArmSmmu4KRead | ArmSmmu4KWrite;
    const uint32_t base = 0x80900000 + (smem_offset & ~4095u);
    const uint32_t span = ((smem_offset & 4095u) + smem_size + 4095u) & ~4095u;
    const ArmSmmu4KRange ranges[] = {
        {0x146a8000, 0x146a8000, 0x2000, rw, 0, 2},
        {0x20000000, arena, bytes, rw, 1, 3},
        {base, base, span, rw, 0, 2},
    };
    for (unsigned i=0; i<3; ++i) out[i] = ranges[i];
    return 0;
}
