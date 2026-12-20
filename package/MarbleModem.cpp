// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7475 Modem (MPSS) PAS bring-up, SMP2P, GLINK/QRTR, in-memory rmtfs, and QcomBaseband bridge.
// Hardware resources from marble_live.dts (qcom,cape-modem-pas, mpss_region@8bc00000, qcom,smp2p-modem).
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <kern/clock.h>
#include <libkern/crypto/sha2.h>
#include "MarbleIpaFirmware.h"
#include "MarbleRadioStatus.h"
#include "MarbleRadioStage.h"
#include "MarbleSimSlots.h"
#include "MarbleNas.h"
#include "xigua/XiguaImsDcmActivation.h"
#include "MarbleDataPort.h"
#include "QcomModemWdsSession.h"
#include "xigua/XiguaNasImsPref.h"
#include "MarbleAppsSmmu.h"
#include "MarbleIpaDma.h"
#include "MarbleIpaStats.h"
#include "MarbleGsi.h"
#include "MarbleWan.h"
#include "XiguaBasebandTx.h"
#include "MarbleIpaSram.h"
#include "MarbleIpaTables.h"
#include "ArmSmmu4KProgram.h"
#include "MarbleIpaQmi.h"
#include "ArmSmmu4KContext.h"
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>

extern "C" {
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQrtr.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "MarbleAdsp.h"
#include "MarbleModem.h"
#include "QcomBaseband.h"
#include "MarbleIpaConfig.h"
#include "MarbleIpaRule.h"
#include "MarbleIpaPublish.h"
#include "MarbleIpaNotify.h"
#include "xigua/XiguaModemUimPolicy.h"
#include "xigua/XiguaBasebandControlContext.h"

extern kmod_info_t g_kernel_kmod_info;
extern volatile int native_gpu_addon_stage;
extern void coachz_baseband_static_init(void) __asm__("__GLOBAL__sub_I_coachz_baseband.cpp");

// [0] stage (negative: failed step), [1] last error, [2] MPSS IPCC irqs, [3] slave-kernel bits,
// [4] SMEM survey bits, [5] rmtfs assign rc, [6] rmtfs reqs, [7] modem.mbn KiB,
// [8] ms to ready, [9] GLINK rx msgs, [10] GLINK tx msgs, [11] QRTR rx pkts,
// [12] QRTR tx pkts, [13] remote QMI services, [14] last SCM x0, [15] last SCM x1
volatile int32_t native_modem_stats[16];
volatile uint32_t native_xigua_fwopen[20],native_xigua_fwextra[3];
volatile uint32_t native_xigua_voice_events[12],native_xigua_voice_events2[12];
volatile int32_t native_xigua_voice2[40];
volatile uint32_t native_xigua_abp[24];
volatile uint32_t native_xigua_dial[24];
volatile uint32_t native_xigua_pickup[24];
volatile uint32_t native_xigua_repeat[8];
bool marble_voice_available(void) __attribute__((weak_import));
bool marble_voice_pickup_active(uint32_t epoch) {
    return epoch && __atomic_load_n(native_xigua_pickup+22,__ATOMIC_ACQUIRE)==epoch;
}
// Step, status, file bytes, digest matched, loads, span, metadata bytes.
volatile int32_t native_ipa_stage_stats[7];
volatile int32_t native_radio_status[4][8];
volatile uint32_t native_qrtr_resume[2];
volatile int32_t native_radio_attempts[6];
volatile int32_t native_radio_online[3]; // enabled, attempted, response (-3 pending)
// AP entry index + 1, modem entry index + 1, current, accumulated, transitions.
volatile uint32_t native_ipa_smp2p[5];
// IP0 command database lookup, address, vote, completion, inbound entry count.
volatile int32_t native_ipa_clock[5];
volatile uint32_t native_ipa_probe[8];
volatile int32_t native_ipa_pas[12];
volatile uint32_t native_ipa_host[8];
volatile int32_t native_ipa_domain[12];
volatile int32_t native_ipa_dma[7];
volatile int32_t native_ipa_ap[14];
volatile int32_t native_ipa_gsi[16];
volatile uint32_t native_ipa_irq[12];
volatile int32_t native_ipa_cmd[18];
volatile uint32_t native_ipa_rsrc[16];
volatile int32_t native_ipa_init[18];
volatile int32_t native_ipa_filter[5];
volatile int32_t native_ipa_publish[12];
volatile int32_t native_ipa_notify[9];
volatile int32_t native_xigua_uim[11];
volatile int32_t native_xigua_sim_slots[40];
volatile int32_t native_xigua_reinsert[16];
volatile uint32_t native_xigua_dds[24];
volatile uint32_t native_xigua_rmtfs[10];
volatile uint32_t native_xigua_data[22];
volatile int32_t native_xigua_tftp[32];
volatile int32_t native_xigua_nas[16];
volatile int32_t native_xigua_nas2[16],native_xigua_nas_routes[2][12];
volatile uint32_t native_xigua_wan[30],native_xigua_timers[12];
volatile uint32_t native_xigua_ingress[8];
volatile uint32_t native_xigua_ims_excluded;
volatile int32_t native_xigua_wds[32],native_xigua_link[32],native_xigua_pref[8],native_xigua_recheck[20],native_xigua_lte[8],native_xigua_packets[20],native_xigua_auto[8],native_xigua_voice[40],native_xigua_dcm[20],native_xigua_ims[36];
extern volatile uint32_t native_xigua_control[20];
volatile int32_t native_ipa_config[11];
volatile uint32_t native_ipa_history[12][12];
volatile int32_t native_ipa_complete[18];
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));
volatile uint32_t native_ipa_entries[QCOM_SMP2P_MAX_ENTRIES][5];
char native_modem_text[128];
}

#include "MarbleCellularService.inc"
#include "MarbleFirmwareWatch.inc"

// The MPSS worker publishes this receive hook after WDS and ifnet are ready.
namespace {
void (*gDataReceiver)(uint32_t mux, const uint8_t *ip, uint32_t length, uint32_t ip_version);
}
extern "C" void coachz_modem_data_receiver(void (*receiver)(uint32_t, const uint8_t *, uint32_t, uint32_t)) {
    gDataReceiver = receiver;
}

namespace {
enum Stage {
    StWait = 1, StMapped = 2, StFirmware = 3, StRmtfs = 4, StSmp2p = 5, StLoadState = 6,
    StRails = 7, StLoaded = 8, StStarted = 9, StReady = 10, StGlink = 11, StQrtr = 12,
};

constexpr uint64_t kSmem = 0x80900000, kSmemSize = 0x200000, kMutex = 0x1f40000 + 3 * 0x1000;
constexpr uint64_t kRscDrv = 0x17a20000, kRscTcs = 0xd00, kCmdDb = 0x80860000, kCmdDbSize = 0x20000;
constexpr uint64_t kModemBase = 0x8bc00000, kModemSize = 0x13200000;
constexpr uint32_t kPasModem = 4, kRemotePid = 1;
constexpr uint32_t kItemIn = 435, kItemOut = 428, kItemCrash = 421;
constexpr uint32_t kItemGlinkDesc = 478, kItemGlinkTx = 479, kItemGlinkRx = 480;
constexpr uint32_t kGlinkFifo = 0x8000;
constexpr uint32_t kIpcrtrIntentSize = 0x4400, kIpcrtrIntentCount = 8;
constexpr uint32_t kFatal = 1u << 0, kReady = 1u << 1, kHandover = 1u << 2, kStopAck = 1u << 3;
constexpr uint32_t kEvSmp2p = 1, kEvGlink = 2, kEvSend = 4;
constexpr uint32_t kRmtfsMemSize = 0x280000;  // 2.5 MiB from marble_live.dts qcom,rmtfs_sharedmem@0
constexpr uint32_t kLocalNode = 1, kLocatorPort = 1, kRmtfsPort = 2;
constexpr uint32_t kRmtfsService = 14u, kRmtfsInstance = 1u;
constexpr uint32_t kQrtrMaxPacket = 0x4400u;
constexpr unsigned kTxQueueSlots = 64;

constexpr const char *kModemFwPath = "/private/var/marble/modem/modem.mbn";

struct Window { IOMemoryMap *map; volatile uint8_t *va; };
bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
void unmap(Window &w) { if (w.map) w.map->release(); w = {}; }
uint32_t rd(const Window &w, uint64_t at) { return *reinterpret_cast<volatile uint32_t *>(w.va + at); }
void wr(const Window &w, uint64_t at, uint32_t value) { *reinterpret_cast<volatile uint32_t *>(w.va + at) = value; __asm__ volatile("dsb sy" ::: "memory"); }

void note(const char *prefix, const char *text) {
    size_t at = 0;
    for (; prefix[at] && at < sizeof native_modem_text - 1; ++at) native_modem_text[at] = prefix[at];
    for (size_t i = 0; text[i] && at < sizeof native_modem_text - 1; ++i) native_modem_text[at++] = text[i];
    native_modem_text[at] = 0;
}
void fail(int step, int error) {
    printf("MarbleModem fail stage=%d error=%d\n", step, error);
    native_modem_stats[1] = error;
    native_modem_stats[0] = -step;
}
void stage(int value) {
    if (native_modem_stats[0] != value) printf("MarbleModem stage=%d\n", value);
    native_modem_stats[0] = value;
}

void cleanToPoc(const void *start, size_t length) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1); a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

Window gSmemW, gMutex, gRsc;
QcomSmem gSmem;
QcomSmemPartition gPart;
QcomSmp2p gP2p;
int gStopEntry = -1;
QcomGlink gGlink;
QcomGlinkChannel *gIpcrtr;
uint8_t *gIpcrtrStorage;
bool gGlinkStarted;
QcomRscLayout gLayout;
QcomRpmhResource gCx, gMx;
volatile uint32_t gPending, gSmp2pGeneration;
uint32_t gSlave;
bool gHandedOver;
bool gBasebandClassesInited;
bool gBasebandConfigured;
bool xiguaOwner, xiguaAdmitted;
uint64_t xiguaEpoch=1;

void wake(uint32_t bits) {
    __atomic_fetch_or(&gPending, bits, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gPending);
}

void mpssIrq(uint32_t signal, void *) {
    uint32_t bits = 0;
    if (signal == QCOM_IPCC_SIGNAL_SMP2P) {
        __atomic_fetch_add(&gSmp2pGeneration, 1, __ATOMIC_RELEASE);
        bits |= kEvSmp2p;
    } else if (signal == QCOM_IPCC_SIGNAL_GLINK_QMP) {
        bits |= kEvGlink;
    }
    native_modem_stats[2] = native_modem_stats[2] + 1;
    if (bits) wake(bits);
}

void kickGlink(void *) { marble_adsp_ring_ipcc(QCOM_IPCC_CLIENT_MPSS, QCOM_IPCC_SIGNAL_GLINK_QMP); }
void kickSmp2p() { marble_adsp_ring_ipcc(QCOM_IPCC_CLIENT_MPSS, QCOM_IPCC_SIGNAL_SMP2P); }

uint32_t waitEvents(uint32_t ms) {
    uint32_t bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) return bits;
    assert_wait_timeout((event_t)&gPending, THREAD_UNINT, ms, kMillisecondScale);
    bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) { clear_wait(current_thread(), THREAD_AWAKENED); return bits; }
    thread_block(THREAD_CONTINUE_NULL);
    return __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
}

