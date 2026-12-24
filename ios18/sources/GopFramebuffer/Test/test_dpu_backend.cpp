// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for NativeDpuBackend.h: FetchLayout fast-flip matching, YUV NV12/P010
// plane validation, RecoveryDrain, ProofCache, PageIndex overlap, per-page SMMU leaf audit,
// and NativeDpuBackendOps ABI validation.
#include "../NativeDpuBackend.h"
#include <cassert>
#include <cstdio>
#include <vector>

namespace {

using namespace native_dpu;

void testFetchLayout()
{
    LayerDesc a[2]{};
    a[0].active = true;
    a[0].format = kFmtBgra8;
    a[0].stride = 12000;
    a[0].iova = 0x10000000U;
    a[0].geom = {0, 0, 3000, 2120, 0, 0, 3000, 2120};
    a[1].active = true;
    a[1].format = kFmtL10r;
    a[1].stride = 4096;
    a[1].iova = 0x14000000U;
    a[1].geom = {0, 0, 64, 64, 100, 200, 64, 64};

    LayerDesc b[2] = {a[0], a[1]};
    b[0].iova = 0x18000000U; // address change alone still matches same-layout fast flip!
    b[1].iova = 0x1c000000U;
    const auto fla = FetchLayout::fromLayers(a, 2);
    const auto flb = FetchLayout::fromLayers(b, 2);
    assert(fla.matches(flb));

    // Geometry, format, UBWC pitch, or video matrix change breaks fast-flip match.
    b[1].geom.dx = 104;
    assert(!fla.matches(FetchLayout::fromLayers(b, 2)));
    b[1].geom.dx = 100;
    b[1].format = kFmtRgba16f;
    assert(!fla.matches(FetchLayout::fromLayers(b, 2)));
    b[1].format = kFmtL10r;
    b[0].ubwc = {true, 0x1000, 12288, 256, 0x2000000};
    assert(!fla.matches(FetchLayout::fromLayers(b, 2)));
}

void testVideoValidation()
{
    assert(isVideoFormat(kFmtNv12Video));
    assert(isVideoFormat(kFmtNv12Full));
    assert(isVideoFormat(kFmtP010Video));
    assert(isVideoFormat(kFmtP010Full));
    assert(!isVideoFormat(kFmtBgra8));

    Geometry g{0, 0, 1920, 1080, 0, 0, 1920, 1080};
    VideoPlane nv12[2] = {
        {0, 1920, 1920, 1080, 1, 1920ULL * 1080ULL},
        {2073600ULL, 1920, 960, 540, 2, 1920ULL * 540ULL},
    };
    // 2073600 % 64 == 0; total = 3110400 bytes.
    VideoInfo info{};
    assert(validateVideo(kFmtNv12Video, g, nv12, 4000000ULL, 709U, info));
    assert(info.enabled() && !info.tenBit && !info.fullRange && info.matrix == 709U);

    // P010 10-bit full range (BT.2020)
    VideoPlane p010[2] = {
        {0, 3840, 1920, 1080, 2, 3840ULL * 1080ULL},
        {4147200ULL, 3840, 960, 540, 4, 3840ULL * 540ULL},
    };
    assert(validateVideo(kFmtP010Full, g, p010, 8000000ULL, 2020U, info));
    assert(info.enabled() && info.tenBit && info.fullRange && info.matrix == 2020U);

    // Odd coordinates or bad matrix refused.
    Geometry odd = g; odd.sx = 1;
    assert(!validateVideo(kFmtNv12Video, odd, nv12, 4000000ULL, 709U, info));
    assert(!validateVideo(kFmtNv12Video, g, nv12, 4000000ULL, 123U, info));
}

void testRecoveryDrainAndProofCache()
{
    RecoveryDrain drain{};
    assert(drain.ready(0, 10, 5)); // initial epoch 0, no recovery pending
    assert(!drain.ready(1, 20, 15)); // epoch changed -> must drain through 20
    assert(!drain.ready(1, 25, 19)); // still below 20
    assert(drain.ready(1, 25, 20));  // drained!
    assert(drain.ready(1, 30, 21));  // stays ready in same epoch

    ProofCache cache{};
    assert(!cache.contains(0));
    cache.remember(0);
    assert(!cache.contains(0));
    cache.remember(42);
    assert(cache.contains(42));
    cache.invalidate();
    assert(!cache.contains(42));
}

void testSmmuLeafAuditAndPageIndex()
{
    constexpr unsigned kPages = 16;
    std::vector<uint64_t> ptes(kPages + 1, 0);
    for (unsigned i = 0; i < kPages; ++i) {
        ptes[i] = (0x880000000ULL + uint64_t(i) * 4096ULL) | 3ULL;
    }
    SurfaceKey key{};
    key.first = 0x880000000ULL;
    key.middle = 0x880000000ULL + uint64_t(kPages / 2) * 4096ULL;
    key.last = 0x880000000ULL + uint64_t(kPages - 1) * 4096ULL;
    key.iova = 0x10000000U;
    key.pages = kPages;
    key.mappingSerial = 7;

    assert(checkSurfacePages(key, ptes.data(), [](uint64_t) { return PageProof::Disjoint; }) == PageProof::Disjoint);
    // Mixed interior page is detected even when first/middle/last are clean.
    const uint64_t badPfn = (0x880000000ULL + 3ULL * 4096ULL) >> 12;
    assert(checkSurfacePages(key, ptes.data(), [&](uint64_t pfn) {
        return pfn == badPfn ? PageProof::Mixed : PageProof::Disjoint;
    }) == PageProof::Mixed);
    // Trailing valid PTE past s.pages -> NoProof.
    ptes[kPages] = 0x890000000ULL | 3ULL;
    assert(checkSurfacePages(key, ptes.data(), [](uint64_t) { return PageProof::Disjoint; }) == PageProof::NoProof);
    ptes[kPages] = 0;

    // PageIndex overlap checks.
    static PageIndex index{};
    assert(index.build(key, ptes.data()));
    struct Span { uint64_t offset, physical, bytes; };
    const Span disjointSpan = {0, 0x900000000ULL, 16384};
    const Span overlappingSpan = {0, 0x880000000ULL + 5ULL * 4096ULL, 4096};
    assert(!index.overlaps(&disjointSpan, 1, 0, 16384));
    assert(index.overlaps(&overlappingSpan, 1, 0, 4096));
}

void testBackendOpsValidation()
{
    NativeDpuBackendOps ops{};
    assert(!nativeDpuBackendOpsValid(nullptr));
    assert(!nativeDpuBackendOpsValid(&ops));
    ops.abiVersion = kBackendAbiVersion;
    ops.structSize = sizeof(NativeDpuBackendOps);
    ops.capabilities = kCapMultiLayer | kCapSmartDma | kCapQseed4 | kCapYuvNv12P010 |
                       kCap10BitL10r | kCapFp16Rgha | kCapUbwcDirect | kCapFastFlip |
                       kCapSmmuLeafAudit | kCapDynamicRefresh | kCapVfpDcs;
    ops.name = "test-dpu";
    assert(nativeDpuBackendOpsValid(&ops));
    ops.abiVersion = 99;
    assert(!nativeDpuBackendOpsValid(&ops));
}

} // namespace

int main()
{
    testFetchLayout();
    testVideoValidation();
    testRecoveryDrainAndProofCache();
    testSmmuLeafAuditAndPageIndex();
    testBackendOpsValidation();
    std::puts("PASS test_dpu_backend: FetchLayout, NV12/P010 validateVideo, RecoveryDrain, ProofCache, SMMU leaf audit, PageIndex, NativeDpuBackendOps");
    return 0;
}
