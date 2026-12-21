// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdint.h>

#include "MarbleAppsSmmu.h"

/* All eight IFE stream IDs collapse into one masked SMR. */
namespace MarbleCameraStreamPlan {

enum : int {
    kOk = 0,
    kBadArgument = -1,
    kBadRdi = -2,
    kLiteRdi4 = -3,
    kBadDimensions = -4,
    kBadFormat = -5,
    kBadSmmuPlan = -6,
    kRoutedDomain = -7,
};

constexpr uint8_t kMipiRaw10 = 0x2b;
constexpr unsigned kSids = 1;
constexpr uint16_t kIfeSid[kSids] = {0x800};
constexpr uint16_t kIfeMask[kSids] = {0x460};

struct Request {
    unsigned rdi = 0;
    bool lite = false;
    uint8_t vc = 0;
    uint8_t dt = kMipiRaw10;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct Plan {
    unsigned rdi = 0;
    bool lite = false;
    uint8_t vc = 0;
    uint8_t dt = kMipiRaw10;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t frameBytes = 0;
    uint32_t rdiCfg0Address = 0;
    uint32_t rdiCtrlAddress = 0;
    uint32_t rdiCfg1Address = 0;
    uint16_t sids[kSids] = {};
    uint16_t masks[kSids] = {};
    bool requiresRoute = true;
};

static inline uint32_t raw10Stride(uint32_t width)
{
    const uint64_t packed = (uint64_t(width) * 10u + 7u) / 8u;
    return uint32_t((packed + 15u) & ~uint64_t(15u));
}

static inline int build(const Request &request, const struct marble_apps_smmu_domain *domain, Plan *out)
{
    if (!domain || !out) return kBadArgument;
    if (request.rdi >= 5u) return kBadRdi;
    if (request.lite && request.rdi == 4u) return kLiteRdi4;
    if (request.vc >= 4u || request.dt != kMipiRaw10) return kBadFormat;
    if (request.width < 16u || request.width > 4096u || (request.width & 1u) ||
        request.height < 2u || request.height > 3072u || (request.height & 1u))
        return kBadDimensions;
    if (domain->routed || domain->count != kSids) return kRoutedDomain;
    for (unsigned i = 0; i < kSids; ++i) {
        if (domain->sids[i] != kIfeSid[i] || domain->masks[i] != kIfeMask[i])
            return kBadSmmuPlan;
    }
    const uint32_t stride = raw10Stride(request.width);
    const uint64_t bytes = uint64_t(stride) * request.height;
    if (!stride || bytes > UINT32_MAX) return kBadDimensions;

    Plan p = {};
    p.rdi = request.rdi;
    p.lite = request.lite;
    p.vc = request.vc;
    p.dt = request.dt;
    p.width = request.width;
    p.height = request.height;
    p.stride = stride;
    p.frameBytes = uint32_t(bytes);
    p.rdiCfg0Address = 0x500u + request.rdi * 0x100u;
    p.rdiCtrlAddress = p.rdiCfg0Address + 4u;
    p.rdiCfg1Address = p.rdiCfg0Address + 0x10u;
    for (unsigned i = 0; i < kSids; ++i) {
        p.sids[i] = domain->sids[i];
        p.masks[i] = domain->masks[i];
    }
    p.requiresRoute = true;
    *out = p;
    return kOk;
}

} // namespace MarbleCameraStreamPlan