// ---- SMEM ----
bool lockSmem() {
    for (unsigned i = 0; i < 1000; ++i) {
        wr(gMutex, 0, 1);
        if (rd(gMutex, 0) == 1) return true;
        IODelay(10);
    }
    return false;
}
void unlockSmem() { wr(gMutex, 0, 0); }
int allocItem(uint16_t item, uint32_t size) {
    if (!lockSmem()) return -16;
    const int rc = qcom_smem_alloc(&gSmem, &gPart, item, size);
    unlockSmem();
    return rc == QcomSmemExists ? 0 : rc;
}
volatile uint8_t *item(uint16_t id, uint32_t *size) {
    uint32_t at = 0, bytes = 0;
    if (qcom_smem_find(&gSmem, &gPart, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return gSmemW.va + at;
}

void readCrashReason() {
    QcomSmemPartition global;
    uint32_t at = 0, size = 0;
    if (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) ||
        qcom_smem_find(&gSmem, &global, kItemCrash, &at, &size) || !size)
        return;
    char text[96];
    size_t n = 0;
    for (; n < sizeof text - 1 && n < size; ++n) {
        const char c = (char)gSmemW.va[at + n];
        if (!c) break;
        text[n] = c >= 32 && c < 127 ? c : '.';
    }
    text[n] = 0;
    if (n) {
        note("crash: ", text);
        IOLog("MarbleModem crash: %s\n", text);
    }
}

// ---- SCM ----
struct ScmResult { int64_t x0; uint64_t x1; };
ScmResult scmCall(uint32_t svc, uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c, uint64_t d = 0) {
    ScmResult result = {-1, 0};
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t function = qcom_scm_fn(svc, command), session = 0;
        unsigned resumes = 0;
        for (;;) {
            register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = arginfo, x2 __asm__("x2") = a, x3 __asm__("x3") = b,
                              x4 __asm__("x4") = c, x5 __asm__("x5") = d, x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            result = {(int64_t)x0, x1};
            if ((int64_t)x0 != QCOM_SCM_INTERRUPTED || ++resumes > 100000) break;
            function = QCOM_SCM_INTERRUPTED;
            session = x6;
        }
        if (result.x0 != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    native_modem_stats[14] = (int32_t)result.x0;
    native_modem_stats[15] = (int32_t)result.x1;
    return result;
}
bool scmOk(const ScmResult &r) { return r.x0 == 0 && r.x1 == 0; }

// Assigns [phys, phys + size) from VMID_HLOS (3) to VMID_HLOS (3) + VMID_MSS_MSA (15) with RW perms.
// Uses < 4 GiB scratch page 0x9ee04000 inside unused cvp_region@9ee00000 for ArgsBuf.
int scmAssignRmtfs(uint64_t phys, uint64_t size) {
    struct MemRegion { uint64_t addr, size; };
    struct VmPerm { uint32_t vmid, perm; uint64_t ctx; uint32_t ctx_size, pad; };
    struct ArgsBuf {
        MemRegion src;
        uint32_t src_vmid;
        uint32_t pad0;
        VmPerm dst[2];
        uint64_t ext[4];
    };
    constexpr uint64_t kAssignArgsPhys = 0x9ee04000ULL;
    Window w = {};
    if (!mapWindow(w, kAssignArgsPhys, 0x4000, kIOMapWriteCombineCache)) return -12;
    ArgsBuf local = {};
    local.src = {phys, size};
    local.src_vmid = 3;  // VMID_HLOS
    local.dst[0] = {3, 6, 0, 0, 0};   // VMID_HLOS, READ|WRITE
    local.dst[1] = {15, 6, 0, 0, 0};  // VMID_MSS_MSA, READ|WRITE
    local.ext[0] = sizeof(local.src_vmid);
    local.ext[1] = kAssignArgsPhys + offsetof(ArgsBuf, dst);
    local.ext[2] = sizeof(local.dst);
    local.ext[3] = 0;
    const uint8_t *srcBytes = reinterpret_cast<const uint8_t *>(&local);
    for (size_t i = 0; i < sizeof(ArgsBuf); ++i) w.va[i] = srcBytes[i];
    __asm__ volatile("dsb sy" ::: "memory");
    const ScmResult r = scmCall(QCOM_SCM_SVC_MP, QCOM_SCM_MP_ASSIGN, QCOM_SCM_MP_ASSIGN_PARAM_ID,
                                kAssignArgsPhys + offsetof(ArgsBuf, src), sizeof(local.src),
                                kAssignArgsPhys + offsetof(ArgsBuf, src_vmid), kAssignArgsPhys + offsetof(ArgsBuf, ext));
    unmap(w);
    return scmOk(r) ? 0 : (r.x0 ? (int)r.x0 : (int)r.x1);
}

// ---- RPMh proxy votes (active TCS 2: WiFi uses 0, ADSP uses 1) ----
bool readCmdDb(uint8_t *copy) {
    Window db = {};
    if (!mapWindow(db, kCmdDb, kCmdDbSize)) return false;
    for (uint64_t i = 0; i < kCmdDbSize; i += 4) { const uint32_t w = rd(db, i); memcpy(copy + i, &w, 4); }
    unmap(db);
    return true;
}

int voteOneRpmh(uint32_t address, uint32_t value) {
    constexpr unsigned kTcs = 2;
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gLayout, kTcs, &address, &value, 1, writes, 16);
    if (!n) return -22;
    for (unsigned i = 0; i < n; ++i) wr(gRsc, kRscTcs + writes[i].offset, writes[i].value);
    const uint64_t statusOff = kRscTcs + (uint64_t)kTcs * gLayout.tcs_stride + gLayout.cmd_msgid + 0xc;
    bool done = false;
    for (unsigned tries = 0; tries < 100; ++tries) {
        if (rd(gRsc, statusOff) & (1u << 16)) { done = true; break; }
        IOSleep(1);
    }
    const unsigned m = qcom_rpmh_finish(&gLayout, kTcs, writes, 16);
    for (unsigned i = 0; i < m; ++i) wr(gRsc, kRscTcs + writes[i].offset, writes[i].value);
    return done ? 0 : -60;
}

// Vendor IPA 5.1 uses item 497 in the AP/MPSS partition, identity mapped
// by the AP context. Preserve pre-existing contents across subsystem restarts.
void prepareIpaDomain() {
    volatile int32_t *v = native_ipa_domain;
    v[0] = 1;
    if (native_ipa_probe[3] != 0x10141024 || native_ipa_probe[4] != 0xa00) return;
    constexpr uint32_t bytes = 0x9000;
    uint32_t at = 0, size = 0;
    if (!lockSmem()) { v[1] = -EBUSY; return; }
    int rc = qcom_smem_alloc(&gSmem, &gPart, 497, bytes);
    v[2] = rc;
    if (!rc || rc == QcomSmemExists)
        rc = qcom_smem_find(&gSmem, &gPart, 497, &at, &size);
    unlockSmem();
    if (rc || size != bytes || at > kSmemSize - bytes) {
        v[1] = rc ? rc : -EINVAL;
        return;
    }
    v[0] = 2;
    v[3] = at; v[4] = size;
    Window w = {};
    if (!mapWindow(w, MARBLE_APPS_SMMU_BASE, MARBLE_APPS_SMMU_SIZE)) {
        v[1] = -ENOMEM;
        return;
    }
    // Allocation survey only. Re-select under serialization before routing.
    const marble_apps_smmu_io io = {&w,
        [](void *p, uint32_t o) -> uint32_t { return rd(*static_cast<Window *>(p), o); },
        [](void *, uint32_t, uint32_t) {}};
    const uint16_t sids[] = {0x5c0, 0x5c2};
    marble_apps_smmu_domain d = {};
    rc = marble_apps_smmu_pick(&io, sids, nullptr, 2, &d);
    v[1] = rc; v[5] = d.bank; v[6] = d.asid; v[7] = d.free_slots;
    v[8] = d.id0; v[9] = d.id1; v[10] = d.id2; v[11] = d.exhausted;
    v[0] = rc ? 3 : 4;
    unmap(w);
}

// Keep the DMA aperture and its inactive page tables in one wired allocation.
// No stream is routed until a fresh lease and fault handling are installed.
struct IpaDma {
    IOBufferMemoryDescriptor *owner;
    ArmSmmu4KRange ranges[3];
    ArmSmmu4KConfig config;
    ArmSmmu4KResult tables;
    ArmSmmu4KContextImage image;
    uint8_t request[208];
} ipaDma = {};

int buildIpaDma() {
    if (native_ipa_domain[0] != 4 || native_ipa_domain[1] || ipaDma.owner) return -EINVAL;
    const unsigned arena = native_xigua_wan[0] ? unsigned(MwArena) : 0x40000u;
    const unsigned pages = 8, total = arena + pages * 4096;
    if (((native_ipa_domain[10] >> 4) & 15) != 1) return -ENOTSUP;
    constexpr uint64_t limit = UINT64_C(1) << 36;
    auto *owner = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
        total, (limit - 1) & ~UINT64_C(4095));
    if (!owner) return -ENOMEM;
    if (owner->prepare() != kIOReturnSuccess) { owner->release(); return -EIO; }
    IOByteCount length = 0;
    const uint64_t pa = owner->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    auto *va = static_cast<uint8_t *>(owner->getBytesNoCopy());
    auto &d = ipaDma;
    int rc = -EINVAL;
    do {
        if (!va || length < total || pa > limit - total ||
            marble_ipa_ap_ranges(d.ranges, pa, arena, native_ipa_domain[3], native_ipa_domain[4])) break;
        native_ipa_dma[0] = 1;
        memset(va, 0, total);
        d.config = {32, 36, pa + arena, arena/4096+12};
        rc = ArmSmmu4KBuild(&d.config, d.ranges, 3, reinterpret_cast<uint64_t *>(va + arena), pages, &d.tables);
        if (rc) break;
        native_ipa_dma[0] = 2;
        native_ipa_dma[2] = (int)d.tables.table_pages;
        native_ipa_dma[3] = (int)d.tables.leaf_pages;
        ArmSmmu4KContextConfig ctx = {};
        ctx.lower = &d.config; ctx.lower_tables = &d.tables;
        ctx.id0 = native_ipa_domain[8]; ctx.id2 = native_ipa_domain[10];
        ctx.asid = native_ipa_domain[6];
        rc = ArmSmmu4KEncodeContext(&ctx, &d.image);
        if (rc) break;
        native_ipa_dma[0] = 3;
        const size_t n = marble_ipa_init_request(d.request, sizeof d.request, 1,
            native_ipa_probe[3], native_ipa_probe[4], CI_PLATFORM_MSM_ANDROID,
            native_ipa_domain[4], (uint32_t)kSmem + native_ipa_domain[3]);
        if (n != 189) { rc = -EINVAL; break; }
        native_ipa_dma[4] = (int)n;
        native_ipa_dma[5] = (int)d.ranges[2].bytes;
        native_ipa_dma[6] = arena;
        cleanToPoc(va, total);
        d.owner = owner;
        native_ipa_dma[0] = 4;
        return 0;
    } while (false);
    owner->complete(); owner->release();
    return rc;
}

// AP only. No GSI channels have been allocated and MPSS is still in reset.
// Keep the bank, descriptor, and MMIO mapping for the lifetime of this boot.
Window ipaSmmu = {};
marble_apps_smmu_domain ipaAp = {};
ArmSmmu4KContextConfig ipaCtx = {};
void ipaFault(void *) {
    const uint32_t cb = (ipaAp.pages + ipaAp.bank) * 4096;
    armcpu_spi_mask(32 + 97 + ipaAp.bank, true);
    native_ipa_ap[9] = rd(ipaSmmu, cb + 0x58);
    native_ipa_ap[10] = rd(ipaSmmu, cb + 0x68);
    __atomic_add_fetch(&native_ipa_ap[11], 1, __ATOMIC_RELEASE);
}
const ArmSmmu4KIo ipaIo = {
    nullptr, MARBLE_APPS_SMMU_SIZE,
    [](void *, size_t o, uint32_t *v) {
        if ((o & 3) || o > MARBLE_APPS_SMMU_SIZE-4) return 1;
        *v = rd(ipaSmmu,o); return 0;
    },
    [](void *, size_t o, uint64_t *v) {
        if ((o & 7) || o > MARBLE_APPS_SMMU_SIZE-8) return 1;
        *v = *reinterpret_cast<volatile uint64_t *>(ipaSmmu.va+o); return 0;
    },
    [](void *, size_t o, uint32_t v) {
        if ((o & 3) || o > MARBLE_APPS_SMMU_SIZE-4) return 1;
        wr(ipaSmmu,o,v); return 0;
    },
    [](void *, size_t o, uint64_t v) {
        if ((o & 7) || o > MARBLE_APPS_SMMU_SIZE-8) return 1;
        *reinterpret_cast<volatile uint64_t *>(ipaSmmu.va+o) = v;
        __asm__ volatile("dsb sy" ::: "memory"); return 0;
    },
    [](void *) { __asm__ volatile("dsb sy" ::: "memory"); return 0; }
};
int observeIpaAp() {
    ArmSmmu4KProgramResult res = {};
    int rc = ArmSmmu4KObserveOwnedContext(&ipaIo, ipaAp.bank, &ipaCtx, &res);
    if (!rc && ipaAp.routed) {
        const unsigned slot = ipaAp.slots[0];
        if (rd(ipaSmmu,0x800+slot*4) != 0x800005c0u ||
            rd(ipaSmmu,0xc00+slot*4) != ipaAp.bank) rc = -EIO;
    }
    if (!rc && __atomic_load_n(&native_ipa_ap[11], __ATOMIC_ACQUIRE)) rc = -EIO;
    native_ipa_ap[12] = rc;
    native_ipa_ap[13] = native_ipa_ap[13] + 1;
    return rc;
}
int activateIpaAp() {
    auto *v = native_ipa_ap;
    if (!ipaDma.owner || native_ipa_dma[0] != 4 || !armcpu_spi_attach || !armcpu_spi_mask)
        return -EINVAL;
    if (native_ipa_domain[2] != 0) return -EBUSY;
    v[0] = 1;
    auto *stats = reinterpret_cast<volatile uint32_t *>(gSmemW.va + native_ipa_domain[3]);
    if (marble_ipa_stats_init(stats, native_ipa_domain[4])) return -EINVAL;
    __asm__ volatile("dsb sy" ::: "memory");
    v[2] = stats[0];
    if (v[2] != 12 || !mapWindow(ipaSmmu, MARBLE_APPS_SMMU_BASE, MARBLE_APPS_SMMU_SIZE)) return -EIO;
    const marble_apps_smmu_io io = {nullptr,
        [](void *, uint32_t o) -> uint32_t { return rd(ipaSmmu,o); },
        [](void *, uint32_t o, uint32_t x) { wr(ipaSmmu,o,x); }};
    const uint16_t sid = 0x5c0;
    int rc = marble_apps_smmu_pick(&io, &sid, nullptr, 1, &ipaAp);
    if (rc) return rc;
    // The first 22 context SPIs in marble_live.dtb are contiguous.
    if (ipaAp.bank >= 22 || ipaAp.bank != (unsigned)native_ipa_domain[5] ||
        ipaAp.asid != (unsigned)native_ipa_domain[6]) return -EBUSY;
    v[3] = ipaAp.bank; v[4] = ipaAp.asid; v[5] = ipaAp.slots[0];
    v[0] = 2;
    rc = armcpu_spi_attach(32 + 97 + ipaAp.bank, false, ipaFault, nullptr, nullptr, nullptr);
    if (rc) return rc;
    marble_apps_smmu_domain check = {};
    if (marble_apps_smmu_pick(&io, &sid, nullptr, 1, &check) ||
        check.bank != ipaAp.bank || check.asid != ipaAp.asid || check.slots[0] != ipaAp.slots[0])
        return -EBUSY;
    ipaCtx.lower = &ipaDma.config; ipaCtx.lower_tables = &ipaDma.tables;
    ipaCtx.id0 = ipaAp.id0; ipaCtx.id2 = ipaAp.id2; ipaCtx.asid = ipaAp.asid;
    ArmSmmu4KProgramResult res = {};
    v[0] = 3;
    rc = ArmSmmu4KProgramDisabledContext(&ipaIo, ipaAp.bank, &ipaCtx, 100000, &res);
    v[6] = res.phase; v[7] = res.tlb_synchronized; v[8] = res.enabled;
    if (rc) return rc;
    v[0] = 4;
    if (observeIpaAp() || (rd(ipaSmmu,0x800+ipaAp.slots[0]*4) & 0x80000000u)) return -EBUSY;
    rc = marble_apps_smmu_route(&io,&ipaAp);
    if (rc) return rc;
    v[0] = 5;
    rc = observeIpaAp();
    if (!rc) v[0] = 6;
    return rc;
}

// Only EE0 AP rings. Allocate and verify in the stopped state. No START,
// doorbell, or payload DMA until endpoint configuration is complete.
Window ipaGsi = {};
MarbleGsiRing ipaRings[4] = {};
int allocateGsiRing(const MarbleGsiRing &r, bool event) {
    const unsigned id = event ? r.event : r.channel;
    const unsigned base = event ? r.ev_context : r.ch_context;
    const uint32_t *words = event ? r.completion : r.transfer;
    auto *v = native_ipa_gsi;
    v[5] = event; v[6] = id;
    if (marble_gsi_state(rd(ipaGsi,base)) || observeIpaAp()) return -EBUSY;
    // Poll the per-source completion latch with the top-level interrupt
    // masked. A context transition alone need not retire the command.
    const unsigned src = event ? 0x2509c : 0x25090;
    const uint32_t bit = 1u<<id;
    const uint32_t saved = rd(ipaGsi,src+4);
    auto *q = native_ipa_irq;
    q[0] = rd(ipaGsi,0x25088);
    const uint32_t typeBit = event ? 2u : 1u;
    const uint32_t original = q[0];
    if (rd(ipaGsi,src)&bit) return -EBUSY;
    wr(ipaGsi,0x25088,original & ~typeBit);
    if (rd(ipaGsi,0x25088)&typeBit) {
        wr(ipaGsi,0x25088,original);
        return -EIO;
    }
    wr(ipaGsi,src+8,bit);
    wr(ipaGsi,src+4,saved|bit);
    q[1] = rd(ipaGsi,src+4);
    if (!(q[1]&bit)) {
        wr(ipaGsi,src+4,saved);
        wr(ipaGsi,0x25088,original);
        return -EIO;
    }
    wr(ipaGsi,event ? MGEvCmd : MGChCmd,id);
    unsigned retry=0;
    for (; retry<2000; ++retry) {
        q[2] = rd(ipaGsi,src);
        v[7] = rd(ipaGsi,base);
        if ((q[2]&bit) && marble_gsi_state(v[7])) break;
        if (retry<100) IODelay(5); else IOSleep(1);
    }
    q[3] = retry;
    q[4] = rd(ipaGsi,0x25200);
    q[5] = rd(ipaGsi,0x25240);
    q[6] = rd(ipaGsi,0x25080);
    q[7] = rd(ipaGsi,MGStatus);
    q[8] = rd(ipaGsi,0x25090);
    q[9] = rd(ipaGsi,0x2509c);
    wr(ipaGsi,src+8,bit);
    q[10] = rd(ipaGsi,src);
    wr(ipaGsi,src+4,saved);
    wr(ipaGsi,0x25088,original);
    if (rd(ipaGsi,0x25088)!=original) return -EIO;
    if (retry==2000) return -ETIMEDOUT;
    if (marble_gsi_state(v[7])!=1 || (q[10]&bit)) return -EIO;
    q[11] = q[11]+1;
    v[event ? 8 : 9] |= 1u<<id;
    for (unsigned k=0; k<4; ++k) wr(ipaGsi,base+4*k,words[k]);
    for (unsigned k=0; k<4; ++k) {
        const uint32_t word = rd(ipaGsi,base+4*k);
        // EE, ID and state are hardware-owned in context word 0.
        const uint32_t mask = k ? 0xffffffffu : 0xff0000ffu;
        if ((word & mask) != words[k] || (!k && marble_gsi_state(word)!=1)) {
            v[10] = k; v[11] = word; v[12] = words[k];
            return -EIO;
        }
    }
    return observeIpaAp();
}
int prepareGsiRings() {
    auto *v = native_ipa_gsi;
    if (native_ipa_ap[0]!=6 || native_ipa_ap[1] || observeIpaAp()) return -EINVAL;
    if (!mapWindow(ipaGsi,0x03e04000,0x26000)) return -ENOMEM;
    v[0]=1;
    const unsigned channels = rd(ipaGsi,MGParam2)&255;
    const unsigned events = rd(ipaGsi,MGParam4)&255;
    v[2]=channels; v[3]=events;
    if (!(rd(ipaGsi,MGStatus)&1) || channels!=28) return -ENOTSUP;
    for (unsigned i=0;i<4;++i) {
        auto &r=ipaRings[i];
        if (marble_gsi_ring(&r,i,channels,events,native_ipa_dma[6])) return -EINVAL;
        v[13] |= marble_gsi_state(rd(ipaGsi,r.ev_context))<<(4*i);
        v[14] |= marble_gsi_state(rd(ipaGsi,r.ch_context))<<(4*i);
    }
    if (v[13] || v[14]) return -EBUSY;
    v[0]=2;
    for (unsigned i=0;i<4;++i) {
        v[4]=i;
        int rc = allocateGsiRing(ipaRings[i],true);
        if (!rc) rc = allocateGsiRing(ipaRings[i],false);
        if (rc) return rc;
        v[15]=i+1;
    }
    v[0]=3;
    return 0;
}

