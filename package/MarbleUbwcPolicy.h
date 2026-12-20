// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdint.h>

namespace MarbleUbwc {
enum class Layout : uint8_t { Linear = 0, Ubwc = 1 };
struct Surface {
    uint32_t width = 0, height = 0, stride = 0, format = 0;
    uint32_t metadataBytes = 0, bodyBytes = 0, highestBankBit = 0;
};
struct Result { Layout layout; uint32_t reason; };
enum : uint32_t {
    kOk = 0, kNoHardwareProof = 1, kBadDimensions = 2,
    kBadStride = 3, kBadBankBit = 4, kBadMetadata = 5
};

/* This is intentionally a selection/validation layer. It does not write
 * MDSS/DPU registers. SM7475 has no verified UBWC decoder register contract
 * in this tree, so unknown hardware always falls back to linear scanout. */
static inline Result select(const Surface &s, uint32_t decoderVersion,
                            bool proofForFormat) {
    if (!decoderVersion || !proofForFormat)
        return {Layout::Linear, kNoHardwareProof};
    if (!s.width || !s.height || (s.width & 15u) || (s.height & 3u))
        return {Layout::Linear, kBadDimensions};
    if (s.stride < s.width * 4u || (s.stride & 127u))
        return {Layout::Linear, kBadStride};
    if (s.highestBankBit < 14u || s.highestBankBit > 16u)
        return {Layout::Linear, kBadBankBit};
    if (!s.metadataBytes || !s.bodyBytes)
        return {Layout::Linear, kBadMetadata};
    return {Layout::Ubwc, kOk};
}
}
