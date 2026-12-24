// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace MarbleUbwc {
// SM7475 uses UBWC4, swizzle 6, bank spread, macrotile and highest bank bit 16.
constexpr uint32_t highestBank = 16;
constexpr uint32_t decoder = 0x40000000;
constexpr uint32_t config = (1u << 12) | ((highestBank - 13u) << 4) | 8u | 6u;
constexpr uint32_t fetch = 0x87u | ((highestBank - 13u) << 18);
constexpr uint32_t offsets[] = {0x144, 0x150, 0x154};
constexpr uint32_t target[] = {config, 2, 1};

template<class Read, class Write, class Barrier>
bool configure(unsigned mode, Read read, Write write, Barrier barrier) {
    if (!mode || mode > 2 || read(0x58) != decoder) return false;
    uint32_t saved[3];
    bool change = false;
    for (unsigned i=0; i<3; ++i) {
        saved[i] = read(offsets[i]);
        change |= saved[i] != target[i];
    }
    if (!change) return true;
    for (unsigned i=0; i<3; ++i) write(offsets[i], target[i]);
    barrier();
    for (unsigned i=0; i<3; ++i) {
        if (read(offsets[i]) == target[i]) continue;
        for (unsigned j=0; j<3; ++j) write(offsets[j], saved[j]);
        barrier();
        return false;
    }
    return true;
}

// A725 single-sample BGRA8. The metadata plane precedes the tiled pixel plane.
inline bool covers(uint32_t bytes, uint32_t offset, uint32_t pitch, uint32_t flags,
                   uint32_t width, uint32_t height) {
    if (!width || !height || width > 8192 || height > 8192 || bytes > (32u << 20) ||
        !offset || offset >= bytes || (offset & 4095u) ||
        pitch < width*4u || pitch > 0xffffu || (pitch & 255u) ||
        flags < (width+15u)/16u || flags > 0xffffu || (flags & 63u)) return false;
    return uint64_t(flags)*(((height+3u)/4u+15u)&~15u) <= offset &&
           uint64_t(pitch)*((height+15u)&~15u) <= bytes-offset;
}
}