Window ipaConfig = {};
static int ipaClockTimers() {
    auto *v=native_xigua_timers;
    v[1]=rd(ipaConfig,0x4ac);v[2]=rd(ipaConfig,0x4b0);v[3]=rd(ipaConfig,0x4b4);
    wr(ipaConfig,0x4ac,MwTimestamp);
    wr(ipaConfig,0x4b4,MwGranularity);
    if (v[2]&(1u<<31)) wr(ipaConfig,0x4b0,mwDivider(v[2],false));
    wr(ipaConfig,0x4b0,mwDivider(v[2],true));
    v[4]=rd(ipaConfig,0x4ac);v[5]=rd(ipaConfig,0x4b0);v[6]=rd(ipaConfig,0x4b4);
    v[7]=v[4]==MwTimestamp && v[5]==mwDivider(v[2],true) && v[6]==MwGranularity;
    return v[7]?0:-EIO;
}
// ipa_utils.c IPA_5_1 non-APQ: byte lanes X min/max, Y min/max.
int ipaResources() {
    static const uint32_t src[5][3] = {
        {0x0c07,0,0x3f003f01},{0x1515,0,0x0a0a},{0x2121,0,0x1414},
        {0x3f00,0x3f003f00,0x3f003f01},{0x2626,0,0x1010}
    };
    static const uint32_t dst[3][4] = {
        {0x05050606,0,0,0x2727},{0x03000300,0,0,0},{0x3f003f00,0,0,0}
    };
    auto *v=native_ipa_rsrc;
    v[0]=rd(ipaConfig,0x500); v[1]=rd(ipaConfig,0x600);
    for (unsigned i=0;i<8;++i) {
        for (unsigned j=0;j<(i<5 ? 3u : 4u);++j) {
            const unsigned off=(i<5 ? 0x500+i*32 : 0x600+(i-5)*32)+j*4;
            const uint32_t value=i<5 ? src[i][j] : dst[i-5][j];
            wr(ipaConfig,off,value);
            const uint32_t got=rd(ipaConfig,off);
            if (got!=value) { v[3]=off; v[4]=value; v[5]=got; return -EIO; }
            v[2]=v[2]+1;
        }
    }
    wr(ipaConfig,0x6a0,0x41); wr(ipaConfig,0x6a4,0x10);
    v[6]=rd(ipaConfig,0x6a0); v[7]=rd(ipaConfig,0x6a4);
    return 0;
}
void ipaCommandSnapshot() {
    auto *v=native_ipa_rsrc;
    const auto &r=ipaRings[0];
    v[8]=rd(ipaGsi,r.ch_context); v[9]=rd(ipaGsi,r.ch_context+0x18);
    v[10]=rd(ipaGsi,r.ch_context+0x10); v[11]=rd(ipaGsi,r.ev_context+0x10);
    v[12]=rd(ipaConfig,0x1700); v[13]=rd(ipaConfig,0x1764);
    v[14]=rd(ipaGsi,0x25200); v[15]=rd(ipaGsi,0x25240);
}
int ipaCommandTest(bool resources) {
    auto *v = native_ipa_cmd;
    if (native_ipa_gsi[0]!=3 || native_ipa_gsi[1] || observeIpaAp()) return -EINVAL;
    if (!mapWindow(ipaConfig,0x03f40000,0x15000)) return -ENOMEM;
    v[0]=1;
    auto *ram = reinterpret_cast<volatile uint32_t *>(ipaConfig.va+0x10000);
    v[2]=marble_ipa_sram_guards(ram,0x5000,rd(ipaConfig,0),rd(ipaConfig,0x40),1);
    if (v[2]) return -EIO;
    if (native_xigua_timers[0] && ipaClockTimers()) return -EIO;
    if (resources && ipaResources()) return -EIO;
    v[0]=2;
    const auto &r=ipaRings[0];
    const unsigned ep=0x1000+128*r.endpoint;
    if (r.channel!=12 || r.endpoint!=14 || r.event!=0 ||
        marble_gsi_state(rd(ipaGsi,r.ch_context))!=1) return -EINVAL;
    // IPA DMA mode to AP LAN consumer 16, DMA-only sequencer, UL group 0.
    const unsigned offsets[]={8,12,16,20,32,36,52,56,60,64};
    for (unsigned o : offsets) wr(ipaConfig,ep+o,o==32 ? 0x103 : 0);
    v[3]=rd(ipaConfig,ep+32);
    if ((v[3]&0xff7)!=0x103) return -EIO;
    v[0]=3;
    for (const auto &ring : ipaRings) {
        wr(ipaGsi,ring.ch_context+0x48,marble_gsi_qos(&ring));
        wr(ipaGsi,ring.ev_context+0x20,1u<<16);
        for (unsigned o=0x24;o<=0x34;o+=4) wr(ipaGsi,ring.ev_context+o,0);
        wr(ipaGsi,ring.ev_db+4,0);
        wr(ipaGsi,ring.ev_db,marble_gsi_event_prime(&ring));
    }
    v[4]=rd(ipaGsi,r.ch_context+0x48);
    v[5]=rd(ipaGsi,r.ev_context+0x18);
    if (observeIpaAp()) return -EIO;
    v[0]=4;
    const uint32_t mask=rd(ipaGsi,0x25088), bit=1u<<r.channel;
    wr(ipaGsi,0x25088,mask&~1u);
    wr(ipaGsi,MGChClear,bit);
    wr(ipaGsi,MGChCmd,(1u<<24)|r.channel);
    for (unsigned i=0;i<500;++i) {
        v[6]=rd(ipaGsi,0x25090);
        v[7]=marble_gsi_state(rd(ipaGsi,r.ch_context));
        if ((v[6]&bit) && v[7]==2) break;
        IOSleep(1);
    }
    wr(ipaGsi,MGChClear,bit);
    wr(ipaGsi,0x25088,mask);
    if (v[7]!=2 || !(v[6]&bit)) return -ETIMEDOUT;
    v[0]=5;
    auto *a=static_cast<uint32_t *>(ipaDma.owner->getBytesNoCopy());
    // REGISTER_WRITE with zero value mask is the vendor NOP. 16-byte payload.
    memset(a+0x8000/4,0,16);
    a[0]=r.transfer[2]+0x8000; a[1]=0; a[2]=12; a[3]=0x30600;
    cleanToPoc(a+0x8000/4,16); cleanToPoc(a,16);
    if (observeIpaAp()) return -EIO;
    wr(ipaGsi,r.ch_db+4,0);
    wr(ipaGsi,r.ch_db,r.transfer[2]+16);
    v[0]=6;
    for (unsigned i=0;i<500;++i) {
        v[8]=rd(ipaGsi,r.ch_context+0x10);
        v[9]=rd(ipaGsi,r.ev_context+0x10);
        if ((uint32_t)v[9]==r.completion[2]+16 || native_ipa_ap[11]) break;
        IOSleep(1);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    auto *ev=reinterpret_cast<volatile uint32_t *>(a+4096/4);
    for (unsigned k=0;k<4;++k) v[10+k]=ev[k];
    v[14]=rd(ipaGsi,0x25200); v[15]=rd(ipaGsi,0x25240);
    v[16]=marble_ipa_sram_guards(ram,0x5000,rd(ipaConfig,0),rd(ipaConfig,0x40),0);
    v[17]=observeIpaAp();
    if (v[16] || v[17] || (v[14]&1)) return -EIO;
    if ((uint32_t)v[9]!=r.completion[2]+16) return -ETIMEDOUT;
    if ((uint32_t)v[10]!=r.transfer[2] || v[11] || ((uint32_t)v[13]>>24)!=r.channel ||
        ((uint32_t)v[12]>>24)!=2) return -EIO;
    wr(ipaGsi,r.ev_db,r.completion[2]);
    v[0]=7;
    return 0;
}

int initIpaTables() {
    auto *v=native_ipa_init;
    if (native_ipa_cmd[0]!=7 || native_ipa_cmd[1] || observeIpaAp()) return -EINVAL;
    const auto &r=ipaRings[0];
    auto *a=static_cast<uint32_t *>(ipaDma.owner->getBytesNoCopy());
    auto *ram=reinterpret_cast<volatile uint32_t *>(ipaConfig.va+0x10000);
    MarbleIpaImmediate cmd[7]={};
    if (marble_ipa_tables(reinterpret_cast<uint64_t *>(a),0x40000,cmd)) return -EINVAL;
    cleanToPoc(a+0x9000/4,0x2000);
    v[0]=1;
    for (unsigned slot=1;slot<=7;++slot) {
        v[2]=slot; v[3]=cmd[slot-1].opcode;
        if (marble_ipa_table_tre(a,0x40000,slot,cmd+slot-1)) return -EINVAL;
        cleanToPoc(a+0x8000/4+8*slot,32); cleanToPoc(a+4*slot,16);
        const unsigned next=(slot+1)*16;
        wr(ipaGsi,r.ch_db,r.transfer[2]+next);
        for (unsigned i=0;i<500;++i) {
            v[4]=rd(ipaGsi,r.ev_context+0x10);
            if ((uint32_t)v[4]==r.completion[2]+next || native_ipa_ap[11]) break;
            IOSleep(1);
        }
        __asm__ volatile("dsb sy" ::: "memory");
        auto *ev=reinterpret_cast<volatile uint32_t *>(a+4096/4+4*slot);
        v[5]=ev[0]; v[6]=ev[2]>>24; v[7]=ev[3]>>24;
        if (observeIpaAp() || (rd(ipaGsi,0x25200)&1)) return -EIO;
        if ((uint32_t)v[4]!=r.completion[2]+next) return -ETIMEDOUT;
        if (ev[0]!=r.transfer[2]+16*slot || ev[1] || v[6]!=2 || v[7]!=12) return -EIO;
        wr(ipaGsi,r.ev_db,r.completion[2]+16*slot);
        if (slot==2) wr(ipaConfig,0x478,0x1b40);
        v[8]=marble_ipa_sram_guards(ram,0x5000,rd(ipaConfig,0),rd(ipaConfig,0x40),0);
        if (v[8]) return -EIO;
    }
    v[0]=2;
    for (unsigned i=3;i<7;++i) {
        const uint64_t fields=cmd[i].data[1];
        const unsigned start=(unsigned)(cmd[i].data[0]-0x20000000);
        for (unsigned shift=12;shift<=40;shift+=28) {
            const unsigned off=(fields>>shift)&65535;
            for (unsigned j=0;j<(fields&4095);j+=4) {
                if (ram[(off+j)/4]!=a[(start+j)/4]) {
                    v[9]=off+j; v[10]=ram[(off+j)/4]; v[11]=a[(start+j)/4]; return -EIO;
                }
            }
        }
    }
    v[0]=3;
    return 0;
}

// Read capability registers only. Addresses come from marble_live.dtb
// (ipa-base + ipa-cfg-offset, gsi-base) and the upstream IPA/GSI v5 layout.
void probeIpa() {
    const ScmResult supported = scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED,
                                        qcom_scm_args(1, 0, 0, 0), MARBLE_IPA_PAS_ID, 0, 0);
    native_ipa_probe[0] = 1;
    native_ipa_probe[1] = (uint32_t)supported.x0;
    native_ipa_probe[2] = (uint32_t)supported.x1;
    Window cfg = {};
    if (mapWindow(cfg, 0x03e00000ull + 0x140000, 0x1000)) {
        native_ipa_probe[0] = 2;
        native_ipa_probe[3] = rd(cfg, 0);
        native_ipa_probe[4] = rd(cfg, 0x40);
        native_ipa_probe[5] = rd(cfg, 0x2c);
        native_ipa_probe[0] = 3;
    }
    unmap(cfg);
    if (!native_ipa_probe[3] || native_ipa_probe[3] == UINT32_MAX) return;
    Window gsi = {};
    if (mapWindow(gsi, 0x03e04000ull + 0x25000, 0x1000)) {
        native_ipa_probe[0] = 4;
        native_ipa_probe[6] = rd(gsi, 0);
        native_ipa_probe[7] = rd(gsi, 0x40);
        native_ipa_probe[0] = 5;
    }
    unmap(gsi);
}

int voteMssRail(uint32_t mssIdx) {
    if (!gMx.address) return 0;
    return voteOneRpmh(gMx.address, mssIdx);
}

// ---- VFS firmware reader ----
struct FwFile { vnode_t vp; vfs_context_t ctx; uint64_t size; };
int fwRead(void *context, uint64_t offset, void *to, size_t length) {
    FwFile *f = static_cast<FwFile *>(context);
    if (!f || !f->vp || offset > f->size || length > f->size - offset) return EINVAL;
    int resid = 0;
    int err = vn_rdwr(UIO_READ, f->vp, static_cast<caddr_t>(to), (int)length, (off_t)offset,
                      UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(f->ctx), &resid, vfs_context_proc(f->ctx));
    return (!err && resid) ? EIO : err;
}

// Verify the stock OS3.0.4.0.VMRCNXM image before preparing it for IPA PAS.
// Keep this separate from MPSS startup. No hardware access or PAS calls here.
struct IpaInput { const uint8_t *bytes; size_t size; };
int ipaRead(void *context, uint64_t offset, void *dst, size_t length) {
    const IpaInput *src = static_cast<const IpaInput *>(context);
    if (offset > src->size || length > src->size - offset) return EINVAL;
    memcpy(dst, src->bytes + offset, length);
    return 0;
}

