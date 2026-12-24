// SPDX-License-Identifier: BSD-2-Clause-Patent
// Board-agnostic DPU Scanout Backend Interface for NativeLegacyDisplay.
// Allows SoC/board DPU drivers (e.g. SM8550 DPU 9.0, SM8650 DPU 10.0) to register
// enhanced multi-layer, SmartDMA, QSEED4, YUV/10-bit/FP16/UBWC, fast-flip,
// per-page SMMU leaf audit, producer live-scanout write-wait, and dynamic
// refresh-rate / VFP DCS hooks while keeping the built-in 2-pipe VIG0+VIG1
// linear BGRA direct scanout and GOP copy fallback intact when unregistered.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace native_dpu {

static constexpr uint32_t kBackendAbiVersion = 1U;
static constexpr uint32_t kMaxLayers = 4U;
static constexpr uint32_t kMaxSlotPages = 16384U; // 64 MiB at 4 KiB SMMU leaves

// Pixel format FourCCs handled by enhanced DPU backends.
static constexpr uint32_t kFmtBgra8 = 0x42475241U;   // 'BGRA'
static constexpr uint32_t kFmtL10r  = 0x6c313072U;   // 'l10r' 10-bit RGB
static constexpr uint32_t kFmtRgba16f = 0x52476841U; // 'RGhA' FP16 RGBA
static constexpr uint32_t kFmtNv12Video = 0x34323076U; // '420v' 8-bit NV12 video range
static constexpr uint32_t kFmtNv12Full  = 0x34323066U; // '420f' 8-bit NV12 full range
static constexpr uint32_t kFmtP010Video = 0x78343230U; // 'x420' 10-bit P010 video range
static constexpr uint32_t kFmtP010Full  = 0x78663230U; // 'xf20' 10-bit P010 full range

// Capability bits advertised by a registered DPU backend.
enum CapBits : uint64_t {
    kCapMultiLayer     = 1ULL << 0,
    kCapSmartDma       = 1ULL << 1,
    kCapQseed4         = 1ULL << 2,
    kCapYuvNv12P010    = 1ULL << 3,
    kCap10BitL10r      = 1ULL << 4,
    kCapFp16Rgha       = 1ULL << 5,
    kCapUbwcDirect     = 1ULL << 6,
    kCapUbwcCompanion  = 1ULL << 7,
    kCapFastFlip       = 1ULL << 8,
    kCapSmmuLeafAudit  = 1ULL << 9,
    kCapDynamicRefresh = 1ULL << 10,
    kCapVfpDcs         = 1ULL << 11,
};

// Fence query status codes returned by querySurfaceFences.
enum FenceStatus : uint32_t {
    kFenceReadyGlobal   = 1U,
    kFenceReadySurface  = 2U,
    kFenceLockContended = 3U, // deferred lock-contention re-query on next poll/wake
    kFenceMixedAlias    = 4U,
    kFenceUnavailable   = 5U,
    kFenceInvalidKey    = 6U,
    kFenceSurfaceFlag   = 7U,
    kFenceRecoveryDrain = 8U,
    kFenceDiffExtent    = 9U,
    kFenceNoProof       = 10U,
};

struct Geometry {
    uint32_t sx, sy, sw, sh;
    uint32_t dx, dy, dw, dh;
    constexpr bool operator==(const Geometry &o) const
    {
        return sx == o.sx && sy == o.sy && sw == o.sw && sh == o.sh &&
               dx == o.dx && dy == o.dy && dw == o.dw && dh == o.dh;
    }
    constexpr bool scaled() const { return sw != dw || sh != dh; }
};

struct UbwcInfo {
    bool active;
    uint32_t pixelOffset;
    uint32_t pixelPitch;
    uint32_t flagPitch;
    uint32_t totalBytes;
};

struct VideoPlane {
    uint64_t offset;
    uint64_t row;
    uint64_t width;
    uint64_t height;
    uint64_t element;
    uint64_t size;
};

struct VideoInfo {
    uint32_t yBase;
    uint32_t uvBase;
    uint32_t yPitch;
    uint32_t uvPitch;
    uint32_t bytes;
    uint16_t matrix;     // 601, 709, or 2020
    bool tenBit;         // P010 vs NV12
    bool fullRange;      // full vs video range
    uint8_t transfer;    // color transfer function ID
    constexpr bool enabled() const { return uvPitch != 0U; }
};

