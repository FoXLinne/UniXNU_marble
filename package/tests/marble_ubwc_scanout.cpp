// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleUbwcScanout.h"
#include <cassert>
#include <cstdio>

static uint32_t findWrite(const MarbleUbwc::PipePlan &p, uint32_t off) {
    for (uint32_t i = 0; i < p.count; ++i)
        if (p.writes[i].offset == off) return p.writes[i].value;
    assert(false && "missing register write");
    return 0u;
}

int main() {
    using namespace MarbleUbwc;
    // 1. Dedicated 32 MiB pool geometry (< 4 GiB, 16 KiB aligned, non-overlapping)
    static_assert(kCompanionPoolBase == 0xE5700000ULL);
    static_assert(kUbwcTotalSlotsBytes == 31604736u);
    assert(companionSlotBase(0) == 0xE5700000ULL);
    assert(companionSlotBase(1) == 0xE5700000ULL + kUbwcSlotBytes);
    assert(companionSlotBase(2) == 0xE5700000ULL + 2u * kUbwcSlotBytes);
    assert(companionSlotBase(2) + kUbwcSlotBytes <= kCompanionPoolBase + kCompanionPoolBytes);
    assert(companionSlotBase(3) == 0ULL);
    // Disjoint from splash region 0xB8000000..0xBAB00000
    assert(kCompanionPoolBase >= MarbleSplashBase + MarbleSplashBytes);

    // 2. Valid compressed plan matches Linux dpu_hw_sspp.c & Sheng offsets
    constexpr uint32_t pipe = 0x5000u;
    constexpr uint32_t fmt = 0x34325258u;
    LinearBaseline lin{0xB89E4000u, kLinearPitch, 0x000237FFu, 0x03020001u, 0u, kDpuFetchCfgReset};
    Surface s{kPanelWidth, kPanelHeight, kUbwcBodyPitch, fmt,
              kUbwcMetadataBytes, kUbwcBodyBytes, kMarbleHbb, kUbwcFlagPitch,
              kUbwcMetadataBytes + kUbwcBodyBytes};
    Proof p{kMarbleDecVerExpected, kMarbleDecVerExpected, fmt, kMarbleHbb, true, true, 0u};
    auto ok = buildCompanionPlan(pipe, 1u, lin, s, p, kMarbleMdssStaticVal, kMarbleMdssCtrl2Val, kMarbleMdssPredVal);
    assert(ok.compressed);
    const uint32_t flag1 = uint32_t(companionSlotBase(1u));
    assert(findWrite(ok, pipe + kSsppSrc2Addr) == flag1);
    assert(findWrite(ok, pipe + kSsppSrc0Addr) == flag1 + kUbwcMetadataBytes);
    assert(findWrite(ok, pipe + kSsppSrcYstride0) == kUbwcBodyPitch);
    assert(findWrite(ok, pipe + kSsppSrcYstride1) == kUbwcFlagPitch);
    assert(findWrite(ok, pipe + kSsppSrcFormat) == (lin.srcFormat | kUbwcFetchMode));
    assert(findWrite(ok, pipe + kSsppSrcUnpackPattern) == kUbwcBgraUnpackWzyx);
    assert(findWrite(ok, pipe + kSsppUbwcStaticCtrl) == kUbwcStaticCtrlRgb40);
    assert(findWrite(ok, pipe + kSsppFetchConfig) == (kDpuFetchCfgReset | (3u << 18)));
    assert(findWrite(ok, pipe + kSsppSrcOpMode) == (kMdpOpBwcEn | kMdpOpPeOverride));
    assert(findWrite(ok, pipe + kSsppUbwcErrorStatus) == kUbwcErrClearBit);

    // 3. Fallback to clean linear plan on pending fence, bad MDSS readback, bad bank bit, or out-of-range slot
    Proof pending = p; pending.fenceComplete = false;
    auto fb1 = buildCompanionPlan(pipe, 1u, lin, s, pending, kMarbleMdssStaticVal, kMarbleMdssCtrl2Val, kMarbleMdssPredVal);
    assert(!fb1.compressed && findWrite(fb1, pipe + kSsppSrc0Addr) == lin.src0Addr);
    assert(findWrite(fb1, pipe + kSsppSrcYstride0) == kLinearPitch);
    assert(findWrite(fb1, pipe + kSsppUbwcStaticCtrl) == 0u);
    assert(findWrite(fb1, pipe + kSsppSrcOpMode) == 0u);

    auto fb2 = buildCompanionPlan(pipe, 1u, lin, s, p, 0x103du, kMarbleMdssCtrl2Val, kMarbleMdssPredVal);
    assert(!fb2.compressed);
    auto fb3 = buildCompanionPlan(pipe, 3u, lin, s, p, kMarbleMdssStaticVal, kMarbleMdssCtrl2Val, kMarbleMdssPredVal);
    assert(!fb3.compressed);
    Surface badPitch = s; badPitch.stride = kLinearPitch;
    auto fb4 = buildCompanionPlan(pipe, 0u, lin, badPitch, p, kMarbleMdssStaticVal, kMarbleMdssCtrl2Val, kMarbleMdssPredVal);
    assert(!fb4.compressed);
    // Live system125b pipe0_op_mode has kMdpOpPeOverride (0x80000000); fallback must preserve it.
    LinearBaseline liveLin = lin;
    liveLin.srcOpMode = kMdpOpPeOverride;
    auto fb5 = buildCompanionPlan(pipe, 0u, liveLin, badPitch, p, kMarbleMdssStaticVal, kMarbleMdssCtrl2Val, kMarbleMdssPredVal);
    assert(!fb5.compressed && findWrite(fb5, pipe + kSsppSrcOpMode) == kMdpOpPeOverride);

    puts("PASS UBWC 4.0 32 MiB pool geometry, SSPP register plan and linear fallback");
}