// Both windows are no-map reservations in marble_live.dtb. Keep IPA
// metadata separate from MPSS and map only the validated load span.
int startIpaFirmware(const uint8_t *metadata, size_t bytes, const uint8_t *scratch, size_t span) {
    if (bytes != 4204 || span != 0x9000 || native_ipa_probe[0] != 5 ||
        native_ipa_probe[3] != 0x10141024 || (native_ipa_probe[6] & 1)) return EINVAL;
    const ScmResult ref = scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED,
                                  qcom_scm_args(1, 0, 0, 0), kPasModem, 0, 0);
    native_ipa_pas[1] = (int32_t)ref.x0;
    native_ipa_pas[2] = (int32_t)ref.x1;
    if (ref.x0 || native_ipa_probe[1] || (ref.x1 && !native_ipa_probe[2])) return ENOTSUP;
    constexpr uint64_t metaBase = 0x8b900000ull;
    Window meta = {}, fw = {};
    if (!mapWindow(meta, metaBase, 0x4000, kIOMapWriteCombineCache) ||
        !mapWindow(fw, MARBLE_IPA_GSI_BASE, MARBLE_IPA_GSI_SIZE, kIOMapWriteCombineCache)) {
        unmap(meta); unmap(fw); return ENOMEM;
    }
    for (size_t i = 0; i < bytes; ++i) meta.va[i] = metadata[i];
    __asm__ volatile("dsb sy" ::: "memory");
    unmap(meta);
    native_ipa_pas[0] = 1;
    ScmResult r = scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE,
                          qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), MARBLE_IPA_PAS_ID, metaBase, 0);
    native_ipa_pas[3] = (int32_t)r.x0;
    native_ipa_pas[4] = (int32_t)r.x1;
    if (!scmOk(r)) { unmap(fw); return EIO; }
    native_ipa_pas[0] = 2;
    r = scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0),
                MARBLE_IPA_PAS_ID, MARBLE_IPA_GSI_BASE, span);
    native_ipa_pas[5] = (int32_t)r.x0;
    native_ipa_pas[6] = (int32_t)r.x1;
    if (!scmOk(r)) { unmap(fw); return EIO; }
    for (size_t i = 0; i < span; ++i) fw.va[i] = scratch[i];
    __asm__ volatile("dsb sy" ::: "memory");
    unmap(fw);
    native_ipa_pas[0] = 3;
    r = scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0),
                MARBLE_IPA_PAS_ID, 0, 0);
    native_ipa_pas[7] = (int32_t)r.x0;
    native_ipa_pas[8] = (int32_t)r.x1;
    if (!scmOk(r)) return EIO;
    native_ipa_pas[0] = 4;
    Window gsi = {};
    if (!mapWindow(gsi, 0x03e29000ull, 0x1000)) { unmap(gsi); return ENOMEM; }
    for (unsigned i = 0; i < 100; ++i) {
        native_ipa_pas[9] = (int32_t)rd(gsi, 0);
        if (native_ipa_pas[9] & 1) break;
        IOSleep(1);
    }
    unmap(gsi);
    if (!(native_ipa_pas[9] & 1)) return ETIMEDOUT;
    native_ipa_pas[0] = 5;
    return 0;
}

int prepareIpaFirmware(bool start = false) {
    constexpr size_t fileBytes = 40856;
    static const uint8_t expected[32] = { 0x03, 0xa6, 0xab, 0xf6, 0x7c, 0xb1, 0xe4, 0x36, 0xc0, 0xf7, 0x26, 0xa0, 0x12, 0x2c, 0xdb, 0xcd, 0xe0, 0xbf, 0x41, 0x15, 0x96, 0xa5, 0xc7, 0x42, 0xbc, 0xf1, 0x9a, 0x27, 0x61, 0x0f, 0x79, 0x05 };
    static QcomMdtImage image;
    native_ipa_stage_stats[0] = 1;
    FwFile fw = {};
    fw.ctx = vfs_context_kernel();
    int rc = vnode_open("/private/var/marble/modem/ipa_fws.mbn", FREAD, 0, 0, &fw.vp, fw.ctx);
    if (rc) return rc;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    rc = vnode_getattr(fw.vp, &va, fw.ctx);
    if (!rc && (vnode_vtype(fw.vp) != VREG || va.va_data_size != fileBytes)) rc = EINVAL;
    uint8_t *input = nullptr;
    if (!rc) {
        fw.size = fileBytes;
        native_ipa_stage_stats[0] = 2;
        input = static_cast<uint8_t *>(IOMallocData(fileBytes));
        rc = input ? fwRead(&fw, 0, input, fileBytes) : ENOMEM;
    }
    vnode_close(fw.vp, FREAD, fw.ctx);
    if (!input) return rc;
    if (!rc) {
        native_ipa_stage_stats[2] = fileBytes;
        native_ipa_stage_stats[0] = 3;
        SHA256_CTX ctx;
        uint8_t digest[32];
        SHA256_Init(&ctx);
        SHA256_Update(&ctx, input, fileBytes);
        SHA256_Final(digest, &ctx);
        if (memcmp(digest, expected, sizeof digest)) rc = EINVAL;
    }
    IpaInput src = {input, fileBytes};
    if (!rc) {
        native_ipa_stage_stats[3] = 1;
        native_ipa_stage_stats[0] = 4;
        uint8_t *scratch = static_cast<uint8_t *>(IOMallocData(MARBLE_IPA_GSI_SIZE));
        rc = scratch ? marble_ipa_stage(&image, fileBytes, ipaRead, &src, scratch, MARBLE_IPA_GSI_SIZE) : ENOMEM;
        if (!rc) {
            unsigned loads = 0;
            for (unsigned i = 0; i < image.count; ++i) loads += image.segment[i].load;
            native_ipa_stage_stats[4] = (int32_t)loads;
            native_ipa_stage_stats[5] = (int32_t)qcom_mdt_span(&image);
            native_ipa_stage_stats[0] = 5;
            const size_t bytes = (size_t)qcom_mdt_metadata_size(&image);
            uint8_t *metadata = static_cast<uint8_t *>(IOMallocData(bytes));
            rc = metadata ? qcom_mdt_metadata(&image, ipaRead, &src, metadata, bytes) : ENOMEM;
            if (!rc) native_ipa_stage_stats[6] = (int32_t)bytes;
            if (!rc && start) rc = startIpaFirmware(metadata, bytes, scratch, (size_t)qcom_mdt_span(&image));
            if (metadata) IOFreeData(metadata, bytes);
        }
        if (scratch) IOFreeData(scratch, MARBLE_IPA_GSI_SIZE);
    }
    IOFreeData(input, fileBytes);
    return rc;
}

bool loadOptionalFile(const char *path, uint8_t *dst, size_t maxBytes) {
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t vp = NULLVP;
    if (vnode_open(path, FREAD, 0, 0, &vp, ctx) != 0) return false;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    bool ok = false;
    if (vnode_getattr(vp, &va, ctx) == 0 && vnode_vtype(vp) == VREG && va.va_data_size == maxBytes) {
        const size_t n = maxBytes;
        int resid = 0;
        if (vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(dst), (int)n, 0,
                    UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx)) == 0 && !resid)
            ok = true;
    }
    vnode_close(vp, FREAD, ctx);
    return ok;
}

// ---- rmtfs (in-memory EFS, read-only preload from /private/var/marble/modem/) ----
// Use < 4 GiB 2.5 MiB slice at 0x9ee10000 inside unused cvp_region@9ee00000 (size 0x700000).
constexpr uint64_t kRmtfsScratchPhys = 0x9ee10000ULL;
Window gRmtfsWin;
volatile uint8_t *gRmtfsVa;
uint64_t gRmtfsPhys;

struct RmtfsPart {
    const char *qmiPath;
    const char *filePath;
    uint32_t size;
    IOBufferMemoryDescriptor *desc;
    uint8_t *data;
    bool loadedFromFile;
};
RmtfsPart gRmtfsParts[4] = {
    {"/boot/modem_fs1", "/private/var/marble/modem/modemst1.bin", 0x800000, nullptr, nullptr, false},
    {"/boot/modem_fs2", "/private/var/marble/modem/modemst2.bin", 0x800000, nullptr, nullptr, false},
    {"/boot/modem_fsg", "/private/var/marble/modem/fsg.bin",      0x800000, nullptr, nullptr, false},
    {"/boot/modem_fsc", "/private/var/marble/modem/fsc.bin",      0x100000, nullptr, nullptr, false},
};

int initRmtfs() {
    if (!mapWindow(gRmtfsWin, kRmtfsScratchPhys, kRmtfsMemSize, kIOMapWriteCombineCache)) return -1201;
    gRmtfsVa = gRmtfsWin.va;
    gRmtfsPhys = kRmtfsScratchPhys;
    volatile uint64_t *z = reinterpret_cast<volatile uint64_t *>(gRmtfsVa);
    for (size_t i = 0; i < kRmtfsMemSize / 8; ++i) z[i] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    const int assignRc = scmAssignRmtfs(gRmtfsPhys, kRmtfsMemSize);
    native_modem_stats[5] = assignRc;
    printf("MarbleModem rmtfs phys=0x%llx size=0x%x assignRc=%d\n", gRmtfsPhys, kRmtfsMemSize, assignRc);
    for (unsigned i = 0; i < 4; ++i) {
        gRmtfsParts[i].desc = IOBufferMemoryDescriptor::withCapacity(gRmtfsParts[i].size, kIODirectionInOut);
        if (!gRmtfsParts[i].desc) return -1202 - (int)i;
        gRmtfsParts[i].data = static_cast<uint8_t *>(gRmtfsParts[i].desc->getBytesNoCopy());
        bzero(gRmtfsParts[i].data, gRmtfsParts[i].size);
        gRmtfsParts[i].loadedFromFile = loadOptionalFile(gRmtfsParts[i].filePath, gRmtfsParts[i].data, gRmtfsParts[i].size);
        if (gRmtfsParts[i].loadedFromFile) native_xigua_rmtfs[0]=native_xigua_rmtfs[0]|(1u<<i);
        printf("MarbleModem rmtfs[%u] %s loaded=%d\n", i + 1, gRmtfsParts[i].qmiPath, gRmtfsParts[i].loadedFromFile ? 1 : 0);
    }
    return 0;
}

// ---- Modem QRTR + TX Queue ----
struct TxPacket { uint32_t length; uint8_t *data; };
TxPacket gTxQ[kTxQueueSlots];
uint32_t gTxHead, gTxCount, gTxDropped;
uint32_t gRemoteNode = QCOM_QRTR_NODE_BROADCAST;
bool gQrtrHelloSent, gQrtrHelloReceived;
uint32_t gQrtrServices;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)rd16(p) | (uint32_t)rd16(p + 2) << 16; }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, v); wr16(p + 2, v >> 16); }
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

void pumpGlinkTx() {
    if (!gIpcrtr || !gIpcrtr->up) return;
    while (gTxCount) {
        TxPacket &p = gTxQ[gTxHead];
        if (qcom_glink_send(&gGlink, gIpcrtr, p.data, p.length) != QcomGlinkOk) break;
        IOFreeData(p.data, p.length);
        p.data = nullptr;
        gTxHead = (gTxHead + 1) % kTxQueueSlots;
        gTxCount--;
        native_modem_stats[12] = native_modem_stats[12] + 1;
    }
}

int qrtrEmit(uint32_t type, uint32_t fromPort, uint32_t dstNode, uint32_t dstPort, const void *body, uint32_t length) {
    const uint32_t padded = (length + 3u) & ~3u;
    const uint32_t total = QCOM_QRTR_HEADER + padded;
    if (total > kQrtrMaxPacket || gTxCount == kTxQueueSlots) { gTxDropped++; return -1; }
    uint8_t *pkt = static_cast<uint8_t *>(IOMallocData(total));
    if (!pkt) { gTxDropped++; return -1; }
    wr32(pkt + 0, 1);
    wr32(pkt + 4, type);
    wr32(pkt + 8, kLocalNode);
    wr32(pkt + 12, fromPort);
    wr32(pkt + 16, 0);
    wr32(pkt + 20, length);
    wr32(pkt + 24, dstNode);
    wr32(pkt + 28, dstPort);
    if (length && body) memcpy(pkt + QCOM_QRTR_HEADER, body, length);
    if (padded > length) bzero(pkt + QCOM_QRTR_HEADER + length, padded - length);
    TxPacket &slot = gTxQ[(gTxHead + gTxCount) % kTxQueueSlots];
    slot.data = pkt;
    slot.length = total;
    gTxCount++;
    pumpGlinkTx();
    return 0;
}

int qrtrCtrl(uint32_t cmd, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3, uint32_t dstNode) {
    uint8_t body[20];
    wr32(body + 0, cmd);
    wr32(body + 4, w0);
    wr32(body + 8, w1);
    wr32(body + 12, w2);
    wr32(body + 16, w3);
    return qrtrEmit(cmd, QCOM_QRTR_PORT_CTRL, dstNode, QCOM_QRTR_PORT_CTRL, body, sizeof body);
}

#include "MarbleModemTftp.inc"

void basebandQrtrSend(uint32_t localPort, uint32_t node, uint32_t port, const void *message, uint32_t length) {
    if (qrtrEmit(QCOM_QRTR_DATA, localPort, node, port, message, length))
        native_xigua_rmtfs[8]=native_xigua_rmtfs[8]+1;
}

void basebandQrtrDelClient(uint32_t localPort) {
    if (qrtrCtrl(QCOM_QRTR_DEL_CLIENT, kLocalNode, localPort, 0, 0, gRemoteNode))
        native_xigua_rmtfs[9]=native_xigua_rmtfs[9]+1;
}

static const char *const kAudio[] = {"avs/audio", nullptr};
static const char *const kGps[] = {"gps/gps_service", nullptr};
static const QcomPdDomain kDomains[] = {
    {"msm/adsp/audio_pd", 74, kAudio},   {"msm/adsp/root_pd", 74, nullptr}, {"msm/adsp/charger_pd", 74, nullptr},
    {"msm/adsp/sensor_pd", 74, nullptr}, {"msm/cdsp/root_pd", 76, nullptr}, {"msm/modem/root_pd", 180, kGps},
};

void handleServloc(uint32_t srcNode, uint32_t srcPort, const uint8_t *data, uint32_t length) {
    uint8_t answer[480];
    const uint32_t n = qcom_servloc_answer(kDomains, sizeof kDomains / sizeof kDomains[0], data, length, answer, sizeof answer);
    if (n) qrtrEmit(QCOM_QRTR_DATA, kLocatorPort, srcNode, srcPort, answer, n);
}