inline bool isVideoFormat(uint32_t f)
{
    return f == kFmtNv12Video || f == kFmtNv12Full || f == kFmtP010Video || f == kFmtP010Full;
}

inline bool validateVideo(uint32_t format, const Geometry &g, const VideoPlane (&plane)[2],
                          uint64_t bytes, unsigned matrix, VideoInfo &out)
{
    if (!isVideoFormat(format) || !bytes || bytes > (64ULL << 20) || !g.sw || !g.sh ||
        ((g.sx | g.sy | g.sw | g.sh) & 1U) ||
        (matrix != 601U && matrix != 709U && matrix != 2020U))
        return false;
    const bool ten = (format == kFmtP010Video || format == kFmtP010Full);
    uint64_t end = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const auto &p = plane[i];
        const uint64_t sample = (ten ? 2ULL : 1ULL) << i;
        const uint64_t w = (uint64_t(g.sx) + g.sw) >> i;
        const uint64_t h = (uint64_t(g.sy) + g.sh) >> i;
        if (p.element != sample || p.width < w || p.height < h || (p.row & 15ULL) ||
            (p.offset & 63ULL) || p.row > 65535ULL || w * sample > p.row ||
            p.offset < end || p.offset >= bytes || !p.size || p.size > bytes - p.offset ||
            (h - 1ULL) * p.row + w * sample > p.size)
            return false;
        end = p.offset + p.size;
    }
    out = {
        uint32_t(plane[0].offset), uint32_t(plane[1].offset),
        uint32_t(plane[0].row), uint32_t(plane[1].row),
        uint32_t(end), uint16_t(matrix), ten,
        (format == kFmtNv12Full || format == kFmtP010Full), 0U
    };
    return true;
}

// Physical 3-point surface signature + SMMU slot identity for per-page leaf audit and producer write-wait.
struct SurfaceKey {
    uint64_t first = 0;
    uint64_t middle = 0;
    uint64_t last = 0;
    uint32_t iova = 0;
    uint32_t pages = 0;
    uint64_t mappingSerial = 0;
};

struct LayerDesc {
    bool active = false;
    bool mrEligible = false;   // SmartDMA multi-rect eligible (linear, unscaled, RGB)
    uint32_t format = 0;
    uint8_t transfer = 0;
    uint32_t stride = 0;
    uint32_t iova = 0;
    Geometry geom = {};
    UbwcInfo ubwc = {};
    VideoInfo video = {};
    SurfaceKey surface = {};
};

// Same-layout fast-flip signature: when matches() returns true, pipe routing, QSEED4 scaler,
// CSC, and blend stages can be reused and only source addresses / CTL flush updated.
struct FetchLayout {
    bool active[kMaxLayers] = {};
    uint32_t stride[kMaxLayers] = {};
    uint32_t format[kMaxLayers] = {};
    uint8_t transfer[kMaxLayers] = {};
    Geometry geom[kMaxLayers] = {};
    UbwcInfo ubwc[kMaxLayers] = {};
    VideoInfo video[kMaxLayers] = {};

    static FetchLayout fromLayers(const LayerDesc *layers, uint32_t count)
    {
        FetchLayout fl{};
        const uint32_t n = count < kMaxLayers ? count : kMaxLayers;
        for (uint32_t i = 0; i < n; ++i) {
            fl.active[i] = layers[i].active;
            if (!layers[i].active) continue;
            fl.stride[i] = layers[i].stride;
            fl.format[i] = layers[i].format;
            fl.transfer[i] = layers[i].transfer;
            fl.geom[i] = layers[i].geom;
            fl.ubwc[i] = layers[i].ubwc;
            fl.video[i] = layers[i].video;
        }
        return fl;
    }

