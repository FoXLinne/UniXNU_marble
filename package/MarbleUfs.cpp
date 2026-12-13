// SPDX-License-Identifier: BSD-2-Clause-Patent
// Marble SM7475 UFS transport: multi-slot concurrent command queue, GIC SPI 265
// completion interrupt with adaptive hybrid wait, zero-copy PRDT DMA, optional
// ATOS-verified Stage-1 WB-IS coherent DMA fast path with atomic bypass rollback,
// and concurrent root-window read pool. Stream ID 0xe0 and SPI 265 come from
// marble_live.dts (ufshc@1d84000).
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <arm/machine_routines.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/crypto/sha2.h>
#include <pexpert/pexpert.h>
#include <sys/param.h>
#include <vm/vm_kern.h>
extern "C" {
#include <kern/ast.h>
}
#include "RootDiagnostics.h"
#include "TransferPoll.h"
#include "CompletionWait.h"
#include "SmmuTakeover.h"
#include "MarbleStorageCore.h"
#include "MarbleUfs.h"
#include "MarbleRtc.h"

extern "C" {
uint8_t marble_rtc_header_before[4096];
void native_marble_audio_dma_prepare(uintptr_t);
IOReturn armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
IOReturn armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));
}

namespace {
UfsRootDiagnostics gRootDiagnostic;
bool gRootDiagnosticEnabled = true;

void rootDiagnosticFailure(const char *why) {
  char report[2048];
  formatUfsRootDiagnostics(report, sizeof(report), gRootDiagnostic, why, "MarbleUfs");
  IOLog("%s", report);
}

static uint32_t read32(uintptr_t base, unsigned offset) {
  return *reinterpret_cast<volatile uint32_t *>(base + offset);
}
static void write32(uintptr_t base, unsigned offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

static uintptr_t mapPhys(uint64_t address, uint64_t bytes, OSSharedPtr<IOMemoryMap> &keep) {
  auto *memory = IODeviceMemory::withRange(address, bytes);
  if (!memory) return 0;
  keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
  memory->release();
  return keep ? keep->getVirtualAddress() : 0;
}

static void smmuBypassStream(uint16_t stream, OSSharedPtr<IOMemoryMap> &keep, uint32_t *report,
                             uint64_t dma, uint64_t bytes) {
  uintptr_t smmu = mapPhys(0x15000000ULL, 0xd0000, keep);
  if (!smmu) {
    panic("NATIVE_UFS smmu: map failed");
  }
  // hostStopQueue has quiesced the firmware's UFS requests. Release its exact
  // stream entry before installing the native physical-address context.
  unsigned groups = MIN(read32(smmu, 0x20) & 255U, 128U);
  for (unsigned index = 0; index < groups; index++) {
    unsigned offset = 0x800 + 4 * index;
    if (read32(smmu, offset) == (0x80000000U | stream)) write32(smmu, offset, 0);
  }
  __asm__ volatile("dsb sy" ::: "memory");
  UfsSmmuPlan plan = planUfsSmmu(stream, dma, bytes, [smmu](unsigned offset) { return read32(smmu, offset); });
  gRootDiagnostic.smmuId1 = read32(smmu, 0x24);
  gRootDiagnostic.smmuId2 = read32(smmu, 0x28);
  gRootDiagnostic.smmuSlot = plan.slot;
  if (plan.error) {
    gRootDiagnostic.stage = "SMMU planning";
    gRootDiagnostic.result = static_cast<uint32_t>(kIOReturnNotReady);
    gRootDiagnostic.smr = plan.smr;
    gRootDiagnostic.s2cr = plan.s2cr;
    rootDiagnosticFailure(plan.error);
    panic("NATIVE_UFS smmu: %s slot=%u smr=%x s2cr=%x", plan.error, plan.slot, plan.smr, plan.s2cr);
  }
  unsigned bank = plan.bank, index = plan.slot;
  uintptr_t cb = smmu + (plan.pages + bank) * 4096;
  const char *failure = configureUfsSmmu(plan, stream,
    [smmu](unsigned offset) { return read32(smmu, offset); },
    [smmu](unsigned offset, uint32_t value) {
      write32(smmu, offset, value);
      __asm__ volatile("dsb sy" ::: "memory");
    });
  uint32_t smr = read32(smmu, 0x800 + 4 * index), s2cr = read32(smmu, 0xc00 + 4 * index);
  uint32_t cbar = read32(smmu, 0x1000 + 4 * bank), sctlr = read32(cb, 0x0);
  gRootDiagnostic.smr = smr;
  gRootDiagnostic.s2cr = s2cr;
  gRootDiagnostic.cbar = cbar;
  gRootDiagnostic.sctlr = sctlr;
  gRootDiagnostic.smmuId2 = read32(smmu, 0x28);
  gRootDiagnostic.cba2r = read32(smmu, 0x1800 + 4 * bank);
  if (failure) {
    gRootDiagnostic.stage = "SMMU readback";
    gRootDiagnostic.result = static_cast<uint32_t>(kIOReturnNotReady);
    rootDiagnosticFailure(failure);
    panic("NATIVE_UFS smmu: %s idx=%u bank=%u cba2r=%x", failure, index, bank, gRootDiagnostic.cba2r);
  }
  report[0] = index | (bank << 16);
  report[1] = cbar;
  report[2] = sctlr;
  if (stream == 0xe0) native_marble_audio_dma_prepare(smmu);
}

#include "RootTransportLayout.h"

struct UfsHost {
  OSSharedPtr<IOMemoryMap> hcMap, smmuMap;
  uintptr_t hc;
  IOBufferMemoryDescriptor *dma;
  uint8_t *virt;
  uint64_t phys;
  uint32_t dmaBytes;
  IOLock *lock;
  bool ready;
  bool poisoned = false;
  uintptr_t smmu = 0, cb = 0;
};
UfsHost gHost = { OSSharedPtr<IOMemoryMap>(), OSSharedPtr<IOMemoryMap>(), 0, nullptr, nullptr, 0, 0, nullptr, false };

static volatile uint32_t gPoisonLatched = 0;
static IOReturn recordTransport(IOReturn result, uint32_t ocs) {
  if (gHost.poisoned) {
    if (__atomic_exchange_n(&gPoisonLatched, 1U, __ATOMIC_ACQ_REL) != 0U) {
      return result;
    }
  }
  gRootDiagnostic.result = static_cast<uint32_t>(result);
  gRootDiagnostic.ocs = ocs;
  if (result != kIOReturnSuccess && (gRootDiagnosticEnabled || gHost.poisoned)) {
    gRootDiagnostic.hcs = read32(gHost.hc, 0x30);
    gRootDiagnostic.hce = read32(gHost.hc, 0x34);
    gRootDiagnostic.doorbell = read32(gHost.hc, 0x58);
    gRootDiagnostic.interrupt = read32(gHost.hc, 0x20);
    gRootDiagnostic.list = uint64_t(read32(gHost.hc, 0x50)) |
                          (uint64_t(read32(gHost.hc, 0x54)) << 32);
    gRootDiagnostic.runStop = read32(gHost.hc, 0x60);
    gRootDiagnostic.ahit = read32(gHost.hc, 0x18);
    for (unsigned i = 0; i < 5; ++i) gRootDiagnostic.uic[i] = read32(gHost.hc, 0x38 + 4 * i);
    if (gHost.smmu && gHost.cb) {
      gRootDiagnostic.gfsr = read32(gHost.smmu, 0x48);
      gRootDiagnostic.gsyn = read32(gHost.smmu, 0x54);
      gRootDiagnostic.fsr = read32(gHost.cb, 0x58);
      gRootDiagnostic.fsyn = read32(gHost.cb, 0x68);
      gRootDiagnostic.far = uint64_t(read32(gHost.cb, 0x60)) |
                            (uint64_t(read32(gHost.cb, 0x64)) << 32);
    }
  }
  return result;
}

static void cacheCivac(const void *start, size_t length) {
  uintptr_t address = reinterpret_cast<uintptr_t>(start) & ~uintptr_t(63);
  uintptr_t end = reinterpret_cast<uintptr_t>(start) + length;
  for (; address < end; address += 64) {
    __asm__ volatile("dc civac, %0" :: "r"(address) : "memory");
  }
  __asm__ volatile("dsb sy" ::: "memory");
}

static void cacheClean(const void *start, size_t length) {
  uintptr_t address = reinterpret_cast<uintptr_t>(start) & ~uintptr_t(63);
  uintptr_t end = reinterpret_cast<uintptr_t>(start) + length;
  for (; address < end; address += 64) {
    __asm__ volatile("dc cvac, %0" :: "r"(address) : "memory");
  }
  __asm__ volatile("dsb sy" ::: "memory");
}

static inline void ufsCoherentRelease(void) { __asm__ volatile("dsb ishst" ::: "memory"); }
static inline void ufsCoherentAcquire(void) { __asm__ volatile("dsb ish" ::: "memory"); }

#include "MarbleWifiDma.inc"

// Device-owned cache lines must not be written back over DMA results. All
// callers use complete 64-byte lines from page-aligned buffers.
static void cacheInvalidate(const void *start, size_t length) {
  __asm__ volatile("dsb sy" ::: "memory");
  uintptr_t address = reinterpret_cast<uintptr_t>(start);
  for (uintptr_t end = address + length; address < end; address += 64) {
    __asm__ volatile("dc ivac, %0" :: "r"(address) : "memory");
  }
  __asm__ volatile("dsb sy" ::: "memory");
}

static void hostWrite(unsigned offset, uint32_t value) {
  __asm__ volatile("dsb sy" ::: "memory");
  write32(gHost.hc, offset, value);
  __asm__ volatile("dsb sy" ::: "memory");
}

#include "RootQueue.h"

// Completion interrupt and zero-copy hooks consumed by RootCommands.h.
static uint32_t hostCompletionCount(unsigned slot);
static bool hostInterruptMode(void);
static void hostWaitCompletion(unsigned slot, uint32_t seen, uint64_t started);
static void hostWaitDone(uint64_t started);
static uint64_t hostDmaAddress(const void *va);
#include "RootCommands.h"

// ---- Completion interrupt (GIC SPI 265, level high, marble_live.dts 0x109) ----------------
constexpr uint32_t kMarbleUfsIrq = 265 + 32;
static bool gIrqMode = false;
static uint32_t gWaitMode = kUfsWaitSpin;
static uint64_t gSpinTicks = 0;
static uint32_t gSpinTicksUs = ~0U;
static volatile uint32_t gActiveSlotsConfig = 1;
static volatile uint32_t gListMode = 0;
static volatile uint64_t gIrqs = 0, gIrqSleeps = 0, gIrqWakes = 0, gIrqWakeTicks = 0,
                         gIrqWakeMaxTicks = 0, gIrqTimeouts = 0;
static volatile uint64_t gWaitPauses = 0, gWaitPauseTicks = 0, gWaitYields = 0;
static volatile uint64_t gWaitRange[kUfsWaitRanges] = {};
struct alignas(64) UfsSlotSpin { volatile uint64_t pauses, ticks; };
static UfsSlotSpin gSlotSpin[kSlots];
static volatile uint64_t gSlotDoneAt[kSlots] = {};

static uint32_t hostCompletionCount(unsigned slot) {
  return __atomic_load_n(&gSlotGen[slot], __ATOMIC_ACQUIRE);
}
static bool hostInterruptMode(void) { return gIrqMode && !gHostPanic; }

static void hostWaitCompletion(unsigned slot, uint32_t seen, uint64_t started) {
  const uint32_t spinUs = *static_cast<volatile uint32_t *>(&gSpinUs);
  if (spinUs != gSpinTicksUs) {
    nanoseconds_to_absolutetime(uint64_t(spinUs) * 1000, &gSpinTicks);
    gSpinTicksUs = spinUs;
  }
  const uint64_t now = mach_absolute_time();
  const bool canBlock = preemption_enabled();
  const bool preemptPending = canBlock && (*ast_pending() & AST_PREEMPTION) != 0;
  const uint64_t effSpin = ufsAdaptiveSpinTicks(gSpinTicks, __atomic_load_n(&gSlotsBusy, __ATOMIC_RELAXED));
  const UfsWaitStep step = ufsWaitStep(gWaitMode, hostInterruptMode(), canBlock, preemptPending, now - started, effSpin);
  if (step == UfsWaitStep::Spin) {
    __builtin_arm_wfe();
    UfsSlotSpin &spin = gSlotSpin[slot];
    spin.pauses = spin.pauses + 1;
    spin.ticks = spin.ticks + (mach_absolute_time() - now);
    return;
  }
  if (step == UfsWaitStep::Pause) {
    IODelay(2);
    __atomic_fetch_add(&gWaitPauses, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&gWaitPauseTicks, mach_absolute_time() - now, __ATOMIC_RELAXED);
    return;
  }
  if (preemptPending && gWaitMode == kUfsWaitSpin && now - started < effSpin) {
    __atomic_fetch_add(&gWaitYields, 1, __ATOMIC_RELAXED);
  }
  __atomic_store_n(&gSlotDoneAt[slot], 0, __ATOMIC_RELAXED);
  // 5 ms safety timeout avoids spurious wakeups on 1-4 ms sync/GC commands while preserving fallback.
  assert_wait_timeout(reinterpret_cast<event_t>(uintptr_t(&gSlotGen[slot])), THREAD_UNINT, 5000, NSEC_PER_USEC);
  if (hostCompletionCount(slot) != seen) {
    clear_wait(current_thread(), THREAD_AWAKENED);
    return;
  }
  __atomic_fetch_add(&gIrqSleeps, 1, __ATOMIC_RELAXED);
  thread_block(THREAD_CONTINUE_NULL);
  if (hostCompletionCount(slot) == seen) {
    __atomic_fetch_add(&gIrqTimeouts, 1, __ATOMIC_RELAXED);
    return;
  }
  const uint64_t done = __atomic_load_n(&gSlotDoneAt[slot], __ATOMIC_RELAXED);
  const uint64_t woke = mach_absolute_time();
  if (!done) return;
  const uint64_t late = woke > done ? woke - done : 0;
  __atomic_fetch_add(&gIrqWakes, 1, __ATOMIC_RELAXED);
  __atomic_fetch_add(&gIrqWakeTicks, late, __ATOMIC_RELAXED);
  uint64_t longest = __atomic_load_n(&gIrqWakeMaxTicks, __ATOMIC_RELAXED);
  while (late > longest &&
         !__atomic_compare_exchange_n(&gIrqWakeMaxTicks, &longest, late, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static void hostWaitDone(uint64_t started) {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time() - started, &ns);
  __atomic_fetch_add(&gWaitRange[ufsWaitRange(ns / 1000)], 1, __ATOMIC_RELAXED);
}

static void hostInterrupt(void *) {
  if (read32(gHost.hc, 0x20) & 1U) {
    write32(gHost.hc, 0x20, 1U);
    __asm__ volatile("dsb sy" ::: "memory");
  }
  __atomic_fetch_add(&gIrqs, 1, __ATOMIC_RELAXED);
  uint32_t done = __atomic_load_n(&gOutstanding, __ATOMIC_ACQUIRE) & ~read32(gHost.hc, 0x58);
  const uint64_t now = done ? mach_absolute_time() : 0;
  while (done) {
    const unsigned entry = static_cast<unsigned>(__builtin_ctz(done));
    done &= done - 1;
    const int slot = gEntrySlot[entry];
    if (slot < 0) continue;
    uint64_t clear = 0;
    __atomic_compare_exchange_n(&gSlotDoneAt[slot], &clear, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    __atomic_add_fetch(&gSlotGen[slot], 1, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(uintptr_t(&gSlotGen[slot])));
  }
}

static void hostEnableInterrupt(void) {
  uint32_t irqOn = 1;
  if (PE_parse_boot_argn("marble-ufs-irq", &irqOn, sizeof(irqOn)) && irqOn == 0) return;
  if (gIrqMode || !&armcpu_spi_attach || !&armcpu_spi_mask) return;
  uint32_t mode = kUfsWaitSpin, spinUs = 0;
  if (PE_parse_boot_argn("native-ufs-wait", &mode, sizeof(mode)) && mode <= kUfsWaitSleep) gWaitMode = mode;
  if (PE_parse_boot_argn("native-ufs-spin-us", &spinUs, sizeof(spinUs))) gSpinUs = spinUs;
  if (armcpu_spi_attach(kMarbleUfsIrq, false, hostInterrupt, nullptr, nullptr, nullptr) != kIOReturnSuccess) return;
  hostWrite(0x24, 1U);  // UTRCE only
  if (armcpu_spi_mask(kMarbleUfsIrq, false) != kIOReturnSuccess) {
    hostWrite(0x24, 0U);
    return;
  }
  gIrqMode = true;
}

// ---- UFSHCI Auto-Hibernate 8 (AHIT, offset 0x18) ------------------------------------------
static volatile uint32_t gAhitConfigured = 0;

static void hostConfigureAutoHibern8(void) {
  if (!gHost.hc || !(read32(gHost.hc, 0x00) & (1U << 23))) {
    gAhitConfigured = 0;
    return;
  }
  uint32_t idleMs = 10;
  PE_parse_boot_argn("marble-ufs-ahit-ms", &idleMs, sizeof(idleMs));
  const uint32_t encoded = marbleEncodeAhitMs(idleMs);
  hostWrite(0x18, encoded);
  gAhitConfigured = read32(gHost.hc, 0x18);
}

// ---- Zero-copy DMA reachability -----------------------------------------------------------
static uint64_t gDmaMin = 0;
static uint64_t gDmaLimit = 0;

static uint64_t hostDmaAddress(const void *va) {
  const uint64_t address = static_cast<uint64_t>(ml_vtophys(reinterpret_cast<vm_offset_t>(va)));
  return address && address >= gDmaMin && address < gDmaLimit && gDmaLimit - address >= 4096 ? address : 0;
}

// ---- Multi-slot upgrade (write-combined UTRL page + Region B up to 32 slots) --------------
static OSSharedPtr<IOMemoryMap> gListMap;
static IOBufferMemoryDescriptor *gListDma = nullptr, *gRegionB = nullptr;
static uint64_t gRegionBPhys = 0;

static bool hostReachable(uint64_t phys, uint64_t bytes, bool wide) {
  if (!wide && phys + bytes > 0x100000000ULL) return false;
  if (!gHost.smmu) return false;
  const uint32_t idr2 = read32(gHost.smmu, 0x28);
  for (unsigned shift = 0; shift <= 8; shift += 4) {
    const unsigned bits = ufsSmmuAddressBits((idr2 >> shift) & 15);
    if (!bits || phys >= (1ULL << bits) || bytes > (1ULL << bits) - phys) return false;
  }
  return true;
}

static IOBufferMemoryDescriptor *hostContiguous(uint32_t bytes, IOOptionBits cache, bool wide,
                                                uint8_t **virt, uint64_t *phys) {
  IOBufferMemoryDescriptor *dma = IOBufferMemoryDescriptor::inTaskWithOptions(
    kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
    static_cast<IOOptionBits>(kIOMemoryMapperNone) | cache, bytes, 4096);
  if (!dma) return nullptr;
  IOByteCount contiguous = 0;
  *virt = static_cast<uint8_t *>(dma->getBytesNoCopy());
  *phys = dma->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
  if (!*virt || !*phys || (*phys & 4095) || contiguous < bytes || !hostReachable(*phys, bytes, wide)) {
    dma->release();
    return nullptr;
  }
  bzero(*virt, bytes);
  cacheCivac(*virt, bytes);
  return dma;
}

static void hostSlotsUpgrade(unsigned regionSlots, unsigned entries, bool wide, unsigned maxWanted) {
  if (gListDma || regionSlots < 2 || entries < regionSlots) return;
  uint8_t *cached = nullptr;
  uint64_t listPhys = 0;
  IOBufferMemoryDescriptor *list = hostContiguous(4096, kIOMapWriteCombineCache, wide, &cached, &listPhys);
  if (!list) return;
  OSSharedPtr<IOMemoryMap> map(list->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache), OSNoRetain);
  uint8_t *listVirt = map ? reinterpret_cast<uint8_t *>(map->getVirtualAddress()) : nullptr;
  if (!listVirt) {
    list->release();
    return;
  }
  for (unsigned i = 0; i < 4096; ++i) listVirt[i] = 0;
  __asm__ volatile("dsb sy" ::: "memory");
  gListDma = list;
  gListMap = map;
  gUtrlPhys = listPhys;
  for (unsigned e = 0; e < 32; ++e) gEntrySlot[e] = -1;
  for (unsigned s = 0; s < regionSlots; ++s) {
    hostSlotGeometry(s, listVirt + 32 * s, s, gHost.virt + ufsSlotUcdOffset(s), gHost.phys + ufsSlotUcdOffset(s),
                     gHost.virt + ufsSlotDataOffset(s), gHost.phys + ufsSlotDataOffset(s));
  }
  gListUncached = true;
  unsigned total = regionSlots;
  gListMode = 1;
  uint8_t *b = nullptr;
  uint64_t bPhys = 0;
  if (maxWanted > kRegionSlots && regionSlots == kRegionSlots && entries >= kSlots &&
      (gRegionB = hostContiguous(kRegionBBytes, 0, wide, &b, &bPhys))) {
    gRegionBPhys = bPhys;
    const unsigned extra = MIN(maxWanted - kRegionSlots, kRegionSlots);
    for (unsigned k = 0; k < extra; ++k) {
      hostSlotGeometry(kRegionSlots + k, listVirt + 32 * (kRegionSlots + k), kRegionSlots + k,
                       b + k * kUcdStride, bPhys + k * kUcdStride,
                       b + kRegionBDataOffset + k * kDataMax, bPhys + kRegionBDataOffset + k * kDataMax);
    }
    total = kRegionSlots + extra;
    gListMode = 2;
  }
  hostSlotsInit(total, gHost.lock);
  gActiveSlotsConfig = gSlotCount;
}

// ---- Stage-1 36-bit 1 GiB WB-IS identity map + 3-round LBA 1 silicon coherence probe ------
// gUfsCoherentProbed: 0=not run, 1=proven coherent, -1=ref/alloc fail, -2=disabled,
//                     -3=stage1/ATOS fail, -4=snoop mismatch.
static volatile int32_t gUfsCoherentProbed = 0;
static uint32_t gUfsSmmuBank = 0xffffffffU;
static IOBufferMemoryDescriptor *gUfsSmmuTable = nullptr;

static bool ufsAtosCheck(uintptr_t cb, uint64_t pa) {
  const uint64_t page = pa & ~0xfffULL;
  *reinterpret_cast<volatile uint64_t *>(cb + 0x800) = page;
  __asm__ volatile("dsb sy" ::: "memory");
  uint32_t spin = 0;
  while ((read32(cb, 0x8f0) & 1U) && ++spin < 100000U) {}
  if (spin >= 100000U) return false;
  const uint64_t par = *reinterpret_cast<volatile uint64_t *>(cb + 0x50);
  if (par & 1ULL) return false;
  const uint64_t out = par & 0x0000fffffffff000ULL;
  return out == page;
}

static void ufsSmmuRollbackBypass(uintptr_t smmu, uintptr_t cb, uint32_t bank) {
  write32(cb, 0x0, 0);
  __asm__ volatile("dsb sy; isb" ::: "memory");
  if (smmu && bank != 0xffffffffU) {
    write32(smmu, 0x1000 + 4 * bank, 0x10000U);
    __asm__ volatile("dsb sy" ::: "memory");
  }
  const uint32_t fsr = read32(cb, 0x58);
  if (fsr & (1U << 30)) write32(cb, 0x8, 1U);
  if (fsr & kUfsSmmuFaults) write32(cb, 0x58, fsr);
  write32(cb, 0x618, 0);
  write32(cb, 0x7f0, 0);
  __asm__ volatile("dsb sy; isb" ::: "memory");
  for (unsigned spin = 0; spin < 100000U && (read32(cb, 0x7f4) & 1U); ++spin) {}
}

static bool enableUfsStage1Coherent(uint64_t probePhys) {
  if (!gHost.smmu || !gHost.cb || gUfsSmmuBank == 0xffffffffU) return false;
  if (gHost.phys < 0x80000000ULL || gHost.phys + gHost.dmaBytes > (1ULL << 36)) return false;
  if (gUtrlPhys && (gUtrlPhys < 0x80000000ULL || gUtrlPhys + 4096 > (1ULL << 36))) return false;
  if (gRegionBPhys && (gRegionBPhys < 0x80000000ULL || gRegionBPhys + kRegionBBytes > (1ULL << 36))) return false;
  if (probePhys < 0x80000000ULL || probePhys + 4096 > (1ULL << 36)) return false;

  const uintptr_t smmu = gHost.smmu, cb = gHost.cb;
  const uint32_t idr0 = read32(smmu, 0x20), idr2 = read32(smmu, 0x28);
  uint32_t tcr2Base = 0;
  if (!ufsSmmuSupports36BitStage1(idr0, idr2, &tcr2Base)) return false;

  IOBufferMemoryDescriptor *tbl = IOBufferMemoryDescriptor::inTaskWithOptions(
    kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
    static_cast<IOOptionBits>(kIOMemoryMapperNone), 4096, 4096);
  if (!tbl) return false;
  uint64_t *l1 = static_cast<uint64_t *>(tbl->getBytesNoCopy());
  IOByteCount segLen = 0;
  const uint64_t tblPa = tbl->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
  if (!l1 || !tblPa || (tblPa & 4095) || segLen < 4096 || tblPa < 0x80000000ULL || tblPa >= (1ULL << 36)) {
    tbl->release();
    return false;
  }
  ufsSmmuFillIdentityL1(l1, tblPa);
  cacheCivac(l1, 4096);

  // Follow QSMMU-v500 programming order (ArmSmmu4KProgram/MarbleWifiDma/MarbleAudio):
  // disable SCTLR, set CBAR=0x1f300, program TCR2/TCR before TTBR0/TTBR1, flush TLB, enable SCTLR=0x1067.
  const uint32_t tcr2 = tcr2Base | (1U << 4);
  const uint32_t tcr = (2U << 30) | (2U << 12) | kUfsSmmuTcr36;
  write32(cb, 0x0, 0);
  __asm__ volatile("dsb sy; isb" ::: "memory");
  write32(smmu, 0x1000 + 4 * gUfsSmmuBank, 0x1f300U);
  write32(cb, 0x10, tcr2);
  write32(cb, 0x30, tcr);
  *reinterpret_cast<volatile uint64_t *>(cb + 0x20) = tblPa;
  *reinterpret_cast<volatile uint64_t *>(cb + 0x28) = 0;
  write32(cb, 0x38, kUfsSmmuMairWb);
  write32(cb, 0x3c, 0);
  write32(cb, 0x58, 0xffffffffU);
  write32(cb, 0x618, 0);
  write32(cb, 0x7f0, 0);
  __asm__ volatile("dsb sy; isb" ::: "memory");
  bool tlbOk = false;
  for (unsigned spin = 0; spin < 100000U; ++spin) {
    if (!(read32(cb, 0x7f4) & 1U)) { tlbOk = true; break; }
  }
  if (!tlbOk || read32(cb, 0x20) != static_cast<uint32_t>(tblPa) || read32(cb, 0x30) != tcr) {
    ufsSmmuRollbackBypass(smmu, cb, gUfsSmmuBank);
    tbl->release();
    return false;
  }
  write32(cb, 0x0, 0x1067U);
  __asm__ volatile("dsb sy; isb" ::: "memory");

  bool ok = (read32(cb, 0x58) & kUfsSmmuFaults) == 0;
  if (ok && !(idr0 & (1U << 26))) {
    ok = ufsAtosCheck(cb, 0xd0000000ULL) &&
         ufsAtosCheck(cb, gHost.phys) &&
         ufsAtosCheck(cb, probePhys) &&
         (!gUtrlPhys || ufsAtosCheck(cb, gUtrlPhys)) &&
         (!gRegionBPhys || ufsAtosCheck(cb, gRegionBPhys)) &&
         ((read32(cb, 0x58) & kUfsSmmuFaults) == 0);
  }
  if (!ok) {
    ufsSmmuRollbackBypass(smmu, cb, gUfsSmmuBank);
    tbl->release();
    return false;
  }
  gUfsSmmuTable = tbl;
  return true;
}

static void probeUfsCoherence(void) {
  uint32_t forced = 0;
  const bool hasMarbleArg = PE_parse_boot_argn("marble-ufs-coherent", &forced, sizeof(forced));
  if (hasMarbleArg && forced == 0) {
    gUfsCoherent = false;
    gUfsCoherentProbed = -2;
    return;
  }
  uint32_t nativeWanted = 1;
  if (PE_parse_boot_argn("native-ufs-coherent", &nativeWanted, sizeof(nativeWanted)) && nativeWanted == 0) {
    gUfsCoherent = false;
    gUfsCoherentProbed = -2;
    return;
  }
  if (!gHost.ready || !gZeroCopy || !gHost.smmu) return;
  // Without hardware ATOS (IDR0.ATOSNS == 1, as on SM7475 apps_smmu), Stage-1 cannot be
  // pre-verified before UFS DMA; require explicit opt-in (marble-ufs-coherent=1) so a
  // Stage-1 fault never drives the live controller into SBFES during normal boot.
  const bool hardwareAtos = (read32(gHost.smmu, 0x20) & (1U << 26)) == 0;
  if (!hardwareAtos && !(hasMarbleArg && forced == 1)) {
    gUfsCoherent = false;
    gUfsCoherentProbed = -5;
    return;
  }
  uint8_t *ref = static_cast<uint8_t *>(IOMalloc(4096));
  if (!ref) return;
  if (hostRead4k(0, 1, 1, ref) != kIOReturnSuccess || memcmp(ref, "EFI PART", 8) != 0) {
    IOFree(ref, 4096);
    gUfsCoherentProbed = -1;
    return;
  }
  IOBufferMemoryDescriptor *dma = IOBufferMemoryDescriptor::inTaskWithOptions(
    kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
    static_cast<IOOptionBits>(kIOMemoryMapperNone), 4096, 4096);
  if (!dma) {
    IOFree(ref, 4096);
    gUfsCoherentProbed = -1;
    return;
  }
  uint8_t *probe = static_cast<uint8_t *>(dma->getBytesNoCopy());
  IOByteCount segLen = 0;
  const uint64_t phys = dma->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
  bool ok = (probe && phys && !(phys & 4095) && segLen >= 4096 && phys < gDmaLimit);
  bool stage1Enabled = false;
  if (ok) {
    stage1Enabled = enableUfsStage1Coherent(phys);
    if (!stage1Enabled) {
      gUfsCoherent = false;
      gUfsCoherentProbed = -3;
      dma->release();
      IOFree(ref, 4096);
      return;
    }
  }
  const uint8_t fills[3] = { 0x5A, 0xA5, 0x3C };
  gUfsCoherent = true;
  for (unsigned r = 0; ok && r < 3; ++r) {
    memset(probe, fills[r], 4096);
    ufsCoherentRelease();
    const UfsPrd prd = { phys, 4096U };
    bool pooled = false;
    const UfsSlot slot = hostSlotTake(&pooled);
    const uint8_t cdb[10] = { 0x28, 0, 0, 0, 0, 1, 0, 0, 1, 0 };
    uint32_t scsi = 0;
    const IOReturn st = hostScsiDir(slot, 0, cdb, 10, 2U, 4096U, 1000000U, &scsi, &prd, 1U, probe);
    hostSlotGive(slot, pooled);
    const bool fsrClean = (read32(gHost.cb, 0x58) & kUfsSmmuFaults) == 0;
    if (st != kIOReturnSuccess || scsi != 0 || !fsrClean || memcmp(probe, ref, 4096) != 0) ok = false;
  }
  if (!ok && probe) cacheCivac(probe, 4096);
  gUfsCoherent = ok && !gHost.poisoned;
  if (gUfsCoherent) {
    gDmaMin = 0x80000000ULL;
    if (gDmaLimit > (1ULL << 36)) gDmaLimit = (1ULL << 36);
  } else if (stage1Enabled) {
    ufsSmmuRollbackBypass(gHost.smmu, gHost.cb, gUfsSmmuBank);
    if (gUfsSmmuTable) {
      gUfsSmmuTable->release();
      gUfsSmmuTable = nullptr;
    }
  }
  gUfsCoherentProbed = gUfsCoherent ? 1 : -4;
  dma->release();
  IOFree(ref, 4096);
}

// ---- Controller bring-up ------------------------------------------------------------------
static bool hostBringUp(const char **why) {
  if (gHost.poisoned) {
    *why = "transport quarantined";
    return false;
  }
  if (gHost.ready) return true;

  uint32_t zeroCopyArg = 1;
  if (PE_parse_boot_argn("marble-ufs-zerocopy", &zeroCopyArg, sizeof(zeroCopyArg)) && zeroCopyArg == 0) {
    gZeroCopy = false;
  }

  gRootDiagnostic.stage = "controller map";
  gHost.hc = mapPhys(0x01d84000ULL, 0x3000ULL, gHost.hcMap);
  if (!gHost.hc) {
    *why = "controller map";
    return false;
  }
  if (gRootDiagnosticEnabled) {
    gRootDiagnostic.cap = read32(gHost.hc, 0x00);
    gRootDiagnostic.version = read32(gHost.hc, 0x08);
    gRootDiagnostic.hcs = read32(gHost.hc, 0x30);
    gRootDiagnostic.hce = read32(gHost.hc, 0x34);
  }

  gRootDiagnostic.stage = "DMA allocation";
  const bool wide = (read32(gHost.hc, 0x00) & 0x01000000U) != 0;
  const unsigned entries = (read32(gHost.hc, 0x00) & 0x1fU) + 1U;
  uint32_t maxWanted = kSlots;
  if (PE_parse_boot_argn("marble-ufs-slots", &maxWanted, sizeof(maxWanted))) {
    if (maxWanted < 1) maxWanted = 1;
    if (maxWanted > kSlots) maxWanted = kSlots;
  }
  unsigned slots = (entries + 1U) / 2U < kRegionSlots ? (entries + 1U) / 2U : kRegionSlots;
  if (slots > maxWanted) slots = maxWanted;
  gHost.lock = IOLockAlloc();

  const uint32_t sizes[3] = { uint32_t(kDmaBytes), uint32_t(kDmaBytesEightSlots), uint32_t(kDmaBytesOneSlot) };
  const unsigned counts[3] = { kRegionSlots, 8, 1 };
  for (unsigned attempt = 0; attempt < 3 && !gHost.virt; ++attempt) {
    const uint32_t bytes = sizes[attempt];
    if (counts[attempt] > slots && counts[attempt] > 1) continue;
    IOBufferMemoryDescriptor *dma = IOBufferMemoryDescriptor::inTaskWithOptions(
      kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
      static_cast<IOOptionBits>(kIOMemoryMapperNone), bytes, 4096);
    if (!dma) continue;
    uint8_t *virt = static_cast<uint8_t *>(dma->getBytesNoCopy());
    IOByteCount contiguous = 0;
    uint64_t phys = dma->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
    gRootDiagnostic.dma = phys;
    gRootDiagnostic.contiguous = contiguous;
    if (!virt || !phys || (phys & 4095) || contiguous < bytes || (!wide && phys + bytes > 0x100000000ULL)) {
      dma->release();
      continue;
    }
    gHost.dma = dma;
    gHost.virt = virt;
    gHost.phys = phys;
    gHost.dmaBytes = bytes;
  }
  if (!gHost.virt || !gHost.lock) {
    *why = !gHost.lock ? "dma buffer" : "DMA address/contiguity";
    return false;
  }

  const unsigned regionSlots = gHost.dmaBytes == kDmaBytes ? slots :
                               gHost.dmaBytes == kDmaBytesEightSlots ? (slots < 8 ? slots : 8) : 1;
  bzero(gHost.virt, gHost.dmaBytes);
  cacheCivac(gHost.virt, gHost.dmaBytes);
  hostSlotGeometryRegionA(regionSlots);
  hostSlotsInit(regionSlots, gHost.lock);
  gActiveSlotsConfig = gSlotCount;

  uint32_t report[3] = { 0, 0, 0 };
  gRootDiagnostic.stage = "SMMU and request list";
  if (!hostStopQueue(why)) return false;
  smmuBypassStream(0xe0, gHost.smmuMap, report, gHost.phys, gHost.dmaBytes);
  gHost.smmu = gHost.smmuMap->getVirtualAddress();
  gUfsSmmuBank = report[0] >> 16;
  const unsigned ufsSmmuSlot = report[0] & 0xffffU;
  marbleWifiDma(report);
  uint32_t idr1 = read32(gHost.smmu, 0x24);
  gHost.cb = gHost.smmu + ((1U << (((idr1 >> 28) & 7) + 1)) + gUfsSmmuBank) * 4096;
  if (gRootDiagnosticEnabled) {
    gRootDiagnostic.smmuSlot = ufsSmmuSlot;
    gRootDiagnostic.smr = read32(gHost.smmu, 0x800 + 4 * ufsSmmuSlot);
    gRootDiagnostic.s2cr = read32(gHost.smmu, 0xc00 + 4 * ufsSmmuSlot);
    gRootDiagnostic.cbar = read32(gHost.smmu, 0x1000 + 4 * gUfsSmmuBank);
    gRootDiagnostic.sctlr = read32(gHost.cb, 0x0);
    gRootDiagnostic.gfsrBefore = read32(gHost.smmu, 0x48);
    gRootDiagnostic.fsrBefore = read32(gHost.cb, 0x58);
    gRootDiagnostic.smmuId2 = read32(gHost.smmu, 0x28);
    gRootDiagnostic.cba2r = read32(gHost.smmu, 0x1800 + 4 * gUfsSmmuBank);
  }
  {
    uint64_t limit = wide ? ~0ULL : 0x100000000ULL;
    const uint32_t idr2 = gHost.smmu ? read32(gHost.smmu, 0x28) : 0;
    for (unsigned shift = 0; shift <= 8; shift += 4) {
      const unsigned bits = ufsSmmuAddressBits((idr2 >> shift) & 15);
      const uint64_t width = bits ? (bits >= 64 ? ~0ULL : 1ULL << bits) : 0;
      if (width < limit) limit = width;
    }
    gDmaLimit = limit;
  }
  if (maxWanted > 1) hostSlotsUpgrade(regionSlots, entries, wide, maxWanted);
  if (!hostStartQueue(why)) return false;

  gRootDiagnostic.stage = "NOP OUT";
  if (hostNop() != kIOReturnSuccess) {
    gHost.ready = false;
    *why = "NOP OUT";
    return false;
  }
  uint32_t power = 0;
  gRootDiagnostic.stage = "power mode query";
  if (hostQueryRead(0x03, 0x02, &power) != kIOReturnSuccess) {
    gHost.ready = false;
    *why = "power mode query";
    return false;
  }
  gRootDiagnostic.power = power;
  if ((power & 0xff) != 0x11) {
    gRootDiagnostic.stage = "device wake";
    uint8_t ssu[6] = { 0x1b, 0, 0, 0, 0x10, 0 };
    uint32_t scsi = 0;
    if (hostScsi(0xd0, ssu, 6, false, 0, 500000, &scsi) != kIOReturnSuccess) {
      gHost.ready = false;
      *why = "wake (START STOP UNIT)";
      return false;
    }
    IOSleep(50);
  }
  gRootDiagnostic.stage = "LUN ready";
  for (unsigned attempt = 0; attempt < 20; attempt++) {
    uint8_t tur[6] = { 0, 0, 0, 0, 0, 0 };
    uint32_t scsi = 0;
    if (hostScsi(0, tur, 6, false, 0, 200000, &scsi) == kIOReturnSuccess) {
      gHost.ready = true;
      probeUfsCoherence();
      if (gHost.poisoned) {
        gHost.ready = false;
        *why = "coherence probe fault";
        return false;
      }
      hostEnableInterrupt();
      hostConfigureAutoHibern8();
      IOLog("MarbleUfs: ready slots=%u list=%u irq=%u zc=%u coh=%u(%d) ahit=%x\n",
            gActiveSlotsConfig, gListMode, gIrqMode ? 1U : 0U, gZeroCopy ? 1U : 0U,
            gUfsCoherent ? 1U : 0U, gUfsCoherentProbed, gAhitConfigured);
      return true;
    }
    if (gHost.poisoned) break;
    IOSleep(10);
  }
  gHost.ready = false;
  *why = "LUN 0 not ready";
  return false;
}

#define NATIVE_UFS_ROOT_PARTITION "unixnu"
#include "RootLayout.h"
RootLayout layout;
uint64_t storeFirst, storeBlocks;

// ---- Concurrent page-aligned root-window read pool ----------------------------------------
// 16 x 256 KiB (4 MiB total), wired and page-aligned so concurrent OS/SystemOS page-ins hit
// zero-copy PRDT without waiting on a small pool (ufs-v2 showed 12k waits with 8 buffers).
constexpr unsigned kRootBuffers = 16;
constexpr uint32_t kRootChunkBytes = 256 * 1024;
struct RootPoolOps {
  IOLock *mutex;
  void lock() { IOLockLock(mutex); }
  void unlock() { IOLockUnlock(mutex); }
  void sleep(void *event) { IOLockSleep(mutex, event, THREAD_UNINT); }
  void wakeupOne(void *event) { IOLockWakeup(mutex, event, true); }
  uint64_t now() { return mach_absolute_time(); }
};
static MarbleBufferPool<kRootBuffers> gRootPool;
static IOBufferMemoryDescriptor *gRootPoolDesc[kRootBuffers] = {};
static IOLock *gRootPoolLock = nullptr;
static volatile uint64_t gRootRequests = 0, gRootBytes = 0, gRootTicks = 0;

// Dedicated buffer and lock for rare RTC calibration header writes.
static IOLock *gRtcLock = nullptr;
static IOBufferMemoryDescriptor *gRtcDesc = nullptr;
static uint8_t *gRtcScratch = nullptr;

// Store operation accounting.
static volatile uint64_t gStoreRdOps = 0, gStoreRdTicks = 0, gStoreWrOps = 0, gStoreWrTicks = 0,
                         gStoreSyncOps = 0, gStoreSyncTicks = 0, gStoreMaxTicks = 0;
static volatile uint32_t gStoreMaxKind = 0, gStoreMaxBlocks = 0;

static void storeAccount(volatile uint64_t *ops, volatile uint64_t *ticks, uint64_t t0,
                         char kind, uint32_t blocks) {
  const uint64_t spent = mach_absolute_time() - t0;
  __atomic_fetch_add(ops, 1, __ATOMIC_RELAXED);
  __atomic_fetch_add(ticks, spent, __ATOMIC_RELAXED);
  uint64_t seen = __atomic_load_n(&gStoreMaxTicks, __ATOMIC_RELAXED);
  while (spent > seen) {
    if (!__atomic_compare_exchange_n(&gStoreMaxTicks, &seen, spent, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) continue;
    __atomic_store_n(&gStoreMaxKind, static_cast<uint32_t>(kind), __ATOMIC_RELAXED);
    __atomic_store_n(&gStoreMaxBlocks, blocks, __ATOMIC_RELAXED);
    break;
  }
}
}

extern "C" bool marble_ufs_start(void) {
  const char *why = "";
  if (!hostBringUp(&why) || !findRootLayout(&layout, &why) || layout.manifestStatus) {
    rootDiagnosticFailure(why);
    return false;
  }
  if (layout.windows != 3 || strcmp(layout.window[0].name, "OS") ||
      strcmp(layout.window[1].name, "SystemOS") || strcmp(layout.window[2].name, "KernelSeed")) {
    return false;
  }
  // The bounded metadata-write slot covers the manifest sector for RTC calibration.
  if (!hostLogOpen(layout.userdataFirst, 1)) return false;
  gRootPoolLock = IOLockAlloc();
  gRtcLock = IOLockAlloc();
  if (!gRootPoolLock || !gRtcLock) return false;
  for (unsigned i = 0; i < kRootBuffers; ++i) {
    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithOptions(
      kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryMapperNone),
      kRootChunkBytes, 4096);
    if (!desc) break;
    uint8_t *buf = static_cast<uint8_t *>(desc->getBytesNoCopy());
    if (!buf || (reinterpret_cast<uintptr_t>(buf) & 4095U)) {
      desc->release();
      break;
    }
    gRootPoolDesc[gRootPool.count] = desc;
    gRootPool.add(buf);
  }
  if (!gRootPool.count) return false;
  gRtcDesc = IOBufferMemoryDescriptor::inTaskWithOptions(
    kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryMapperNone),
    4096, 4096);
  if (!gRtcDesc) return false;
  gRtcScratch = static_cast<uint8_t *>(gRtcDesc->getBytesNoCopy());
  return gRtcScratch != nullptr;
}

extern "C" uint64_t marble_ufs_root_bytes(unsigned index) {
  return index < 2 ? layout.window[index].size : 0;
}

extern "C" uint64_t marble_ufs_root_read(unsigned index, IOMemoryDescriptor *buffer,
                                         uint64_t offset, uint64_t bytes) {
  if (index >= 2 || !buffer || offset > layout.window[index].size || bytes > layout.window[index].size - offset) return 0;
  const uint64_t t0 = mach_absolute_time();
  const uint64_t base = layout.userdataFirst * 4096ULL + layout.window[index].offset;
  RootPoolOps poolOps = { gRootPoolLock };
  uint8_t *scratch = gRootPool.take(poolOps);
  uint64_t done = 0;
  while (done < bytes) {
    const uint64_t at = base + offset + done;
    const uint32_t within = static_cast<uint32_t>(at & 4095U);
    const uint32_t size = static_cast<uint32_t>(MIN(bytes - done, uint64_t(kRootChunkBytes - within)));
    const uint32_t blocks = (within + size + 4095U) / 4096U;
    if (hostRead4k(0, at / 4096ULL, blocks, scratch) != kIOReturnSuccess) break;
    const auto copied = buffer->writeBytes(done, scratch + within, size);
    done += copied;
    if (copied != size) break;
  }
  gRootPool.give(poolOps, scratch);
  __atomic_fetch_add(&gRootRequests, 1, __ATOMIC_RELAXED);
  __atomic_fetch_add(&gRootBytes, done, __ATOMIC_RELAXED);
  __atomic_fetch_add(&gRootTicks, mach_absolute_time() - t0, __ATOMIC_RELAXED);
  return done;
}

extern "C" bool marble_ufs_store_open(uint64_t blocks) {
  uint64_t partition = layout.userdataLast - layout.userdataFirst + 1;
  uint64_t image = (layout.imageBytes + 4095) / 4096;
  uint64_t reserve = 256; // Last MiB stays clear of the end of the partition.
  if (!gHost.ready || !blocks || blocks > partition || reserve > partition - blocks ||
      image + 1024 > partition - blocks - reserve) return false;
  storeFirst = layout.userdataLast + 1 - reserve - blocks;
  storeBlocks = blocks;
  return hostStoreOpen(storeFirst, blocks);
}

extern "C" bool marble_ufs_store_read(uint64_t block, uint32_t count, void *data) {
  if (!data || !count || block > storeBlocks || count > storeBlocks - block) return false;
  const uint64_t t0 = mach_absolute_time();
  const uint32_t asked = count;
  bool ok = true;
  uint8_t *dst = static_cast<uint8_t *>(data);
  while (count) {
    const uint32_t chunk = count > kXferMax / 4096 ? static_cast<uint32_t>(kXferMax / 4096) : count;
    if (hostRead4k(0, storeFirst + block, chunk, dst) != kIOReturnSuccess) { ok = false; break; }
    dst += static_cast<uint64_t>(chunk) * 4096ULL;
    block += chunk;
    count -= chunk;
  }
  storeAccount(&gStoreRdOps, &gStoreRdTicks, t0, 'r', asked);
  return ok;
}

extern "C" bool marble_ufs_store_write_opts(uint64_t block, uint32_t count, const void *data, bool fua) {
  if (!data || !count || block > storeBlocks || count > storeBlocks - block) return false;
  const uint64_t t0 = mach_absolute_time();
  const uint32_t asked = count;
  bool ok = true;
  const uint8_t *src = static_cast<const uint8_t *>(data);
  while (count) {
    const uint32_t chunk = count > kXferMax / 4096 ? static_cast<uint32_t>(kXferMax / 4096) : count;
    if (hostWrite4k(0, storeFirst + block, chunk, src, fua) != kIOReturnSuccess) { ok = false; break; }
    src += static_cast<uint64_t>(chunk) * 4096ULL;
    block += chunk;
    count -= chunk;
  }
  storeAccount(&gStoreWrOps, &gStoreWrTicks, t0, 'w', asked);
  return ok;
}

extern "C" bool marble_ufs_store_write(uint64_t block, uint32_t count, const void *data) {
  return marble_ufs_store_write_opts(block, count, data, true);
}

extern "C" bool marble_ufs_store_sync(void) {
  const uint64_t t0 = mach_absolute_time();
  const bool ok = hostSyncCache() == kIOReturnSuccess;
  storeAccount(&gStoreSyncOps, &gStoreSyncTicks, t0, 's', 0);
  return ok;
}

extern "C" bool marble_ufs_rtc_store(int64_t offset) {
  if (!gHost.ready || !gRtcLock || !gRtcScratch || layout.manifestStatus) return false;
  IOLockLock(gRtcLock);
  bool result = false;
  if (hostRead4k(0, layout.userdataFirst, 1, gRtcScratch) == kIOReturnSuccess &&
      !memcmp(gRtcScratch, "SHNGROOT", 8) && le32(gRtcScratch + 8) == 1 && le32(gRtcScratch + 12) == 3) {
    SHA256_CTX context;
    uint8_t digest[32];
    SHA256_Init(&context);
    SHA256_Update(&context, gRtcScratch, 4064);
    SHA256_Final(digest, &context);
    if (!memcmp(digest, gRtcScratch + 4064, 32)) {
      uint64_t calibration[3] = { MARBLE_RTC_CAL_MAGIC, uint64_t(offset), ~uint64_t(offset) };
      if (!memcmp(gRtcScratch + MARBLE_RTC_CAL_OFFSET, calibration, sizeof(calibration))) result = true;
      else {
        memcpy(marble_rtc_header_before, gRtcScratch, 4096);
        memcpy(gRtcScratch + MARBLE_RTC_CAL_OFFSET, calibration, sizeof(calibration));
        SHA256_Init(&context);
        SHA256_Update(&context, gRtcScratch, 4064);
        SHA256_Final(gRtcScratch + 4064, &context);
        result = hostWrite4k(0, layout.userdataFirst, 1, gRtcScratch, true) == kIOReturnSuccess &&
                 hostSyncCache() == kIOReturnSuccess;
      }
    }
  }
  IOLockUnlock(gRtcLock);
  return result;
}

extern "C" void marble_ufs_stats_text(char *out, size_t size) {
  if (!out || !size) return;
  const auto us = [](uint64_t ticks) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(ticks, &ns);
    return static_cast<unsigned long long>(ns / 1000);
  };
  const auto load = [](const volatile uint64_t &v) {
    return static_cast<unsigned long long>(__atomic_load_n(&v, __ATOMIC_RELAXED));
  };
  uint64_t spins = 0, spinTicks = 0, oldest = 0;
  unsigned oldSlot = 0;
  for (unsigned s = 0; s < kSlots; ++s) {
    spins += gSlotSpin[s].pauses;
    spinTicks += gSlotSpin[s].ticks;
  }
  const uint64_t now = mach_absolute_time();
  for (unsigned s = 0; s < kSlots; ++s) {
    const uint64_t at = __atomic_load_n(&gSlotIssuedAt[s], __ATOMIC_RELAXED);
    if (at && at < now && now - at > oldest) {
      oldest = now - at;
      oldSlot = s;
    }
  }
  const uint32_t kind = __atomic_load_n(&gStoreMaxKind, __ATOMIC_RELAXED);
  snprintf(out, size,
           "UFS slots=%u list=%u irq=%u ahit=%x coh=%u/%d direct=%llu staged=%llu busy=%llu peak=%u slotw=%llu "
           "pauses=%llu/%lluus spins=%llu/%lluus yields=%llu done=%llu/%llu/%llu/%llu/%llu "
           "irqs=%llu sleeps=%llu wakes=%llu/%lluus max=%lluus timeouts=%llu "
           "store=r%llu/%llums,w%llu/%llums,s%llu/%llums long=%c/%u/%lluus "
           "win=%llu/%lluM/%llums winw=%llu/%llums old=%llu/%x/%u poison=%u/%x/%x",
           gActiveSlotsConfig, gListMode, gIrqMode ? 1U : 0U, gAhitConfigured,
           gUfsCoherent ? 1U : 0U, gUfsCoherentProbed,
           load(gDirectCommands), load(gStagedCommands), load(gBusyRetries), gSlotsPeak,
           static_cast<unsigned long long>(gSlotWaits),
           load(gWaitPauses), us(load(gWaitPauseTicks)),
           static_cast<unsigned long long>(spins), us(spinTicks), load(gWaitYields),
           load(gWaitRange[0]), load(gWaitRange[1]), load(gWaitRange[2]), load(gWaitRange[3]), load(gWaitRange[4]),
           load(gIrqs), load(gIrqSleeps), load(gIrqWakes), us(load(gIrqWakeTicks)),
           us(load(gIrqWakeMaxTicks)), load(gIrqTimeouts),
           load(gStoreRdOps), us(load(gStoreRdTicks)) / 1000,
           load(gStoreWrOps), us(load(gStoreWrTicks)) / 1000,
           load(gStoreSyncOps), us(load(gStoreSyncTicks)) / 1000,
           kind ? static_cast<char>(kind) : '-', __atomic_load_n(&gStoreMaxBlocks, __ATOMIC_RELAXED),
           us(load(gStoreMaxTicks)),
           load(gRootRequests), load(gRootBytes) >> 20, us(load(gRootTicks)) / 1000,
           load(gRootPool.waits), us(load(gRootPool.waitTicks)) / 1000,
           us(oldest) / 1000, oldest ? gSlotOpcode[oldSlot] : 0U, oldest ? oldSlot : 0U,
           gHost.poisoned ? 1U : 0U, gHost.poisoned ? gRootDiagnostic.result : 0U,
           gHost.poisoned ? gRootDiagnostic.opcode : 0U);
}