void handleRmtfs(uint32_t srcNode, uint32_t srcPort, const uint8_t *data, uint32_t length) {
    QcomQmiMessage m;
    if (qcom_qmi_parse(data, length, &m) || m.type != QCOM_QMI_REQUEST) return;
    native_modem_stats[6] = native_modem_stats[6] + 1;
    uint8_t resp[64];
    uint8_t *p = resp + QCOM_QMI_HEADER;
    uint16_t qmiResult = 0, qmiError = 0;

    auto writeResult = [&]() {
        p[0] = 0x02; wr16(p + 1, 4); wr16(p + 3, qmiResult); wr16(p + 5, qmiError); p += 7;
    };

    switch (m.message) {
    case 0x0001: {  // QMI_RMTFS_OPEN
        uint32_t plen = 0;
        const uint8_t *path = qcom_qmi_tlv(&m, 0x01, &plen);
        uint32_t cid = 0;
        if (path && plen > 0) {
            for (unsigned i = 0; i < 4; ++i) {
                const size_t want = strlen(gRmtfsParts[i].qmiPath);
                if ((plen == want || (plen == want + 1 && path[want] == 0)) && memcmp(path, gRmtfsParts[i].qmiPath, want) == 0) {
                    native_xigua_rmtfs[1]=native_xigua_rmtfs[1]|(1u<<i);
                    cid = i + 1;
                    break;
                }
            }
        }
        if (!cid) { qmiResult = 1; qmiError = 0x0030; }  // QMI_ERR_INVALID_ARG
        writeResult();
        if (cid) { p[0] = 0x10; wr16(p + 1, 4); wr32(p + 3, cid); p += 7; }
        break;
    }
    case 0x0002:  // QMI_RMTFS_CLOSE
    case 0x0006:  // QMI_RMTFS_FORCE_SYNC
        writeResult();
        break;
    case 0x0003: {  // QMI_RMTFS_RW_IOVEC
        uint32_t clen = 0, dlen = 0, ilen = 0;
        const uint8_t *cidB = qcom_qmi_tlv(&m, 0x01, &clen);
        const uint8_t *dirB = qcom_qmi_tlv(&m, 0x02, &dlen);
        const uint8_t *iovB = qcom_qmi_tlv(&m, 0x03, &ilen);
        const uint32_t cid = (cidB && clen == 4) ? rd32(cidB) : 0;
        const uint8_t dir = (dirB && dlen >= 1) ? dirB[0] : 0xff;
        if (cid < 1 || cid > 4 || !iovB || ilen < 1 || dir > 1) {
            qmiResult = 1; qmiError = 0x0030;
        } else {
            RmtfsPart &part = gRmtfsParts[cid - 1];
            const uint8_t count = iovB[0];
            if (ilen < 1u + (uint32_t)count * 12u) {
                qmiResult = 1; qmiError = 0x0030;
            } else {
                for (unsigned i = 0; i < count; ++i) {
                    const uint8_t *e = iovB + 1 + i * 12;
                    const uint64_t sec = rd32(e + 0);
                    uint64_t off = rd32(e + 4);
                    const uint64_t nsec = rd32(e + 8);
                    if (off >= gRmtfsPhys) off -= gRmtfsPhys;
                    const uint64_t byteOff = sec * 512ULL, byteLen = nsec * 512ULL;
                    if (byteOff + byteLen > part.size || off + byteLen > kRmtfsMemSize) {
                        IOLog("MarbleModem rmtfs RW OOB cid=%u dir=%u sec=%llu off=0x%llx nsec=%llu partSz=0x%x\n",
                              cid, dir, sec, off, nsec, part.size);
                        qmiResult = 1; qmiError = 0x0030;
                        break;
                    }
                    native_xigua_rmtfs[2+dir]=native_xigua_rmtfs[2+dir]+(uint32_t)byteLen;
                    native_xigua_rmtfs[4+dir]=native_xigua_rmtfs[4+dir]+1;
                    if (dir == 0) {
                        volatile uint8_t *dst = gRmtfsVa + off;
                        const uint8_t *src = part.data + byteOff;
                        size_t k = 0;
                        for (; k + 8 <= byteLen; k += 8) {
                            uint64_t v;
                            memcpy(&v, src + k, 8);
                            *reinterpret_cast<volatile uint64_t *>(dst + k) = v;
                        }
                        for (; k < byteLen; ++k) dst[k] = src[k];
                        __asm__ volatile("dsb sy" ::: "memory");
                    } else {
                        __asm__ volatile("dsb sy" ::: "memory");
                        volatile uint8_t *src = gRmtfsVa + off;
                        uint8_t *dst = part.data + byteOff;
                        size_t k = 0;
                        for (; k + 8 <= byteLen; k += 8) {
                            uint64_t v = *reinterpret_cast<volatile uint64_t *>(src + k);
                            memcpy(dst + k, &v, 8);
                        }
                        for (; k < byteLen; ++k) dst[k] = src[k];
                    }
                }
            }
        }
        writeResult();
        break;
    }
    case 0x0004:  // QMI_RMTFS_ALLOC_BUFF
        writeResult();
        p[0] = 0x10; wr16(p + 1, 8); wr64(p + 3, gRmtfsPhys); p += 11;
        break;
    case 0x0005:  // QMI_RMTFS_GET_DEV_ERROR
        writeResult();
        p[0] = 0x10; wr16(p + 1, 4); wr32(p + 3, 0); p += 7;
        break;
    default:
        qmiResult = 1; qmiError = 0x005e;  // QMI_ERR_NOT_SUPPORTED
        writeResult();
        break;
    }

    if (qmiResult != 0) {
        native_xigua_rmtfs[6]=native_xigua_rmtfs[6]+1;
        IOLog("MarbleModem rmtfs err msg=0x%x res=%u err=0x%x len=%u\n", m.message, qmiResult, qmiError, length);
    }
    resp[0] = QCOM_QMI_RESPONSE;
    wr16(resp + 1, m.transaction);
    wr16(resp + 3, m.message);
    wr16(resp + 5, (uint32_t)(p - resp - QCOM_QMI_HEADER));
    if (qrtrEmit(QCOM_QRTR_DATA, kRmtfsPort, srcNode, srcPort, resp, (uint32_t)(p - resp)))
        native_xigua_rmtfs[7]=native_xigua_rmtfs[7]+1;
}

void ensureBasebandConfigured() {
    if (gBasebandConfigured || !coachz_baseband_enabled() || (xiguaOwner && !xiguaAdmitted)) return;
    if (!gBasebandClassesInited) {
        void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        coachz_baseband_static_init();
        kern_return_t kr = OSMetaClass::postModLoad(handle);
        if (kr != KERN_SUCCESS) {
            IOLog("MarbleModem QcomBaseband MetaClass init failed: %d\n", kr);
            return;
        }
        gBasebandClassesInited = true;
    }
    coachz_baseband_configure(basebandQrtrSend, basebandQrtrDelClient);
    gBasebandConfigured = true;
}

// Owned only by the modem thread. Separate local clients from the QMUX bridge.
constexpr uint32_t kRadioPort = 0x4200;
struct RadioPeer { uint32_t node, port; uint16_t txn; bool waiting; };
RadioPeer radioPeers[4] = {};
RadioPeer onlinePeer = {};
unsigned radioSeconds;
#include "MarbleSimSlots.inc"
void queryRadio(bool);
#include "MarbleReinsert.inc"
static void reconcileControl() {
    if (!xiguaOwner) return;
    const bool ready=(native_ipa_notify[7] && !native_ipa_publish[11] && !native_ipa_ap[11]) && native_xigua_uim[2] && radioPeers[0].port &&
        radioPeers[1].port && radioPeers[2].port && native_xigua_rmtfs[0]==15 &&
        !(gSlave&kFatal) && !native_xigua_rmtfs[6] && !native_xigua_rmtfs[7] && !native_qrtr_resume[1];
    if (ready==xiguaAdmitted) return;
    xiguaAdmitted=ready;
    if (!ready) ++xiguaEpoch;
    xigua_baseband_control_context(xiguaEpoch,ready,2592000000ull);
    if (ready) ensureBasebandConfigured();
}
void sampleUim(const uint8_t *p, unsigned n) {
    auto *v=native_xigua_uim;
    QmStatus u={};
    MarbleUsimView view={};
    if (!marble_uim_view(p,n,&u,&view)) { v[1]=v[1]+1; msDropCards(); return; }
    msSample(u);
    mrSample(u,view);
}
#include "MarbleNas.inc"
#include "MarbleImsDcm.inc"
void tryRadioOnline() {
    const bool secondary=msSecondaryOnly(ms.sockets,ms.cards,native_xigua_uim,native_xigua_nas2[0]);
    if (native_ipa_notify[0] && ((!native_xigua_uim[3] && !secondary) || !native_ipa_notify[7])) return;
    if (native_xigua_pref[0] && !native_xigua_lte[0] && !native_xigua_pref[6]) return;
    if (!native_radio_online[0] || !marble_online_due(radioSeconds, (unsigned)native_radio_online[1], native_radio_online[2]) || !radioPeers[0].port || !radioPeers[1].port ||
        radioPeers[0].waiting || radioPeers[1].waiting ||
        onlinePeer.waiting || (native_xigua_nas[0] ?
        (!marble_trial_allowed(native_radio_status[0],native_radio_status[1],native_xigua_uim,
          native_xigua_control,native_xigua_rmtfs,secondary?native_xigua_nas2[3]:native_xigua_nas[3],secondary) || !native_xigua_tftp[9] ||
          native_xigua_tftp[11] || !native_qrtr_resume[0] || native_qrtr_resume[1] || gTxDropped) :
        !marble_radio_can_online(native_radio_status[0], native_radio_status[1]))) return;
    const unsigned attempt = (unsigned)native_radio_online[1];
    const uint8_t request[] = {0, (uint8_t)(attempt + 1), 0, 0x2e, 0, 4, 0, 1, 1, 0, 0};
    onlinePeer = radioPeers[0];
    onlinePeer.txn = (uint16_t)(attempt + 1);
    native_radio_attempts[2 * attempt] = (int32_t)radioSeconds;
    native_radio_attempts[2 * attempt + 1] = -3;
    native_radio_online[1] = (int32_t)attempt + 1;
    native_radio_online[2] = -3;
    onlinePeer.waiting = true;
    if (qrtrEmit(QCOM_QRTR_DATA, kRadioPort + 4, onlinePeer.node, onlinePeer.port, request, sizeof request)) {
        onlinePeer.waiting = false;
        native_radio_attempts[2 * attempt + 1] = -4;
        native_radio_online[2] = -4;
    }
}
void queryRadio(bool uimOnly=false) {
    for (unsigned i = 0; i < 4; ++i) {
        if (uimOnly && i!=1) continue;
        RadioPeer &peer = radioPeers[i];
        if (!peer.port) continue;
        volatile int32_t *row = native_radio_status[i];
        if (peer.waiting) {
            row[2] = -3; peer.waiting = false;
            if (i==1 && native_xigua_sim_slots[0]) msDropCards();
        }
        if (!++peer.txn) ++peer.txn;
        uint8_t request[7] = {0, (uint8_t)peer.txn, (uint8_t)(peer.txn >> 8),
                              marble_radio_queries[i].message, 0, 0, 0};
        if (!qrtrEmit(QCOM_QRTR_DATA, kRadioPort + i, peer.node, peer.port, request, sizeof request)) {
            row[0] = row[0] + 1;
            peer.waiting = true;
        } else {
            row[2] = -4;
            if (i==1 && native_xigua_sim_slots[0]) msDropCards();
        }
    }
}
void radioResponse(unsigned i, uint32_t node, uint32_t port, const uint8_t *data, uint32_t size) {
    RadioPeer &peer = radioPeers[i];
    if (!peer.waiting || peer.node != node || peer.port != port) return;
    uint32_t values[5] = {};
    int rc = marble_radio_decode(i, peer.txn, data, size, values);
    if (rc == -2) return;
    peer.waiting = false;
    volatile int32_t *row = native_radio_status[i];
    for (unsigned j = 0; j < 5; ++j) row[3+j] = rc ? -1 : (int32_t)values[j];
    row[2] = rc;
    row[1] = row[1] + 1;
    if (i==1 && native_ipa_notify[0]) {
        if (!rc) sampleUim(data,size);
        else msDropCards();
    }
    if (i < 2 && !rc) tryRadioOnline();
}