    bool matches(const FetchLayout &o) const
    {
        for (unsigned i = 0; i < kMaxLayers; ++i) {
            if (active[i] != o.active[i]) return false;
            if (!active[i]) continue;
            if (stride[i] != o.stride[i] || !(geom[i] == o.geom[i]) ||
                format[i] != o.format[i] || transfer[i] != o.transfer[i])
                return false;
            const auto &u = ubwc[i], &v = o.ubwc[i];
            if (u.active != v.active ||
                (u.active && (u.pixelPitch != v.pixelPitch || u.flagPitch != v.flagPitch)))
                return false;
            const auto &a = video[i], &b = o.video[i];
            if (a.enabled() != b.enabled() ||
                (a.enabled() && (a.yPitch != b.yPitch || a.uvPitch != b.uvPitch ||
                                 a.matrix != b.matrix || a.tenBit != b.tenBit ||
                                 a.fullRange != b.fullRange || a.transfer != b.transfer)))
                return false;
        }
        return true;
    }
};

// GPU recovery-epoch drain guard: waits for the completed prefix across all rings through
// the first post-recovery snapshot before resuming per-surface fast-path fence checks.
struct RecoveryDrain {
    uint32_t epoch = 0;
    uint32_t through = 0;
    bool pending = false;

    bool ready(uint32_t currentEpoch, uint32_t issued, uint32_t retired)
    {
        if (currentEpoch != epoch) {
            epoch = currentEpoch;
            through = issued;
            pending = true;
        }
        if (pending && int32_t(retired - through) >= 0) pending = false;
        return !pending;
    }
};

// 8-entry serial cache for verified SMMU PTE audit proofs (invalidated on any new GPU import).
struct ProofCache {
    uint64_t serials[8] = {};
    unsigned next = 0;

    void invalidate() { for (auto &s : serials) s = 0; }
    bool contains(uint64_t id) const
    {
        if (!id) return false;
        for (auto s : serials) if (s == id) return true;
        return false;
    }
    void remember(uint64_t id)
    {
        if (id) serials[next++ % 8] = id;
    }
};

enum class PageProof : uint32_t {
    Disjoint = 0,
    Mixed = 1,
    DifferentExtent = 2,
    NoProof = 3,
    Cached = 4,
};

// Audit every 4 KiB ARM SMMUv2 L3 leaf PTE for a scanout surface, including interior pages.
template <class Lookup>
inline PageProof checkSurfacePages(const SurfaceKey &s, const uint64_t *ptes, Lookup lookup)
{
    if (!ptes || !s.pages || s.pages > kMaxSlotPages || !s.first || !s.middle || !s.last)
        return PageProof::NoProof;
    constexpr uint64_t kAddrMask = (1ULL << 36) - 4096ULL;
    auto read = [&] (unsigned i) { return __atomic_load_n(ptes + i, __ATOMIC_ACQUIRE); };
    if ((read(0) & kAddrMask) != s.first ||
        (read(s.pages / 2) & kAddrMask) != s.middle ||
        (read(s.pages - 1) & kAddrMask) != s.last ||
        (s.pages < kMaxSlotPages && (read(s.pages) & 1ULL)))
        return PageProof::NoProof;
    bool different = false;
    for (unsigned i = 0; i < s.pages; ++i) {
        const uint64_t leaf = read(i), pa = leaf & kAddrMask;
        if (!pa || (leaf & 3ULL) != 3ULL) return PageProof::NoProof;
        const auto proof = lookup(pa >> 12);
        if (proof == PageProof::Mixed || proof == PageProof::NoProof) return proof;
        different |= (proof == PageProof::DifferentExtent);
    }
    return different ? PageProof::DifferentExtent : PageProof::Disjoint;
}

// Open-addressed PFN hash table (load <= 0.5 at 16384 4 KiB pages = 64 MiB) for partial-import overlap checks.
struct PageIndex {
    static constexpr unsigned kMask = 32768U - 1U;
    uint32_t page[kMask + 1U] = {};
    uint64_t serial = 0;

    static unsigned bucket(uint32_t pfn) { return (pfn * 2654435761U) >> 17; }

