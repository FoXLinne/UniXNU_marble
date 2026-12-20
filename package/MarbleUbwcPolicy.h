// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace MarbleUbwc {
enum class Layout : uint8_t { Linear = 0, Ubwc = 1 };
struct Surface {
    uint32_t width = 0, height = 0, stride = 0, format = 0;
    // The flags begin at zero. The body starts at metadataBytes.
    uint32_t metadataBytes = 0, bodyBytes = 0, highestBankBit = 0;
    uint32_t flagPitch = 0, allocationBytes = 0;
};
struct Proof {
    uint32_t decoderReadback = 0, validatedDecoder = 0, format = 0, bankBit = 0;
    bool layoutVerified = false, fenceComplete = false;
    uint32_t decoderErrors = 0;
};
struct Result { Layout layout; uint32_t reason; };
enum : uint32_t {
    kOk = 0, kNoHardwareProof = 1, kBadDimensions = 2,
    kBadStride = 3, kBadBankBit = 4, kBadMetadata = 5,
    kBadBody = 6, kFencePending = 7, kDecoderError = 8
};
// Conservative RGB32 bounds from the pinned SM8550 kit's ubwcCovers().
// A rejected companion is never interpreted as linear pixel data. The caller
// must retain the previous frame or use a separate completed linear surface.
static inline Result select(const Surface &s, const Proof &p) {
    if (!p.layoutVerified || !p.validatedDecoder || p.validatedDecoder == UINT32_MAX ||
        p.decoderReadback != p.validatedDecoder || !s.format || s.format != p.format)
        return {Layout::Linear, kNoHardwareProof};
    if (p.decoderErrors) return {Layout::Linear, kDecoderError};
    if (!p.fenceComplete) return {Layout::Linear, kFencePending};
    if (!s.width || !s.height) return {Layout::Linear, kBadDimensions};
    if (s.stride > 0xffffu || (s.stride & 255u) || s.width > s.stride / 4u)
        return {Layout::Linear, kBadStride};
    if (s.highestBankBit < 14u || s.highestBankBit > 16u || s.highestBankBit != p.bankBit)
        return {Layout::Linear, kBadBankBit};
    if (!s.flagPitch || s.flagPitch > 0xffffu || (s.flagPitch & 63u) ||
        !s.metadataBytes || (s.metadataBytes & 4095u) ||
        (uint64_t(s.width)+15u)/16u > s.flagPitch ||
        (uint64_t(s.height)+3u)/4u > s.metadataBytes / s.flagPitch)
        return {Layout::Linear, kBadMetadata};
    if (s.allocationBytes > (64u << 20) ||
        uint64_t(s.metadataBytes) + s.bodyBytes > s.allocationBytes ||
        uint64_t(s.stride) * s.height > s.bodyBytes)
        return {Layout::Linear, kBadBody};
    return {Layout::Ubwc, kOk};
}
}