// AP service for IPA QMI v1. Never issue INIT_COMPLETE until the
// separate v5 INIT_DRIVER and microcontroller handshake have succeeded.
constexpr uint32_t kIpaHostPort = 0x4002;
ci_handshake ipaHandshake = {};
bool ipaHostEnabled;
constexpr uint32_t kIpaClientPort=0x4003;
uint32_t ipaSubscriber;
void finishIpaHandshake() {
    auto *v=native_ipa_complete;
    if (!v[0] || !ipaSubscriber || !ipaHandshake.uc_ready || !ipaHandshake.modem_ready ||
        !ipaHandshake.indication_requested || ipaHandshake.indication_sent ||
        native_ipa_init[0]!=5 || !native_ipa_init[17] || observeIpaAp()) return;
    uint8_t msg[32];
    const size_t n=ci_init_complete_ind(msg,sizeof msg,1);
    if (!n) return;
    v[3]=qrtrEmit(QCOM_QRTR_DATA,kIpaHostPort,gRemoteNode,ipaSubscriber,msg,(uint32_t)n);
    if (!v[3]) { ci_indication_sent(&ipaHandshake); v[4]=1; }
}
MarbleIpaConfig ipaPeripheral;
MarbleFilterCache ipaFilters;
// Called outside the GLINK receive callback, with the WAN producer stopped.
// One publication per boot. Never overwrite DMA tables after a doorbell.
static int publishWanRules() {
    auto *v=native_ipa_publish;
    auto *a=static_cast<uint32_t *>(ipaDma.owner->getBytesNoCopy());
    auto *ram=reinterpret_cast<volatile uint32_t *>(ipaConfig.va+0x10000);
    const auto &r=ipaRings[0];
    if (observeIpaAp() || !ipaHandshake.indication_sent ||
        marble_gsi_state(rd(ipaGsi,ipaRings[2].ch_context))!=1 ||
        rd(ipaGsi,r.ev_context+0x10)!=r.completion[2]+128) return -EINVAL;
    unsigned used[4]={};
    for (unsigned i=0;i<4;i++) {
        const unsigned at=marble_wan_header(i)/4;
        v[3]=i; v[4]=ram[at]; v[5]=ram[at+1];
        if (ram[at-4]!=0x94e6 || ram[at-3] || v[4]!=0x10001 || v[5]) return -EBUSY;
        used[i]=native_ipa_config[6+i];
    }
    MarbleIpaImmediate cmd[5]={};
    if (marble_wan_commands(reinterpret_cast<uint64_t *>(a),0x40000,used,cmd)) return -EINVAL;
    cleanToPoc(a+0xb000/4,32);
    for (unsigned i=0;i<5;i++) {
        const unsigned slot=8+i, next=16*(slot+1);
        v[6]=slot;
        if (marble_ipa_table_tre(a,0x40000,slot,cmd+i)) return -EINVAL;
        cleanToPoc(a+0x8000/4+8*slot,32);
        cleanToPoc(a+4*slot,16);
        wr(ipaGsi,r.ch_db,r.transfer[2]+next);
        for (unsigned retry=0;retry<100;retry++) {
            v[7]=rd(ipaGsi,r.ev_context+0x10);
            if ((uint32_t)v[7]==r.completion[2]+next || native_ipa_ap[11]) break;
            IOSleep(1);
        }
        __asm__ volatile("dsb sy" ::: "memory");
        auto *ev=reinterpret_cast<volatile uint32_t *>(a+4096/4+4*slot);
        if (observeIpaAp() || (rd(ipaGsi,0x25200)&1)) return -EIO;
        if ((uint32_t)v[7]!=r.completion[2]+next) return -ETIMEDOUT;
        if (ev[0]!=r.transfer[2]+16*slot || ev[1] || (ev[2]>>24)!=2 || (ev[3]>>24)!=12) return -EIO;
        wr(ipaGsi,r.ev_db,r.completion[2]+16*slot);
        v[8]=i+1;
        if (marble_ipa_sram_guards(ram,0x5000,rd(ipaConfig,0),rd(ipaConfig,0x40),0)) return -EIO;
        if (i) {
            const unsigned at=marble_wan_header(i-1)/4;
            v[3]=i-1; v[4]=ram[at]; v[5]=ram[at+1];
            if ((uint32_t)v[4]!=a[0xb000/4+2*(i-1)] || v[5]) return -EIO;
            v[9]=i;
        }
    }
    v[10]=ipaFilters.generation;
    return 0;
}
static void notifyWanRules() {
    auto *v=native_ipa_notify;
    if (!v[0] || v[1] || !native_ipa_publish[1] || gTxCount || !ipaSubscriber ||
        !ipaHandshake.indication_sent || !native_ipa_host[1] || !native_ipa_init[17] ||
        native_ipa_publish[2] || observeIpaAp()) return;
    uint8_t request[27+4*MarbleRuleMax];
    const size_t n=marble_ipa_notify(&ipaFilters,native_ipa_publish,request,sizeof request);
    if (!n) return;
    v[1]=1; v[2]=(int32_t)n; v[3]=native_ipa_host[1]; v[4]=ipaFilters.generation;
    v[6]=-3;
    v[5]=qrtrEmit(QCOM_QRTR_DATA,kIpaClientPort,gRemoteNode,(uint32_t)v[3],request,(uint32_t)n);
}
static void maybePublishWanRules() {
    auto *v=native_ipa_publish;
    if (!v[0] || v[1] || gTxCount || !native_ipa_complete[17] || !native_ipa_config[4] ||
        !ipaFilters.count || !ipaDma.owner || !native_ipa_config[10] ||
        (unsigned)native_ipa_config[10]!=ipaFilters.generation) return;
    v[1]=1;
    v[2]=publishWanRules();
}
static void stageWanRules() {
    auto *v=native_ipa_config;
    if (!v[0] || !ipaDma.owner || !native_ipa_init[17] || observeIpaAp()) return;
    auto *buf=static_cast<uint8_t *>(ipaDma.owner->getBytesNoCopy())+0xc000;
    unsigned used[4]={};
    v[5]=marble_ipa_rule_tables(&ipaFilters,buf,0x4000,used);
    for (unsigned i=0;i<4;i++) v[6+i]=used[i];
    v[10]=0;
    if (!v[5]) {
        cleanToPoc(buf,0x4000);
        v[10]=ipaFilters.generation;
    }
}
bool handleIpaFilters(const ci_msg &msg, uint32_t node, uint32_t port) {
    auto *v=native_ipa_complete;
    v[5]=v[5]+1; v[6]=msg.tlv_len;
    uint32_t seen=0;
    bool empty=true;
    for (unsigned i=0;i<msg.tlv_len;) {
        if (msg.tlv_len-i<3) return false;
        const auto *p=msg.tlv+i;
        const unsigned t=p[0], n=p[1]|(p[2]<<8);
        i+=3;
        if (n>msg.tlv_len-i || t<0x10 || t>0x17 || (seen&(1u<<(t-16)))) return false;
        seen|=1u<<(t-16);
        if (t>=0x11 && t<=0x13) {
            if (n!=4) return false;
            v[8+t-16]=ci_le32(p+3);
            if (t!=0x11 && ci_le32(p+3)) empty=false;
        } else {
            if (!n) return false;
            v[8+t-16]=p[3];
            if (n!=1 || p[3]) empty=false;
        }
        i+=n;
    }
    v[7]=seen;
    if (native_ipa_filter[0]) {
        if (native_ipa_publish[1]) {
            native_ipa_publish[11]=native_ipa_publish[11]+1;
            return false;
        }
        if (!native_ipa_init[17] || port!=ipaSubscriber || observeIpaAp()) {
            native_ipa_filter[1]=-6;
            return false;
        }
        int rc=marble_stage_filters(&ipaFilters,&msg);
        native_ipa_filter[1]=rc;
        if (rc) return false;
        stageWanRules();
        native_ipa_filter[2]=ipaFilters.count;
        native_ipa_filter[3]=ipaFilters.generation;
        uint8_t response[18+4*MarbleRuleMax];
        size_t n=marble_filter_reply(&ipaFilters,msg.txn,response,sizeof response);
        native_ipa_filter[4]=n;
        if (!n) return false;
        v[16]=qrtrEmit(QCOM_QRTR_DATA,kIpaHostPort,node,port,response,(uint32_t)n);
        if (!v[16]) v[17]=v[17]+1;
        return !v[16];
    }
    if (!empty || ((seen&0x61)!=0x20 && (seen&0x61)!=0x40) || !native_ipa_init[17] || observeIpaAp()) return false;
    uint8_t response[32];
    size_t n=ci_success_rsp(response,sizeof response,msg.txn,msg.id);
    if (!n) return false;
    if (seen&0x20) {
        response[n++]=0x11; response[n++]=1; response[n++]=0; response[n++]=0;
        response[5]=(uint8_t)(n-CI_QMI_HDR);
    }
    v[16]=qrtrEmit(QCOM_QRTR_DATA,kIpaHostPort,node,port,response,(uint32_t)n);
    if (!v[16]) v[17]=v[17]+1;
    return !v[16];
}
void ipaInitReply(uint32_t node, uint32_t port, const uint8_t *body, uint32_t size) {
    auto *v=native_ipa_init;
    if (node!=gRemoteNode || port!=native_ipa_host[1] || !port) return;
    auto *q=native_ipa_notify;
    if (q[1] && !q[5] && q[6]==-3 && (uint32_t)q[3]==port &&
        (unsigned)q[4]==ipaFilters.generation && !native_ipa_publish[11]) {
        const int rc=marble_ipa_notify_reply(body,size);
        if (rc!=-2) { q[6]=rc; q[7]=!rc; q[8]=size; return; }
    }
    if (v[0]!=4) return;
    ci_msg msg={};
    ci_init_driver_rsp rsp={};
    if (!ci_parse(body,size,&msg) || size!=CI_QMI_HDR+msg.tlv_len ||
        msg.txn!=1 || !ci_init_driver_rsp_parse(&msg,&rsp)) return;
    v[13]=rsp.error;
    v[14]=rsp.has_ctrl ? (int)rsp.ctrl_end_pt : -1;
    v[15]=rsp.has_default ? (int)rsp.default_end_pt : -1;
    v[16]=rsp.has_pending ? rsp.pending : -1;
    v[17]=rsp.ok;
    v[0]=5;
    if (rsp.ok) ci_on_init_driver_success(&ipaHandshake);
    finishIpaHandshake();
}
// Only protocol metadata. Preserve the initial exchange across retries.
static void recordIpaRequest(uint32_t port, const uint8_t *body, uint32_t length) {
    static unsigned next;
    if (next>=12) return;
    auto *row=native_ipa_history[next];
    row[1]=native_modem_stats[11];
    row[2]=port;
    row[3]=length;
    row[4]=native_ipa_init[0];
    row[5]=native_ipa_complete[4];
    if (length>=CI_QMI_HDR) {
        row[6]=body[0];
        row[7]=marble_radio_u16(body+1);
        row[8]=marble_radio_u16(body+3);
        unsigned off=CI_QMI_HDR;
        if (marble_radio_u16(body+5)!=length-off) row[9]=1;
        while (off<length) {
            if (length-off<3) { row[9]=2; break; }
            unsigned len=marble_radio_u16(body+off+1);
            if (len>length-off-3) { row[9]=3; break; }
            if (row[10]<4) row[11]=row[11] | ((uint32_t)body[off]<<(8*row[10]));
            row[10]=row[10]+1;
            off+=3+len;
        }
    } else row[9]=4;
    row[0]=++next;
}
void ipaHostRequest(uint32_t node, uint32_t port, const uint8_t *body, uint32_t length) {
    if (!ipaHostEnabled || node != gRemoteNode || !port) return;
    recordIpaRequest(port,body,length);
    ci_msg msg = {};
    if (!ci_parse(body, length, &msg) || length != CI_QMI_HDR + msg.tlv_len ||
        msg.type != CI_QMI_REQUEST) {
        native_ipa_host[6] = native_ipa_host[6] + 1;
        return;
    }
    native_ipa_host[2] = msg.id;
    native_ipa_host[3] = port;
    if (native_ipa_complete[0] && msg.id==0x23 && handleIpaFilters(msg,node,port)) return;
    if (native_ipa_config[0] && msg.id==0x27 && ipaSubscriber==port) {
        auto *v=native_ipa_config;
        v[1]=marble_ipa_config(&msg,&ipaPeripheral);
        if (!v[1]) {
            v[2]=ipaPeripheral.mask;
            uint8_t response[32];
            const size_t n=ci_success_rsp(response,sizeof response,msg.txn,msg.id);
            v[3]=n ? qrtrEmit(QCOM_QRTR_DATA,kIpaHostPort,node,port,response,(uint32_t)n) : -EINVAL;
            if (!v[3]) { v[4]=v[4]+1; return; }
        }
    }
    if (msg.id==CI_DRIVER_INIT_COMPLETE) {
        uint16_t len=0;
        const auto *status=ci_find(&msg,1,&len);
        native_ipa_complete[1]=status && len==1 ? status[0] : -1;
        if (!status || len!=1) return;
    }
    if (msg.id != CI_INDICATION_REGISTER && msg.id != CI_DRIVER_INIT_COMPLETE) {
        native_ipa_host[6] = native_ipa_host[6] + 1;
        return;
    }
    uint8_t reply[32];
    const size_t n = ci_success_rsp(reply, sizeof reply, msg.txn, msg.id);
    if (!n || qrtrEmit(QCOM_QRTR_DATA, kIpaHostPort, node, port, reply, (uint32_t)n)) {
        native_ipa_host[7] = native_ipa_host[7] + 1;
        return;
    }
    if (msg.id == CI_INDICATION_REGISTER) {
        ipaSubscriber=port;
        native_ipa_complete[2]=port;
        ci_on_indication_register_answered(&ipaHandshake);
    } else if (native_ipa_complete[1]==1) ci_on_driver_init_complete_answered(&ipaHandshake);
    finishIpaHandshake();
    native_ipa_host[4] = (uint32_t)ipaHandshake.indication_requested;
    native_ipa_host[5] = (uint32_t)ipaHandshake.uc_ready;
}

void onQrtrPacket(const uint8_t *packet, uint32_t length) {
    if (length < QCOM_QRTR_HEADER || rd32(packet) != 1) return;
    const uint32_t type = rd32(packet + 4), srcNode = rd32(packet + 8), srcPort = rd32(packet + 12);
    const uint32_t confirm = rd32(packet + 16), size = rd32(packet + 20), dstPort = rd32(packet + 28);
    if (size > length - QCOM_QRTR_HEADER) return;
    const uint8_t *body = packet + QCOM_QRTR_HEADER;
    native_modem_stats[11] = native_modem_stats[11] + 1;

    if (type == QCOM_QRTR_DATA) {
        if (dstPort>=kTftpPort && dstPort<=kTftpPort+MftSessions) mft_input(dstPort,srcNode,srcPort,body,size);
        else if (dstPort==kImsDcmPort) marbleImsDcmReceive(srcNode,srcPort,body,size);
        else if (dstPort>=marbleIms::firstPort && dstPort<=marbleIms::lastPort)
            marbleIms::receive(dstPort,srcNode,srcPort,body,size);
        else if (dstPort==kSimPort) {
            const auto before=native_xigua_sim_slots[2];
            msReply(srcNode,srcPort,body,size);
            if (before!=native_xigua_sim_slots[2] && !native_xigua_sim_slots[3]) mrPhysical();
        } else if (dstPort==kReinsertPort) mrReply(srcNode,srcPort,body,size);
        else if (dstPort==kNasPort && !native_xigua_nas2[0]) nasReply(srcNode,srcPort,body,size);
        else if (dstPort == kIpaClientPort) ipaInitReply(srcNode,srcPort,body,size);
        else if (dstPort == kIpaHostPort) ipaHostRequest(srcNode, srcPort, body, size);
        else if (dstPort == kLocatorPort) handleServloc(srcNode, srcPort, body, size);
        else if (dstPort == kRmtfsPort) handleRmtfs(srcNode, srcPort, body, size);
        else if (dstPort == kRadioPort + 4 && onlinePeer.waiting &&
                 srcNode == onlinePeer.node && srcPort == onlinePeer.port) {
            const int rc = marble_online_result(body, size, onlinePeer.txn);
            if (rc != -2) {
                native_radio_attempts[2 * onlinePeer.txn - 1] = rc;
                native_radio_online[2] = rc;
                onlinePeer.waiting = false;
                basebandQrtrDelClient(kRadioPort + 4);
            }
        }
        else if (dstPort >= kRadioPort && dstPort < kRadioPort + 4)
            radioResponse(dstPort - kRadioPort, srcNode, srcPort, body, size);
        else if (gBasebandConfigured && coachz_baseband_qrtr(dstPort, srcNode, srcPort, body, size)) {}
        if (confirm) {
            // QRTR tracks credits by receiver. Return the local receiving
            // endpoint in the body and reverse the original data route.
            uint8_t resume[20] = {};
            wr32(resume, QCOM_QRTR_RESUME_TX);
            wr32(resume + 4, rd32(packet + 24));
            wr32(resume + 8, dstPort);
            const unsigned failed = qrtrEmit(QCOM_QRTR_RESUME_TX, dstPort, srcNode, srcPort,
                                             resume, sizeof resume) != 0;
            native_qrtr_resume[failed] = native_qrtr_resume[failed] + 1;
        }
        return;
    }
    if (size < 4) return;
    switch (type) {
    case QCOM_QRTR_HELLO:
        gRemoteNode = srcNode;
        if (!gQrtrHelloSent) {
            qrtrCtrl(QCOM_QRTR_HELLO, 0, 0, 0, 0, QCOM_QRTR_NODE_BROADCAST);
            gQrtrHelloSent = true;
        }
        gQrtrHelloReceived = true;
        qrtrCtrl(QCOM_QRTR_NEW_SERVER, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, kLocalNode, kLocatorPort, gRemoteNode);
        qrtrCtrl(QCOM_QRTR_NEW_SERVER, kRmtfsService, kRmtfsInstance, kLocalNode, kRmtfsPort, gRemoteNode);
        if (tftp) native_xigua_tftp[3]=qrtrCtrl(QCOM_QRTR_NEW_SERVER,4096,1,kLocalNode,kTftpPort,gRemoteNode)?-1:1;
        if (native_xigua_dcm[0] && native_xigua_tftp[3]==1 && native_xigua_dcm[1]!=1)
            native_xigua_dcm[1]=qrtrCtrl(QCOM_QRTR_NEW_SERVER,0x302,1,kLocalNode,kImsDcmPort,gRemoteNode)?-1:1;
        if (ipaHostEnabled) {
            const int rc = qrtrCtrl(QCOM_QRTR_NEW_SERVER, CI_IPA_SERVICE, CI_QRTR_INSTANCE(CI_HOST_INSTANCE),
                                    kLocalNode, kIpaHostPort, gRemoteNode);
            native_ipa_host[rc ? 7 : 0] = native_ipa_host[rc ? 7 : 0] + 1;
        }
        stage(StQrtr);
        ensureBasebandConfigured();
        break;
    case QCOM_QRTR_NEW_SERVER:
        if (size >= 20) {
            const uint32_t svc = rd32(body + 4), inst = rd32(body + 8), node = rd32(body + 12), port = rd32(body + 16);
            if (svc || inst || node || port) {
                if (inst == 1 && node == gRemoteNode && port) {
                    for (unsigned i = 0; i < 4; ++i) {
                        RadioPeer &peer = radioPeers[i];
                        if (marble_radio_queries[i].service == svc && (peer.node!=node || peer.port!=port)) {
                            if (i==1) msReset();
                            peer = {node, port, peer.txn, false};
                        }
                    }
                }
                if (ipaHostEnabled && ci_is_modem_service(svc, inst) && node == gRemoteNode && port) {
                    native_ipa_host[1] = port;
                    if (native_ipa_init[0]==3 && !native_ipa_init[1] && !observeIpaAp()) {
                        native_ipa_init[12]=qrtrEmit(QCOM_QRTR_DATA,kIpaClientPort,node,port,
                            ipaDma.request,(uint32_t)native_ipa_dma[4]);
                        if (!native_ipa_init[12]) native_ipa_init[0]=4;
                    }
                }
                gQrtrServices++;
                native_modem_stats[13] = (int32_t)gQrtrServices;
                ensureBasebandConfigured();
                if (gBasebandConfigured || xiguaOwner) coachz_baseband_new_server(svc, inst, node, port);
            }
        }
        break;
    case QCOM_QRTR_DEL_SERVER:
        if (size >= 20) {
            const uint32_t svc = rd32(body + 4), node = rd32(body + 12), port = rd32(body + 16);
            for (unsigned i = 0; i < 4; ++i)
                if (svc == marble_radio_queries[i].service && radioPeers[i].node == node && radioPeers[i].port == port)
                    radioPeers[i] = {0, 0, radioPeers[i].txn, false};
            if (svc==CI_IPA_SERVICE && node==gRemoteNode && port==native_ipa_host[1]) {
                native_ipa_notify[7]=0; native_ipa_host[1]=0;
            }
            if (svc==11 && !radioPeers[1].port) { msReset(); native_xigua_uim[2]=0; native_xigua_uim[3]=0; }
            if (gBasebandConfigured || xiguaOwner) coachz_baseband_del_server(svc, node, port);
        }
        break;
    default:
        break;
    }
}

