// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure UBWC 4.0 dedicated-pool layout and MDSS/SSPP register planner for Marble
// (SM7475 / Adreno 725 / SDE 0x400). Host-verified before Step 2 kernel wiring.
#pragma once
#include "MarbleUbwcCompanion.h"
#include <stdint.h>

namespace MarbleUbwc {

// Audited against DARWINBOOT outside free ranges (system122 observer.log) and
// firmware/inputs/marble_live.dts reserved-memory:
//   0x80C00000 + 0x4600000 -> REJECT (cdsp_secure_heap_region@80c00000)
//   0xA3F00000 + 0x3100000 -> tail overlaps xbl_ramdump@a6b80000
//   0xE5700000 + 0x3100000 -> ZERO DTS overlap (between trust_ui_vm_swiotlb
//                             ending at 0xE5700000 and tz_stat_region@e8800000)
// Strictly < 4 GiB so 32-bit SSPP_SRC0_ADDR / SRC2_ADDR address it directly.
static constexpr uint64_t kCompanionPoolBase  = 0xE5700000ULL;
static constexpr uint64_t kCompanionPoolBytes = 0x02000000ULL; // 32 MiB reserved out of 49 MiB gap
static constexpr uint32_t kPanelWidth         = 1080u;
static constexpr uint32_t kPanelHeight        = 2400u;
static constexpr uint32_t kLinearPitch        = 4320u;
static constexpr uint32_t kUbwcBodyPitch      = 4352u;
static constexpr uint32_t kUbwcFlagPitch      = 128u;
static constexpr uint32_t kUbwcMetadataBytes  = 77824u;     // 19 * 4096 (600 flag rows * 128 B = 76800)
static constexpr uint32_t kUbwcBodyBytes      = 10444800u;  // 4352 * 2400
static constexpr uint32_t kUbwcSlotBytes      = 10534912u;  // (77824 + 10444800) rounded up to 16 KiB
static constexpr uint32_t kUbwcTotalSlotsBytes = kUbwcSlotBytes * MarbleScanoutSlots; // 31,604,736 B (~30.14 MiB)

static_assert(kCompanionPoolBase + kCompanionPoolBytes <= UINT32_MAX,
              "UBWC companion pool must remain 32-bit addressable for SSPP_SRC*_ADDR");
static_assert((kCompanionPoolBase & 0x3FFFu) == 0u, "Companion pool must be 16 KiB aligned");
static_assert(kUbwcTotalSlotsBytes <= kCompanionPoolBytes,
              "Three 16 KiB-aligned UBWC 4.0 companions must fit in the 32 MiB pool");
static_assert((kCompanionPoolBase + kCompanionPoolBytes) <= 0xE8800000ULL,
              "Must leave headroom before tz_stat_region@e8800000");

// Stock Marble MDSS UBWC 4.0 tuple verified on device (system46/system47 readback).
static constexpr uint32_t kMdssUbwcDecHwVer     = 0x0058u;
static constexpr uint32_t kMdssUbwcStaticReg    = 0x0144u;
static constexpr uint32_t kMdssUbwcCtrl2Reg     = 0x0150u;
static constexpr uint32_t kMdssUbwcPredModeReg  = 0x0154u;
static constexpr uint32_t kMarbleDecVerExpected = 0x40000000u;
static constexpr uint32_t kMarbleMdssStaticVal  = 0x103eu;
static constexpr uint32_t kMarbleMdssCtrl2Val   = 2u;
static constexpr uint32_t kMarbleMdssPredVal    = 1u;
static constexpr uint32_t kMarbleHbb            = 16u;

// Authoritative Linux dpu_hw_sspp.c offsets (relative to SSPP pipe base).
static constexpr uint32_t kSsppSrc0Addr         = 0x0014u;
static constexpr uint32_t kSsppSrc1Addr         = 0x0018u;
static constexpr uint32_t kSsppSrc2Addr         = 0x001Cu;
static constexpr uint32_t kSsppSrc3Addr         = 0x0020u;
static constexpr uint32_t kSsppSrcYstride0      = 0x0024u;
static constexpr uint32_t kSsppSrcYstride1      = 0x0028u;
static constexpr uint32_t kSsppSrcFormat        = 0x0030u;
static constexpr uint32_t kSsppSrcUnpackPattern = 0x0034u;
static constexpr uint32_t kSsppSrcOpMode        = 0x0038u;
static constexpr uint32_t kSsppUbwcStaticCtrl   = 0x0044u;
static constexpr uint32_t kSsppFetchConfig      = 0x0048u;
static constexpr uint32_t kSsppSwPixExtC0Lr     = 0x0100u;
static constexpr uint32_t kSsppSwPixExtC0Tb     = 0x0104u;
static constexpr uint32_t kSsppSwPixExtC0Req    = 0x0108u;
static constexpr uint32_t kSsppSwPixExtC1C2Lr   = 0x0110u;
static constexpr uint32_t kSsppSwPixExtC1C2Tb   = 0x0114u;
static constexpr uint32_t kSsppSwPixExtC1C2Req  = 0x0118u;
static constexpr uint32_t kSsppSwPixExtC3Lr     = 0x0120u;
static constexpr uint32_t kSsppSwPixExtC3Tb     = 0x0124u;
static constexpr uint32_t kSsppSwPixExtC3Req    = 0x0128u;
static constexpr uint32_t kSsppUbwcErrorStatus  = 0x0138u;

// Encodings aligned with ShengDpu9Backend.cpp / mainline dpu_hw_sspp.c.
static constexpr uint32_t kDpuFetchCfgReset     = 0x00000087u;
static constexpr uint32_t kUbwcFetchMode        = 2u << 30;
static constexpr uint32_t kUbwcBgraUnpackWzyx   = 0x03010002u;
static constexpr uint32_t kUbwcStaticCtrlRgb40  = 1u << 30;
static constexpr uint32_t kMdpOpBwcEn           = 1u << 0;
static constexpr uint32_t kMdpOpPeOverride      = 1u << 31;
static constexpr uint32_t kUbwcErrClearBit      = 1u << 31;

static inline uint32_t encodeFetchConfig(uint32_t hbb) {
    const uint32_t hbbEnc = (hbb >= 13u && hbb <= 20u) ? (hbb - 13u) : 3u;
    return kDpuFetchCfgReset | (hbbEnc << 18);
}

static inline uint64_t companionSlotBase(unsigned slot) {
    return slot < MarbleScanoutSlots
        ? (kCompanionPoolBase + uint64_t(slot) * kUbwcSlotBytes)
        : 0ULL;
}

struct RegWrite { uint32_t offset, value; };

struct PipePlan {
    bool compressed = false;
    uint32_t count = 0;
    RegWrite writes[24]{};
    void push(uint32_t off, uint32_t val) {
        if (count < 24u) writes[count++] = {off, val};
    }
};

struct LinearBaseline {
    uint32_t src0Addr = 0;
    uint32_t ystride0 = kLinearPitch;
    uint32_t srcFormat = 0;
    uint32_t unpackPattern = 0;
    uint32_t srcOpMode = 0;
    uint32_t fetchConfig = kDpuFetchCfgReset;
};

// Build a validated SSPP register transaction for a UBWC 4.0 companion slot.
// On any mismatch or unverified proof, returns a clean linear restore plan.
static inline PipePlan buildCompanionPlan(uint32_t pipeBase, unsigned slot,
                                          const LinearBaseline &linear,
                                          const Surface &s, const Proof &p,
                                          uint32_t mdssStaticRb, uint32_t mdssCtrl2Rb,
                                          uint32_t mdssPredRb) {
    PipePlan plan{};
    const bool mdssOk = (p.decoderReadback == kMarbleDecVerExpected &&
                         mdssStaticRb == kMarbleMdssStaticVal &&
                         mdssCtrl2Rb == kMarbleMdssCtrl2Val &&
                         mdssPredRb == kMarbleMdssPredVal);
    const bool slotOk = (slot < MarbleScanoutSlots &&
                         s.width == kPanelWidth && s.height == kPanelHeight &&
                         s.stride == kUbwcBodyPitch && s.flagPitch == kUbwcFlagPitch &&
                         s.metadataBytes == kUbwcMetadataBytes && s.bodyBytes == kUbwcBodyBytes &&
                         s.highestBankBit == kMarbleHbb && s.allocationBytes <= kUbwcSlotBytes);
    if (!mdssOk || !slotOk || select(s, p).layout != Layout::Ubwc) {
        plan.compressed = false;
        plan.push(pipeBase + kSsppSrc0Addr, linear.src0Addr);
        plan.push(pipeBase + kSsppSrc1Addr, 0u);
        plan.push(pipeBase + kSsppSrc2Addr, 0u);
        plan.push(pipeBase + kSsppSrc3Addr, 0u);
        plan.push(pipeBase + kSsppSrcYstride0, linear.ystride0);
        plan.push(pipeBase + kSsppSrcYstride1, 0u);
        plan.push(pipeBase + kSsppSrcFormat, linear.srcFormat);
        plan.push(pipeBase + kSsppSrcUnpackPattern, linear.unpackPattern);
        plan.push(pipeBase + kSsppSrcOpMode, linear.srcOpMode & ~kMdpOpBwcEn);
        plan.push(pipeBase + kSsppUbwcStaticCtrl, 0u);
        plan.push(pipeBase + kSsppFetchConfig, linear.fetchConfig);
        return plan;
    }

    const uint64_t flagAddr = companionSlotBase(slot);
    const uint64_t bodyAddr = flagAddr + s.metadataBytes;
    const uint32_t reqSize = (s.height << 16) | s.width;
    plan.compressed = true;
    plan.push(pipeBase + kSsppSrc0Addr, uint32_t(bodyAddr));
    plan.push(pipeBase + kSsppSrc1Addr, 0u);
    plan.push(pipeBase + kSsppSrc2Addr, uint32_t(flagAddr));
    plan.push(pipeBase + kSsppSrc3Addr, 0u);
    plan.push(pipeBase + kSsppSrcYstride0, s.stride);
    plan.push(pipeBase + kSsppSrcYstride1, s.flagPitch);
    plan.push(pipeBase + kSsppSrcFormat, linear.srcFormat | kUbwcFetchMode);
    plan.push(pipeBase + kSsppSrcUnpackPattern, kUbwcBgraUnpackWzyx);
    plan.push(pipeBase + kSsppUbwcStaticCtrl, kUbwcStaticCtrlRgb40);
    plan.push(pipeBase + kSsppFetchConfig, encodeFetchConfig(s.highestBankBit));
    plan.push(pipeBase + kSsppSwPixExtC0Lr, 0u);
    plan.push(pipeBase + kSsppSwPixExtC0Tb, 0u);
    plan.push(pipeBase + kSsppSwPixExtC0Req, reqSize);
    plan.push(pipeBase + kSsppSwPixExtC1C2Lr, 0u);
    plan.push(pipeBase + kSsppSwPixExtC1C2Tb, 0u);
    plan.push(pipeBase + kSsppSwPixExtC1C2Req, reqSize);
    plan.push(pipeBase + kSsppSwPixExtC3Lr, 0u);
    plan.push(pipeBase + kSsppSwPixExtC3Tb, 0u);
    plan.push(pipeBase + kSsppSwPixExtC3Req, reqSize);
    plan.push(pipeBase + kSsppSrcOpMode, linear.srcOpMode | kMdpOpBwcEn | kMdpOpPeOverride);
    plan.push(pipeBase + kSsppUbwcErrorStatus, kUbwcErrClearBit);
    return plan;
}

} // namespace MarbleUbwc