    bool build(const SurfaceKey &s, const uint64_t *leaves)
    {
        if (!s.mappingSerial || !leaves || !s.pages || s.pages > kMaxSlotPages) return false;
        if (serial == s.mappingSerial) return true;
        serial = 0;
        for (auto &p : page) p = 0;
        for (unsigned i = 0; i < s.pages; ++i) {
            const uint64_t leaf = __atomic_load_n(leaves + i, __ATOMIC_ACQUIRE);
            const uint32_t pfn = uint32_t(leaf >> 12) & 0xffffffU;
            if (!pfn || (leaf & 3ULL) != 3ULL) return false;
            unsigned at = bucket(pfn);
            while (page[at] && page[at] != pfn) at = (at + 1U) & kMask;
            page[at] = pfn;
        }
        serial = s.mappingSerial;
        return true;
    }

    template <class Span>
    bool overlaps(const Span *spans, unsigned count, uint64_t offset, uint64_t bytes) const
    {
        if (!spans || !count || !bytes || offset > UINT64_MAX - bytes) return true;
        const uint64_t end = offset + bytes;
        for (unsigned i = 0; i < count && offset < end; ++i) {
            const auto &sp = spans[i];
            if (sp.offset > offset || !sp.physical || sp.physical >= (1ULL << 36) ||
                sp.bytes > (1ULL << 36) - sp.physical)
                return true;
            const uint64_t skip = offset - sp.offset;
            if (skip >= sp.bytes) continue;
            const uint64_t left = sp.bytes - skip;
            const uint64_t n = left < end - offset ? left : end - offset;
            const uint64_t first = sp.physical + skip;
            const uint32_t last = uint32_t((first + n - 1ULL) >> 12);
            for (uint32_t pfn = uint32_t(first >> 12); pfn <= last; ++pfn) {
                for (unsigned at = bucket(pfn); page[at]; at = (at + 1U) & kMask)
                    if (page[at] == pfn) return true;
            }
            offset += n;
        }
        return offset != end;
    }
};

} // namespace native_dpu

struct NativeDpuBackendOps {
    uint32_t abiVersion;
    uint32_t structSize;
    uint64_t capabilities; // bitmask of native_dpu::CapBits
    const char *name;
    void *context;

    // Lifecycle
    bool (*start)(void *ctx, uint32_t width, uint32_t height, uint32_t hz);
    void (*stop)(void *ctx);

    // Multi-layer composition, SmartDMA / QSEED4 / YUV / 10-bit / FP16 / UBWC, and same-layout fast flip
    bool (*canScanout)(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount);
    bool (*present)(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount,
                    bool fastFlip, uint64_t *outLatchHint);
    bool (*blank)(void *ctx, bool blankOn);
    bool (*pollLatched)(void *ctx, uint64_t *outConfirmAbs);

    // Per-page SMMU leaf audit, RecoveryDrain, deferred lock-contention re-query, and producer live-scanout write-wait
    bool (*querySurfaceFences)(void *ctx, const native_dpu::SurfaceKey *keys, uint32_t count,
                               uint32_t *issued, uint32_t *retired, uint32_t *status);
    bool (*scanoutBusy)(void *ctx, uint64_t surfaceKey);
    void (*scanoutReleased)(void *ctx);
    uint32_t (*activeScanoutKeys)(void *ctx, native_dpu::SurfaceKey *outKeys, uint32_t maxKeys);

    // Dynamic refresh-rate and VFP-scheduled DCS hooks
    bool (*setRefreshRate)(void *ctx, uint32_t hz);
    uint32_t (*getRefreshRate)(void *ctx);
    bool (*scheduleVfpDcs)(void *ctx, const uint8_t *packet, uint32_t length, uint32_t flags);
};

inline bool nativeDpuBackendOpsValid(const NativeDpuBackendOps *ops)
{
    return ops != nullptr &&
           ops->abiVersion == native_dpu::kBackendAbiVersion &&
           ops->structSize == sizeof(NativeDpuBackendOps);
}

extern "C" {
int native_dpu_register_backend(const NativeDpuBackendOps *ops) __attribute__((weak_import));
void native_dpu_unregister_backend(const NativeDpuBackendOps *ops) __attribute__((weak_import));
const NativeDpuBackendOps *native_dpu_active_backend(void) __attribute__((weak_import));
bool native_dpu_scanout_busy(uint64_t surfaceKey) __attribute__((weak_import));
void native_dpu_scanout_released(void) __attribute__((weak_import));
}