void ipcrtrState(void *, QcomGlinkChannel *, int up) {
    IOLog("MarbleModem GLINK IPCRTR up=%d\n", up);
    msReset();
    if (!up) native_xigua_dcm[1]=0;
    if (tftp && !up) { for (auto &s:tftp->transfer) s={}; native_xigua_tftp[3]=0; }
    if (ipaHostEnabled && !up) {
        native_ipa_notify[7]=0;
        native_xigua_uim[2]=0; native_xigua_uim[3]=0;
        ipaSubscriber=0;
        ipaFilters.count=0;
        ipaPeripheral.mask=0;
        native_ipa_config[10]=0;
        ci_teardown(&ipaHandshake);
        native_ipa_host[1] = 0; native_ipa_host[4] = 0;
    }
    for (auto &peer : radioPeers) peer = {0, 0, peer.txn, false};
    if (up) {
        gQrtrHelloSent = false;
        gQrtrHelloReceived = false;
        gRemoteNode = QCOM_QRTR_NODE_BROADCAST;
        qrtrCtrl(QCOM_QRTR_HELLO, 0, 0, 0, 0, QCOM_QRTR_NODE_BROADCAST);
        gQrtrHelloSent = true;
    }
}
void ipcrtrReceive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
    onQrtrPacket(data, length);
}

// ---- SMP2P & GLINK servicing ----
void serviceSmp2p() {
    if (!gP2p.in) {
        if (volatile uint8_t *in = item(kItemIn, nullptr)) gP2p.in = reinterpret_cast<volatile uint32_t *>(in);
        else return;
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&gP2p, "slave-kernel", &value, &changed)) kickSmp2p();
    if (native_ipa_smp2p[0] && !qcom_smp2p_check_in(gP2p.in, 0, kRemotePid)) {
        const unsigned count = gP2p.in[3] >> 16;
        if (count <= QCOM_SMP2P_MAX_ENTRIES) {
            for (unsigned j = 0; j < count; ++j)
                for (unsigned w = 0; w < 5; ++w)
                    native_ipa_entries[j][w] = gP2p.in[5 + 5 * j + w];
            native_ipa_clock[4] = (int32_t)count;
        }
        const int index = qcom_smp2p_find_in(&gP2p, "ipa");
        if (index >= 0) {
            const uint32_t state = qcom_smp2p_in_value(&gP2p, index);
            native_ipa_smp2p[1] = (uint32_t)index + 1;
            if (state != native_ipa_smp2p[2]) native_ipa_smp2p[4] = native_ipa_smp2p[4] + 1;
            native_ipa_smp2p[2] = state;
            native_ipa_smp2p[3] = native_ipa_smp2p[3] | state;
        }
    }
    gSlave = value;
    native_modem_stats[3] = (int32_t)value;
    if (changed & value & kFatal) readCrashReason();
    if ((value & kHandover) && !gHandedOver) {
        gHandedOver = true;
        voteMssRail(0);
        printf("MarbleModem handover complete (mss.lvl released)\n");
    }
}

void serviceGlink() {
    if (!gGlinkStarted) return;
    if (!gGlink.rx.data) {
        uint32_t size = 0;
        if (volatile uint8_t *rx = item(kItemGlinkRx, &size)) qcom_glink_set_rx(&gGlink, rx, size);
    }
    qcom_glink_poll(&gGlink);
    pumpGlinkTx();
    native_modem_stats[9] = (int32_t)gGlink.rx_messages;
    native_modem_stats[10] = (int32_t)gGlink.tx_messages;
    if (gGlink.version_agreed && native_modem_stats[0] == StReady) stage(StGlink);
}

void service(uint32_t bits) {
    if (bits & (kEvSmp2p | kEvGlink)) serviceSmp2p();
    if (bits & (kEvGlink | kEvSend)) serviceGlink();
}

template <typename F> bool waitUntil(uint32_t ms, F done) {
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    while (!done()) {
        const uint64_t now = mach_absolute_time();
        if (now >= deadline) return done();
        uint64_t left = 0;
        absolutetime_to_nanoseconds(deadline - now, &left);
        service(waitEvents((uint32_t)(left / 1000000) + 1));
    }
    return true;
}

bool startGlink() {
    int rc = allocItem(kItemGlinkDesc, 32);
    if (!rc) rc = allocItem(kItemGlinkTx, kGlinkFifo);
    uint32_t size = 0;
    volatile uint8_t *desc = item(kItemGlinkDesc, nullptr), *txf = item(kItemGlinkTx, &size);
    if (rc || !desc || !txf) { fail(StGlink, rc ? rc : -2); return false; }
    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(desc);
    const QcomGlinkFifo tx = {&d[1], &d[0], txf, size}, rx = {&d[3], &d[2], nullptr, 0};
    qcom_glink_init(&gGlink, tx, rx, kickGlink, nullptr);
    gIpcrtrStorage = static_cast<uint8_t *>(IOMallocData((vm_size_t)kIpcrtrIntentSize * kIpcrtrIntentCount));
    if (!gIpcrtrStorage) { fail(StGlink, -12); return false; }
    const QcomGlinkClient client = {ipcrtrState, ipcrtrReceive};
    gIpcrtr = qcom_glink_channel(&gGlink, "IPCRTR", kIpcrtrIntentSize, kIpcrtrIntentCount, gIpcrtrStorage, &client, nullptr, 0);
    if (!gIpcrtr) { fail(StGlink, -5); return false; }
    return true;
}

bool shutdownModem() {
    return scmOk(scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasModem, 0, 0));
}

unsigned gMaxStage = 999;

