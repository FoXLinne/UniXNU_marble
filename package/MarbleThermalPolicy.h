// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdint.h>

/* SM7475 marble read-only thermal layout confirmed from the board DT.  The
 * policy uses these addresses only in the eventual sampler.  It deliberately
 * does not assume sheng's three-controller SM8550 map. */
namespace MarbleThermal {
constexpr uint64_t kTsensController[2] = {0x0c263000ull, 0x0c265000ull};
constexpr uint64_t kTsensCalibration[2] = {0x0c222000ull, 0x0c223000ull};
constexpr unsigned kControllers = 2;
constexpr unsigned kSensorsPerController = 16;
constexpr int32_t kNone = INT32_MIN;

/* Domain order matches MarbleCpu.cpp: E, P, prime.  These are conservative
 * software ceilings. Hardware LMh remains the final protection mechanism. */
constexpr int32_t kEStartMc = 85000;
constexpr int32_t kEFullMc = 95000;
constexpr int32_t kPStartMc = 90000;
constexpr int32_t kPFullMc = 100000;
constexpr int32_t kPrimeStartMc = 90000;
constexpr int32_t kPrimeFullMc = 100000;
constexpr int32_t kGpuStartMc = 85000;
constexpr int32_t kGpuFullMc = 95000;
constexpr int32_t kHysteresisMc = 5000;

static inline uint32_t linearCap(unsigned domain, int32_t domainMc,
                                 int32_t packageMc, uint32_t pressure) {
    if (pressure >= 4u) return 35u;
    if (pressure == 3u) return 50u;
    int32_t start = domain == 0u ? kEStartMc : (domain == 2u ? kPrimeStartMc : kPStartMc);
    int32_t full = domain == 0u ? kEFullMc : (domain == 2u ? kPrimeFullMc : kPFullMc);
    int32_t hot = domainMc;
    if (packageMc != kNone && (hot == kNone || packageMc > hot)) hot = packageMc;
    if (hot == kNone || hot <= start) return 100u;
    if (hot >= full) return 55u;
    return 100u - uint32_t((uint64_t(hot - start) * 45u) / uint32_t(full - start));
}

static inline uint32_t capKHz(unsigned domain, uint32_t maxKHz,
                              uint32_t floorKHz, int32_t domainMc,
                              int32_t packageMc, uint32_t pressure) {
    uint64_t cap = uint64_t(maxKHz) * linearCap(domain, domainMc, packageMc, pressure) / 100u;
    if (domain == 0u && floorKHz && cap < floorKHz) cap = floorKHz;
    if (cap > maxKHz) cap = maxKHz;
    return uint32_t(cap);
}

static inline uint32_t gpuCap(unsigned level, int32_t gpuMc, uint32_t pressure) {
    if (pressure >= 4u) return 1u;
    if (pressure == 3u) return level > 2u ? 2u : level;
    if (gpuMc == kNone || gpuMc <= kGpuStartMc) return level;
    if (gpuMc >= kGpuFullMc) return 1u;
    const uint32_t drop = uint32_t((uint64_t(gpuMc - kGpuStartMc) * (level > 1u ? level - 1u : 0u)) /
                                   uint32_t(kGpuFullMc - kGpuStartMc));
    return level > drop ? level - drop : 1u;
}
}