bool bootModem() {
    // Wait for Data volume & ADSP IPCC/QMP readiness.
    stage(StWait);
    for (unsigned tries = 0; tries < 300; ++tries) {
        if (__atomic_load_n(&native_gpu_addon_stage, __ATOMIC_ACQUIRE) >= 1 && marble_adsp_ready_for_modem() > 0) break;
        IOSleep(100);
    }
    if (marble_adsp_ready_for_modem() <= 0) { fail(StWait, -60); return false; }
    if (gMaxStage <= StWait) return false;

    if (!mapWindow(gSmemW, kSmem, kSmemSize) || !mapWindow(gMutex, kMutex, 0x1000) || !mapWindow(gRsc, kRscDrv, 0x10000)) {
        fail(StMapped, -12);
        return false;
    }
    gSmem = {gSmemW.va, (uint32_t)kSmemSize};
    gLayout = qcom_rsc_layout(rd(gRsc, 0));
    if (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &gPart)) {
        fail(StMapped, -2);
        return false;
    }
    stage(StMapped);
    if (gMaxStage <= StMapped) return false;

    // Open modem.mbn on Data volume.
    FwFile fw = {};
    fw.ctx = vfs_context_kernel();
    int err = vnode_open(kModemFwPath, FREAD, 0, 0, &fw.vp, fw.ctx);
    if (err) {
        printf("MarbleModem %s not found (err=%d)\n", kModemFwPath, err);
        fail(StFirmware, err);
        return false;
    }
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    if ((err = vnode_getattr(fw.vp, &va, fw.ctx)) != 0 || vnode_vtype(fw.vp) != VREG || va.va_data_size < 4096) {
        vnode_close(fw.vp, FREAD, fw.ctx);
        fail(StFirmware, err ? err : EINVAL);
        return false;
    }
    fw.size = va.va_data_size;
    native_modem_stats[7] = (int32_t)(fw.size >> 10);

    static QcomMdtImage mdt;
    if ((err = qcom_mdt_parse(&mdt, fw.size, fwRead, &fw)) != 0) {
        vnode_close(fw.vp, FREAD, fw.ctx);
        fail(StFirmware, err);
        return false;
    }
    unsigned online = 0;
    if (PE_parse_boot_argn("marble-online", &online, sizeof(online)) && online == 1)
        native_radio_online[0] = 1;
    unsigned ipaStage = 0;
    if (!PE_parse_boot_argn("marble-ipa-stage", &ipaStage, sizeof(ipaStage)) || ipaStage>kLastIpaStage) ipaStage=0;
    if (ipaStage) {
        const int ipaRc = prepareIpaFirmware();
        native_ipa_stage_stats[1] = ipaRc;
        if (!ipaRc) native_ipa_stage_stats[0] = 6;
        IOLog("MarbleModem IPA firmware step=%d status=%d\n", native_ipa_stage_stats[0], ipaRc);
    }
    stage(StFirmware);
    if (gMaxStage <= StFirmware) { vnode_close(fw.vp, FREAD, fw.ctx); return false; }

    int rmtfsRc = initRmtfs();
    if (rmtfsRc) {
        vnode_close(fw.vp, FREAD, fw.ctx);
        fail(StRmtfs, rmtfsRc);
        return false;
    }
    native_xigua_sim_slots[0]=ipaStage>=66;
    native_xigua_wds[0]=ipaStage>=25 && native_radio_online[0];
    native_xigua_link[0]=ipaStage>=26 && native_xigua_wds[0];
    native_xigua_dial[0]=ipaStage>=54 && native_xigua_link[0];
    native_xigua_pickup[0]=ipaStage>=60 && native_xigua_link[0];
    native_xigua_repeat[0]=ipaStage>=62 && native_xigua_pickup[0];
    if (ipaStage>=29 && native_xigua_link[0]) startMarbleCell();
    native_xigua_recheck[0]=ipaStage>=27 && native_xigua_link[0];
    native_xigua_packets[0]=ipaStage>=30 && native_xigua_link[0];
    native_xigua_timers[0]=ipaStage>=31;
    native_xigua_auto[0]=ipaStage>=32 && native_xigua_link[0];
    native_xigua_voice[0]=ipaStage>=33 && native_xigua_link[0];
    native_xigua_voice[36]=ipaStage>=47 && native_xigua_voice[0];
    native_xigua_voice[37]=-1;
    native_xigua_voice2[0]=ipaStage>=68 && native_xigua_voice[0];
    native_xigua_voice2[36]=native_xigua_voice2[0];
    native_xigua_voice2[37]=-1;
    for (unsigned i=7;i<28;++i) native_xigua_voice2[i]=-1;
    native_xigua_dcm[0]=ipaStage>=34 && native_xigua_voice[0];
    native_xigua_ims[0]=ipaStage>=35 && native_xigua_dcm[0];
    native_xigua_ims2[0]=ipaStage>=91 && native_xigua_ims[0];
    native_xigua_dds[0]=ipaStage>=93 && native_xigua_wds[0];
    if ((ipaStage==36 || ipaStage==37 || ipaStage>=72) && native_xigua_ims[0]) native_xigua_fwopen[0]=4;
    for (unsigned i=7;i<28;++i) native_xigua_voice[i]=-1;
    native_xigua_lte[0]=(ipaStage==28 || ipaStage==29 || ipaStage==31) && native_xigua_link[0];
    native_xigua_pref[0]=(ipaStage==26 || ipaStage==30 || native_xigua_lte[0]) && native_xigua_link[0];
    native_xigua_wan[0]=ipaStage>=24;
    native_xigua_nas[0]=ipaStage>=23;
    native_xigua_nas2[0]=ipaStage>=67;
    native_xigua_abp[0]=ipaStage>=69 && native_xigua_wds[0];
    if (ipaStage>=22) { native_xigua_tftp[0]=1; native_xigua_tftp[1]=mft_load(); }
    stage(StRmtfs);
    if (gMaxStage <= StRmtfs) { vnode_close(fw.vp, FREAD, fw.ctx); return false; }

    // Register MPSS IPCC callback and set up SMP2P.
    marble_adsp_set_mpss_irq(mpssIrq, nullptr);
    if ((err = allocItem(kItemOut, QCOM_SMP2P_ITEM_BYTES)) != 0) {
        vnode_close(fw.vp, FREAD, fw.ctx);
        fail(StSmp2p, err);
        return false;
    }
    qcom_smp2p_init_out(&gP2p, reinterpret_cast<volatile uint32_t *>(item(kItemOut, nullptr)), 0, kRemotePid);
    gStopEntry = qcom_smp2p_add_entry(&gP2p, "master-kernel");
    // The SM7475 DT names both directions "ipa". Leave all AP bits clear
    // until the hardware and clocks are actually configured.
    if (native_ipa_stage_stats[0] == 6)
        native_ipa_smp2p[0] = (uint32_t)(qcom_smp2p_add_entry(&gP2p, "ipa") + 1);
    kickSmp2p();
    stage(StSmp2p);
    if (gMaxStage <= StSmp2p) { vnode_close(fw.vp, FREAD, fw.ctx); return false; }

    // Skip AOSS QMP load_state for mss/modem: sending it on SM7475 triggered an AOP reset,
    // and PAS bring-up works without deep-sleep load_state tracking.
    stage(StLoadState);
    if (gMaxStage <= StLoadState) { vnode_close(fw.vp, FREAD, fw.ctx); return false; }

    // Vote VDD_MODEM (mss.lvl = 0x180) and cx.lvl = 0x180 via TCS 2 (single-cmd poll).
    // marble_live.dts: mss.lvl (phandle 0x9c) boots at 0x10 (OFF); Modem PAS requires it ON!
    native_modem_stats[4] = 71;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    uint32_t cxIdx = 0, mssIdx = 0;
    bool dbOk = db && readCmdDb(db) && !qcom_cmd_db_find(db, kCmdDbSize, "cx.lvl", &gCx) &&
                !qcom_cmd_db_find(db, kCmdDbSize, "mss.lvl", &gMx) &&
                !qcom_rpmh_level_index(&gCx, 0x180u, &cxIdx) && !qcom_rpmh_level_index(&gMx, 0x180u, &mssIdx);
    QcomRpmhResource ipaClock = {};
    const bool requestIpa = ipaStage >= 2 && native_ipa_stage_stats[0] == 6;
    if (requestIpa) {
        native_ipa_clock[0] = dbOk ? qcom_cmd_db_find(db, kCmdDbSize, "IP0", &ipaClock) : QcomRpmhNoDb;
        native_ipa_clock[1] = (int32_t)ipaClock.address;
    }
    if (db) IOFreeData(db, kCmdDbSize);
    int railRc = dbOk ? voteOneRpmh(gCx.address, cxIdx) : -2;
    if (!railRc) railRc = voteMssRail(mssIdx);
    native_modem_stats[5] = railRc;
    if (railRc) {
        vnode_close(fw.vp, FREAD, fw.ctx);
        fail(StRails, railRc);
        return false;
    }
    if (requestIpa && !native_ipa_clock[0] && ipaClock.address) {
        // clk-rpmh BCM: commit, valid, X=0, Y=1 (minimum enable vote).
        constexpr uint32_t enable = (1u << 30) | (1u << 29) | 1u;
        native_ipa_clock[2] = (int32_t)enable;
        native_ipa_clock[3] = voteOneRpmh(ipaClock.address, enable);
        if (ipaStage >= 3 && !native_ipa_clock[3]) probeIpa();
        if (ipaStage >= 4 && native_ipa_probe[0] == 5) {
            native_ipa_pas[10] = prepareIpaFirmware(true);
            if (native_ipa_stage_stats[0] == 5 && native_ipa_stage_stats[6]) native_ipa_stage_stats[0] = 6;
            native_ipa_pas[11] = 1;
            if (ipaStage >= 5 && native_ipa_pas[0] == 5 && !native_ipa_pas[10]) {
                if (ipaStage >= 6) prepareIpaDomain();
                if (ipaStage >= 7) native_ipa_dma[1] = buildIpaDma();
                if (ipaStage >= 8) native_ipa_ap[1] = activateIpaAp();
                if (ipaStage >= 9) native_ipa_gsi[1] = prepareGsiRings();
                if (ipaStage >= 10) native_ipa_cmd[1] = ipaCommandTest(ipaStage >= 11);
                if (ipaStage >= 12) native_ipa_init[1] = initIpaTables();
                native_ipa_complete[0] = ipaStage >= 13;
                native_ipa_filter[0] = ipaStage >= 14;
                native_ipa_config[0] = ipaStage >= 17;
                native_ipa_publish[0] = ipaStage >= 18;
                native_ipa_notify[0] = ipaStage >= 19;
                xiguaOwner = ipaStage >= 20;
                native_xigua_data[0] = ipaStage >= 21;
                ci_setup(&ipaHandshake);
                ipaHostEnabled = true;
            }
        }
    }
    stage(StRails);
    if (gMaxStage <= StRails) { vnode_close(fw.vp, FREAD, fw.ctx); return false; }

    // Authenticate metadata + stream loadable segments into mpss_region@8bc00000.
    native_modem_stats[4] = 72;
    const uint64_t metaBytes = qcom_mdt_metadata_size(&mdt);
    IOBufferMemoryDescriptor *meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
        metaBytes, 0xfffffffffffff000ULL);
    if (!meta || meta->prepare() != kIOReturnSuccess) {
        if (meta) meta->release();
        vnode_close(fw.vp, FREAD, fw.ctx);
        fail(StLoaded, -12);
        return false;
    }
    uint8_t *metaVa = static_cast<uint8_t *>(meta->getBytesNoCopy());
    int loadRc = qcom_mdt_metadata(&mdt, fwRead, &fw, metaVa, metaBytes) ? -5 : 0;
    if (!loadRc) {
        if (gMaxStage == 731) {
            const ScmResult r1 = scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED, qcom_scm_args(1, 0, 0, 0), 1, 0, 0);
            const ScmResult r4 = scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED, qcom_scm_args(1, 0, 0, 0), 4, 0, 0);
            const ScmResult r9 = scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_IS_SUPPORTED, qcom_scm_args(1, 0, 0, 0), 9, 0, 0);
            native_modem_stats[9]  = (int32_t)r1.x0;
            native_modem_stats[10] = (int32_t)r1.x1;
            native_modem_stats[11] = (int32_t)r4.x0;
            native_modem_stats[12] = (int32_t)r4.x1;
            native_modem_stats[13] = (int32_t)r9.x0;
            native_modem_stats[14] = (int32_t)r9.x1;
            meta->complete(); meta->release();
            vnode_close(fw.vp, FREAD, fw.ctx);
            return false;
        }
        uint64_t metaPhys = 0;
        if (gMaxStage == 730 || gMaxStage == 740 || gMaxStage == 1 || gMaxStage == 8 || gMaxStage == 999) {
            // Place metadata in unused < 4 GiB cvp_region@9ee00000 (disjoint from mpss_region@8bc00000..9ee00000)
            // because TZ XPU-locks metaPhys from PAS_INIT_IMAGE until PAS_AUTH_AND_RESET and requires < 4 GiB for MPSS.
            constexpr uint64_t kMetaScratchPhys = 0x9ee00000ULL;
            Window metaWin = {};
            const uint64_t mapLen = (metaBytes + 0x3fffULL) & ~0x3fffULL;
            if (!mapWindow(metaWin, kMetaScratchPhys, mapLen, kIOMapWriteCombineCache)) {
                loadRc = -12;
            } else {
                for (uint64_t i = 0; i < metaBytes; ++i) metaWin.va[i] = metaVa[i];
                __asm__ volatile("dsb sy" ::: "memory");
                unmap(metaWin);
                metaPhys = kMetaScratchPhys;
            }
        } else {
            cleanToPoc(metaVa, metaBytes);
            metaPhys = meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
        }
        native_modem_stats[9] = (int32_t)(metaPhys & 0xffffffffu);
        native_modem_stats[10] = (int32_t)(metaPhys >> 32);
        if (gMaxStage <= 72) {
            meta->complete(); meta->release();
            vnode_close(fw.vp, FREAD, fw.ctx);
            return false;
        }
        const uint32_t pasId = (gMaxStage >= 1000 && gMaxStage < 1064) ? (gMaxStage - 1000u) : kPasModem;
        native_modem_stats[4] = 73;
        if (!loadRc && !scmOk(scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), pasId, metaPhys, 0)))
            loadRc = -1;
        else if (!loadRc && mdt.relocatable && gMaxStage != 73 && gMaxStage != 730) {
            native_modem_stats[4] = 74;
            if (!scmOk(scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0), pasId, kModemBase, qcom_mdt_span(&mdt))))
                loadRc = -2;
        }
    }
    if (gMaxStage <= 74 || gMaxStage == 730 || gMaxStage == 740) {
        meta->complete(); meta->release();
        vnode_close(fw.vp, FREAD, fw.ctx);
        return false;
    }
    auto copyWc = [](volatile uint8_t *dst, const uint8_t *src, size_t n) {
        size_t i = 0;
        while (i < n && (((uintptr_t)(dst + i) | (uintptr_t)(src + i)) & 7u)) {
            dst[i] = src[i];
            ++i;
        }
        for (; i + 8 <= n; i += 8) {
            uint64_t v;
            memcpy(&v, src + i, 8);
            *reinterpret_cast<volatile uint64_t *>(dst + i) = v;
        }
        for (; i < n; ++i) dst[i] = src[i];
    };
    auto zeroWc = [](volatile uint8_t *dst, size_t n) {
        size_t i = 0;
        while (i < n && ((uintptr_t)(dst + i) & 7u)) {
            dst[i] = 0;
            ++i;
        }
        for (; i + 8 <= n; i += 8) *reinterpret_cast<volatile uint64_t *>(dst + i) = 0;
        for (; i < n; ++i) dst[i] = 0;
    };
    if (!loadRc) {
        native_modem_stats[4] = 99;
        constexpr size_t kChunk = 256 * 1024;
        uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(kChunk));
        if (!bounce) loadRc = -12;
        for (unsigned i = 0; !loadRc && i < mdt.count; ++i) {
            const QcomMdtSegment &s = mdt.segment[i];
            uint64_t at = 0;
            if (!s.load) continue;
            native_modem_stats[4] = 1000 + (int32_t)i * 10 + 1;
            if (qcom_mdt_place(&mdt, i, kModemBase, kModemSize, &at)) { loadRc = -7; break; }
            const uint64_t segBase = (kModemBase + at) & ~0x3fffULL;
            const uint64_t segLead = (kModemBase + at) - segBase;
            const uint64_t segMapLen = (segLead + s.memory_size + 0x3fffULL) & ~0x3fffULL;
            Window segWin = {};
            if (!mapWindow(segWin, segBase, segMapLen, kIOMapWriteCombineCache)) { loadRc = -12; break; }
            volatile uint8_t *to = segWin.va + segLead;
            for (uint64_t done = 0; !loadRc && done < s.file_size;) {
                const size_t n = s.file_size - done < kChunk ? (size_t)(s.file_size - done) : kChunk;
                native_modem_stats[4] = 1000 + (int32_t)i * 10 + 2;
                if (fwRead(&fw, s.file_offset + done, bounce, n)) { loadRc = -5; break; }
                native_modem_stats[4] = 1000 + (int32_t)i * 10 + 3;
                copyWc(to + done, bounce, n);
                done += n;
            }
            native_modem_stats[4] = 1000 + (int32_t)i * 10 + 4;
            if (!loadRc && s.memory_size > s.file_size) zeroWc(to + s.file_size, (size_t)(s.memory_size - s.file_size));
            __asm__ volatile("dsb sy" ::: "memory");
            native_modem_stats[4] = 1000 + (int32_t)i * 10 + 5;
            unmap(segWin);
            native_modem_stats[4] = 1000 + (int32_t)i * 10 + 6;
        }
        if (bounce) IOFreeData(bounce, kChunk);
    }
    vnode_close(fw.vp, FREAD, fw.ctx);
    if (loadRc) {
        meta->complete(); meta->release();
        fail(StLoaded, loadRc);
        return false;
    }
    stage(StLoaded);
    if (gMaxStage <= StLoaded) { meta->complete(); meta->release(); return false; }

    if (!startGlink()) {
        meta->complete(); meta->release();
        return false;
    }
    gGlinkStarted = false;
    const uint64_t began = mach_absolute_time();
    gSlave = 0;
    gHandedOver = false;
    __atomic_fetch_and(&gPending, ~(kEvSmp2p | kEvGlink), __ATOMIC_ACQ_REL);
    const uint32_t gen = __atomic_load_n(&gSmp2pGeneration, __ATOMIC_ACQUIRE);

    native_modem_stats[4] = 190;
    if (!scmOk(scmCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), kPasModem, 0, 0))) {
        meta->complete(); meta->release();
        fail(StStarted, -3);
        return false;
    }
    stage(StStarted);

    const bool ready = waitUntil(10000, [gen] {
        if (__atomic_load_n(&gSmp2pGeneration, __ATOMIC_ACQUIRE) == gen) return false;
        serviceSmp2p();
        return (gSlave & (kReady | kFatal | kStopAck)) == kReady || (gSlave & kFatal);
    });
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    native_modem_stats[8] = (int32_t)(ns / 1000000);
    meta->complete();
    meta->release();

    if (!ready || (gSlave & kFatal)) {
        readCrashReason();
        fail(StReady, ready ? -5 : -60);
        shutdownModem();
        return false;
    }
    stage(StReady);
    gGlinkStarted = true;
    serviceGlink();
    return true;
}

#include "MarbleWan.inc"
#if defined(MARBLE_IOS27)
#include "MarbleMotionPolicy.h"
extern "C" { extern volatile uint32_t native_xigua_input[40],marble_backlight_stats[8]; volatile uint64_t marble_radio_wait[4]; }
#endif

void modemThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "marble-modem");
    if (!bootModem()) return;
    if (native_xigua_fwopen[0]==4) bbWatchStart();
    uint64_t lastReport = mach_absolute_time();
    unsigned seconds = 0, earlySamples = 0;
    uint64_t lastUim=lastReport;
#if defined(MARBLE_IOS27)
    MarbleMotion::RadioIdle idleRadio;
    uint64_t lastRx=0,lastTx=0;
    uint32_t lastBits=0;
#endif
    for (;;) {
#if defined(MARBLE_IOS27)
        // Leave all doorbells immediate. Relax only the fallback timeout after
        // quiet iterations, never during calls, data activity or outstanding TX.
        const bool busy=lastBits || gTxCount || baseband.tx.produced!=baseband.tx.reclaimed ||
            baseband.rx_packets!=lastRx || baseband.tx.produced!=lastTx ||
            native_xigua_input[12]!=0;
        lastRx=baseband.rx_packets;lastTx=baseband.tx.produced;
        const unsigned wait=idleRadio.delay(gBasebandConfigured,
            marble_backlight_stats[0]!=3 || marble_backlight_stats[7],busy);
        const uint32_t bits=waitEvents(wait);
        lastBits=bits;
        ++marble_radio_wait[(wait==8?2:0)+(bits?1:0)];
#else
        const uint32_t bits = waitEvents(gBasebandConfigured ? 2 : 10);
#endif
        service(bits | (gTxCount ? kEvSend : 0));
        if (gSlave&kFatal) {
            msReset();
            reconcileControl();
            mwPoll();
            if (gBasebandConfigured) coachz_baseband_poll();
            bbWatchStop();
            fail(StQrtr,-EIO);
            return;
        }
        mft_poll();
        maybePublishWanRules();
        notifyWanRules();
        reconcileControl();
        msPoll();
        if (!native_xigua_nas2[0]) nasPoll();
        mwPoll();
        if (gBasebandConfigured && !gTxCount) coachz_baseband_poll();
        if (native_xigua_ims[0] && gTxCount<24) marbleIms::poll();
        uint64_t now = mach_absolute_time(), ns = 0;
        absolutetime_to_nanoseconds(now - lastReport, &ns);
        if (ns >= 10000000000ULL) {
            lastUim=now;
            lastReport = now;
            seconds += (unsigned)(ns / 1000000000ULL);
            IOLog("MarbleModem %us: stage=%d irqs=%d slave=0x%x rmtfs=%d glink=%d/%d qrtr=%d/%d svcs=%d\n",
                  seconds, native_modem_stats[0], native_modem_stats[2], native_modem_stats[3],
                  native_modem_stats[6], native_modem_stats[9], native_modem_stats[10],
                  native_modem_stats[11], native_modem_stats[12], native_modem_stats[13]);
            if (native_ipa_ap[0] == 6 && !native_ipa_ap[12]) observeIpaAp();
            if (native_ipa_cmd[0]>=6 && seconds<=180) ipaCommandSnapshot();
            radioSeconds = seconds;
            if (seconds>=90) bbWatchStop();
            if ((native_ipa_stage_stats[0] || native_radio_online[0]) && (seconds <= 180 || native_xigua_wan[0])) queryRadio();
            if (gBasebandConfigured) coachz_baseband_report(seconds);
        } else if (native_ipa_notify[0] && earlySamples<16 && radioPeers[1].port &&
                   (!native_xigua_uim[2] || msTransition())) {
            uint64_t elapsed=0;
            absolutetime_to_nanoseconds(now-lastUim,&elapsed);
            // Keep the bounded xigua startup cadence during personalization.
            // Never overlap the full 10s poll or replace a fresh transaction.
            if (elapsed>=2000000000ULL && ns<8000000000ULL) {
                ++earlySamples; lastUim=now; if (!radioPeers[1].waiting) queryRadio(true);
            }
        }
        if (ns<9000000000ULL) mrPoll();
    }
}
}  // namespace

extern "C" void marble_modem_start(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("marble-modem", &enabled, sizeof(enabled)) || !enabled) return;
    if (native_modem_stats[0]) return;
    gMaxStage = enabled == 1 ? 999u : enabled;
    thread_t thread = nullptr;
    if (kernel_thread_start(modemThread, nullptr, &thread) != KERN_SUCCESS) {
        fail(StWait, -7);
        return;
    }
    thread_deallocate(thread);
}

extern "C" unsigned marble_modem_report(char *out, unsigned capacity) {
    if (!out || capacity < 128) return 0;
    return (unsigned)snprintf(out, capacity,
        "Modem stage=%d err=%d irqs=%d slave=0x%x assign=%d rmtfs=%d fwKiB=%d readyMs=%d glink=%d/%d qrtr=%d/%d svcs=%d scm=%d/%d %s\n",
        native_modem_stats[0], native_modem_stats[1], native_modem_stats[2], native_modem_stats[3],
        native_modem_stats[5], native_modem_stats[6], native_modem_stats[7], native_modem_stats[8],
        native_modem_stats[9], native_modem_stats[10], native_modem_stats[11], native_modem_stats[12],
        native_modem_stats[13], native_modem_stats[14], native_modem_stats[15], native_modem_text);
}
