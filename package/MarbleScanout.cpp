// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "MarbleDisplaySlots.h"
// XNU submits scanout addresses through its display MMIO mapping. Panel power
// and brightness use the retained firmware mailbox.
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/task.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSData.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <Protocol/RootStage.h>
#include "MarbleScanout.h"
#include "MarbleScanoutWire.h"
#include "MarbleUbwc.h"
extern "C" void native_adreno_scanout_released(void);

extern "C" {
vm_offset_t phystokv(uint64_t pa);
extern uint64_t gPhysBase, gPhysSize;
IOReturn native_marble_kernel_panel_control(uint32_t,uint32_t,volatile MARBLE_SCANOUT *);
volatile uint64_t marble_scanout_state[17];
volatile uint64_t marble_scanout_idle_stats[4];
volatile uint64_t marble_panel_dcs_state[8];
volatile uint32_t marble_panel_mode_state[12];
volatile uint64_t marble_scanout_latch_ticks[2048];
volatile uint32_t marble_scanout_latch_count;
uint32_t marble_scanout_registers[8][8];
volatile uint32_t native_ufs_dpu_smmu[24];
volatile uint32_t native_ufs_dpu_state;
volatile uint32_t native_ufs_dpu_check[8];
volatile uint32_t marble_scanout_scaler[5];
volatile uint32_t marble_ubwc_diag[8];
}
namespace {
// Sheng display translation, with marble stream IDs from marble_live.dts.
IOMemoryMap *dpuSmmuMap;
static uint32_t read32(uintptr_t base,unsigned offset) {return *reinterpret_cast<volatile uint32_t *>(base+offset);}
static void write32(uintptr_t base,unsigned offset,uint32_t value) {*reinterpret_cast<volatile uint32_t *>(base+offset)=value;}
// The display bank's stage 1 table: L1, then L2 for the first GiB, then kDpuSlots * kDpuSlotTables L3 tables (one per 2 MiB of a slot).
constexpr uint32_t kDpuWindow = 0x10000000U, kDpuSlots = MarbleDisplay::slots, kDpuSlotBytes = 32U << 20, kDpuSlotTables = kDpuSlotBytes >> 21;
static uint64_t *gDpuTables;
static uintptr_t gDpuCb;
static IOLock *gDpuLock;
static uintptr_t gDpuLiveCb;
// FSR fault bits (TF .. UUT, SS, MULTI); 0x600 is the format field.
constexpr uint32_t kDpuFaults = 0xc00001feU;
static void dpuClean (const void *start, size_t length)
{
  for (size_t off = 0; off < length; off += 64)
    __asm__ volatile ("dc civac, %0" :: "r" (static_cast<const uint8_t *> (start) + off) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
}
static bool dpuTlbFlush (uintptr_t cb)
{
  write32 (cb, 0x618, 0); write32 (cb, 0x7f0, 0);   // TLBIALL, TLBSYNC
  __asm__ volatile ("dsb sy" ::: "memory");
  for (unsigned spin = 0; spin < 100000; ++spin) if (!(read32 (cb, 0x7f4) & 1)) return true;
  return false;
}
static void dpuEnable (uintptr_t smmu, uintptr_t cb, uint32_t bank, uint32_t oldSctlr)
{
  (void) smmu;
  const size_t bytes = (2 + kDpuSlots * kDpuSlotTables) * 4096;
  IOBufferMemoryDescriptor *tables = IOBufferMemoryDescriptor::inTaskWithOptions (
    kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) |
    static_cast<IOOptionBits> (kIOMemoryMapperNone), bytes, 4096);
  gDpuLock = IOLockAlloc ();
  if (!tables || !gDpuLock) {native_ufs_dpu_state = 0xdead0002U; return;}
  uint64_t *l1 = static_cast<uint64_t *> (tables->getBytesNoCopy ()), *l2 = l1 + 512;
  const uint64_t pa = tables->getPhysicalSegment (0, nullptr, kIOMemoryMapperNone);
  bzero (l1, bytes);
  // Normal non-cacheable (attribute 0 = 0x44), not shareable, access flag, readable and writable at both privilege levels.
  const uint64_t attrs = (1ULL << 10) | (1ULL << 6);
  // i564: the first fetch faulted at once with FSYNR0 level 0, so the walk may start at level 0 although T0SZ 32 means level 1. One table
  // serves every level: [0] points back at itself (level 0 -> level 1, level 1 -> level 2 for the window), [2] and [3] are the 1 GiB
  // blocks, [128 + t] the window's level 3 tables. The second page stays unused.
  (void) l2;
  l1[0] = pa | 3;
  l1[2] = 0x80000000ULL | attrs | 1;
  l1[3] = 0xc0000000ULL | attrs | 1;
  for (uint32_t t = 0; t < kDpuSlots * kDpuSlotTables; ++t) l1[(kDpuWindow >> 21) + t] = (pa + (2 + t) * 4096ULL) | 3;
  dpuClean (l1, bytes);
  const uint32_t old[5] = {read32 (cb, 0x20), read32 (cb, 0x24), read32 (cb, 0x10), read32 (cb, 0x30), read32 (cb, 0x38)};
  gDpuLiveCb = cb;
  write32 (cb, 0x20, static_cast<uint32_t> (pa)); write32 (cb, 0x24, static_cast<uint32_t> (pa >> 32));
  // TCR2 (PASIZE bits 2:0, SEP bits 17:15): 48-bit output and SEP 7 (the sign extension comes from the upstream address, as arm-smmu's AArch64 contexts set it). SEP 0 takes
  // IA[31] as the sign bit, so every address with bit 31 set but zero above it (the display's own framebuffer at 0xb90f7500: i564, and the
  // first fetch of every earlier try) is out of TTBR0's range and faults at level 0.
  write32 (cb, 0x10, 5U | (7U << 15));
  write32 (cb, 0x30, 32U | (1U << 23));               // T0SZ 32, non-cacheable walks, 4 KiB granule, no TTBR1
  write32 (cb, 0x38, 0x44);                           // MAIR attribute 0: normal non-cacheable
  __asm__ volatile ("dsb sy" ::: "memory");
  volatile uint32_t *c = native_ufs_dpu_check;
  c[0] = read32 (cb, 0x20); c[1] = read32 (cb, 0x30); c[2] = read32 (cb, 0x58);
  const auto undo = [&] (uint32_t why) {
    write32 (cb, 0x0, oldSctlr);
    __asm__ volatile ("dsb sy; isb" ::: "memory");
    write32 (cb, 0x20, old[0]); write32 (cb, 0x24, old[1]); write32 (cb, 0x10, old[2]); write32 (cb, 0x30, old[3]); write32 (cb, 0x38, old[4]);
    const uint32_t fsr = read32 (cb, 0x58);
    if (fsr & (1U << 30)) write32 (cb, 0x8, 1);        // RESUME: terminate a stalled transaction
    if (fsr & kDpuFaults) write32 (cb, 0x58, fsr);     // write one to clear
    dpuTlbFlush (cb);
    native_ufs_dpu_state = why;
  };
  if (c[0] != static_cast<uint32_t> (pa) || c[1] != (32U | (1U << 23))) {undo (0xdead0003U); return;}   // the bank ignores our writes
  if (!dpuTlbFlush (cb)) {undo (0xdead0004U); return;}
  write32 (cb, 0x0, 1U | (1U << 5) | (1U << 6));      // SCTLR: M, CFRE, CFIE; a fault terminates instead of stalling the display
  __asm__ volatile ("dsb sy; isb" ::: "memory");
  // Watch the display's own fetches for 10 ms (>1 frame at 120 Hz; 50 ms with
  // marble-dpu-audit=1) and turn translation off again at the first fault.
  uint32_t audit = 0;
  PE_parse_boot_argn ("marble-dpu-audit", &audit, sizeof (audit));
  const uint32_t watchUs = audit ? 50000U : 10000U;
  uint32_t fsr = 0, us = 0;
  for (; us < watchUs; us += 500) {
    fsr = read32 (cb, 0x58);
    if (fsr & kDpuFaults) break;
    IODelay (500);
  }
  c[3] = fsr; c[7] = us;
  if (fsr & kDpuFaults) {
    c[4] = read32 (cb, 0x60); c[5] = read32 (cb, 0x64); c[6] = read32 (cb, 0x68);
    undo (0xdead0005U); return;
  }
  gDpuTables = l1; gDpuCb = cb;
  native_ufs_dpu_state = 0x80000000U | bank;
}
static void startDpu() {
    if(dpuSmmuMap)return;
    auto *memory=IODeviceMemory::withRange(0x15000000ULL,0xd0000);
    dpuSmmuMap=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
    OSSafeReleaseNULL(memory);
    if(!dpuSmmuMap)return;
    const unsigned scanout=2;
    const uintptr_t s = dpuSmmuMap->getVirtualAddress();
    const uint32_t idr0 = read32 (s, 0x20), idr1 = read32 (s, 0x24);
    const unsigned groups = (idr0 & 255) > 128 ? 128 : (idr0 & 255), banks = idr1 & 255;
    const unsigned pages = 1U << (((idr1 >> 28) & 7) + 1);
    native_ufs_dpu_smmu[1] = read32 (s, 0x0); native_ufs_dpu_smmu[2] = idr0; native_ufs_dpu_smmu[3] = idr1;
    unsigned valid = 0;
    for (unsigned k = 0; k < 2; ++k) native_ufs_dpu_smmu[4 + 9 * k] = 0xffffffffU;
    for (unsigned i = 0; i < groups; ++i) {
      const uint32_t smr = read32 (s, 0x800 + 4 * i);
      if (!(smr & 0x80000000U)) continue;
      ++valid;
      const uint32_t mask = (smr >> 16) & 0x7fff;
      for (unsigned k = 0; k < 2; ++k) {
        volatile uint32_t *r = &native_ufs_dpu_smmu[4 + 9 * k];
        if (r[0] != 0xffffffffU || ((smr ^ (0x2800U + 0x400U * k)) & 0x7fff & ~mask)) continue;
        const uint32_t s2cr = read32 (s, 0xc00 + 4 * i), bank = s2cr & 255;
        r[0] = i | (bank << 16); r[1] = smr; r[2] = s2cr;
        if (((s2cr >> 16) & 3) == 0 && bank < banks && (pages + banks) * 4096 <= 0xd0000) {
          const uintptr_t cb = s + (pages + bank) * 4096;
          r[3] = read32 (s, 0x1000 + 4 * bank); r[4] = read32 (s, 0x1800 + 4 * bank);
          r[5] = read32 (cb, 0x0); r[6] = read32 (cb, 0x20); r[7] = read32 (cb, 0x24); r[8] = read32 (cb, 0x30);
          native_ufs_dpu_smmu[22 + k] = read32 (cb, 0x58);
        }
      }
    }
    native_ufs_dpu_smmu[0] = 0x80000000U | groups | (valid << 8) | (banks << 16);
    const uint32_t found = native_ufs_dpu_smmu[4], bank = found >> 16;
    if (scanout && found != 0xffffffffU && bank < banks && ((native_ufs_dpu_smmu[6] >> 16) & 3) == 0 && !(native_ufs_dpu_smmu[9] & 1) &&
        ((native_ufs_dpu_smmu[7] >> 16) & 3) == 1) {
      dpuEnable (s, s + (pages + bank) * 4096, bank, native_ufs_dpu_smmu[9]);
    } else if (scanout) {
      native_ufs_dpu_state = 0xdead0001U;
    }
}
IOMemoryMap *mailboxMap;
IOMemoryMap *scanoutMdpMap;
volatile uint32_t *scanoutMdp;
IOMemoryMap *scanoutDsiMap;
volatile uint32_t *scanoutDsi;
constexpr uint32_t kTimingEngine = 0x36000 / 4, kActiveInterface = 0x160f4 / 4;
constexpr uint32_t kDsiControl = 4 / 4, kDsiVideoEngine = 1u << 1;
uint32_t savedTiming;
uint32_t scanoutParked,scanoutDrained;
bool hasDeferredFlip;
uint32_t deferredSlot;
extern "C" void native_legacy_direct_resumed(void) __attribute__((weak_import));
volatile MARBLE_SCANOUT *mailbox;
MarbleScanoutLayout layout;
MarbleScanoutOwnership ownership;
bool ready, failed;
IOLock *scanoutLock;

// Marble's DT binds the single firmware VIG0 pipe to a QSEED 0x3001 scaler.
constexpr uint32_t kPipeOffsets[8]={0x5000,0x7000,0x9000,0xb000,0x25000,0x27000,0x29000,0x2b000};
constexpr uint32_t kVig0 = kPipeOffsets[0];
constexpr uint32_t kQseed = kVig0 + 0xa00;
constexpr uint32_t kScalerRegisters[] = {
    kVig0 + 0x00, kVig0 + 0x04, kVig0 + 0x0c,
    kVig0 + 0x100, kVig0 + 0x104, kVig0 + 0x108,
    kVig0 + 0x110, kVig0 + 0x114, kVig0 + 0x118,
    kVig0 + 0x120, kVig0 + 0x124, kVig0 + 0x128,
    kQseed + 0x10, kQseed + 0x14, kQseed + 0x18, kQseed + 0x1c,
    kQseed + 0x20, kQseed + 0x40, kQseed + 0x44, kQseed + 0x48,
    kQseed + 0x90, kQseed + 0x94, kQseed + 0x98, kQseed + 0x9c,
    kQseed + 0x04,
};
uint32_t firmwareScalerRegisters[sizeof(kScalerRegisters) / sizeof(kScalerRegisters[0])];
bool scaling;

void refresh() {
    __asm__ volatile("dc ivac,%0\n\tdsb sy"::"r"(mailbox):"memory");
    marble_scanout_state[1]=mailbox->error;
    marble_scanout_state[4]=mailbox->presented;
    marble_scanout_state[5]=mailbox->timeouts;
    marble_scanout_state[6]=mailbox->longest_us;
    marble_scanout_state[9]=mailbox->checkpoint;
    // Firmware DCS short responses retain the packet data type in byte zero.
    __asm__ volatile("dc ivac,%0\n\tdsb sy"::"r"(&mailbox->panel_status[0]):"memory");
    for (unsigned i=0;i<8;++i) marble_panel_dcs_state[i]=mailbox->panel_status[i];
    __asm__ volatile("dc ivac,%0\n\tdsb sy"::"r"(&mailbox->panel_mode_status[0]):"memory");
    for (unsigned i=0;i<12;++i) marble_panel_mode_state[i]=mailbox->panel_mode_status[i];
    marble_scanout_state[14]=mailbox->panel_status[0];
    marble_scanout_state[15]=mailbox->panel_status[1]|(mailbox->panel_status[2]<<32);
}
bool configure() {
    if (ready) return true;
    if (failed) return false;
    failed=true;
    unsigned enabled=0;PE_parse_boot_argn("marble-display-flip",&enabled,sizeof(enabled));
    if (enabled!=1) return false;
    marble_scanout_state[0]=1;
    IORegistryEntry *node=IORegistryEntry::fromPath("/chosen/memory-map",gIODTPlane);
    OSData *data=node ? OSDynamicCast(OSData,node->getProperty("RootDisks")) : nullptr;
    uint64_t range[2]={};
    if (data && data->getLength()==sizeof(range)) memcpy(range,data->getBytesNoCopy(),sizeof(range));
    OSSafeReleaseNULL(node);
    if (!range[0] || range[1]!=sizeof(ROOT_STAGE_TABLE)) {marble_scanout_state[1]=1;return false;}
    auto *memory=IOMemoryDescriptor::withAddressRange(range[0],range[1],kIODirectionIn|kIOMemoryMapperNone,nullptr);
    auto *mapping=memory ? memory->map(kIOMapAnywhere|kIOMapCopybackCache) : nullptr;
    OSSafeReleaseNULL(memory);
    if (!mapping) {marble_scanout_state[1]=2;return false;}
    ROOT_STAGE_TABLE stage;memcpy(&stage,reinterpret_cast<void *>(mapping->getVirtualAddress()),sizeof(stage));mapping->release();
    const auto &kernel=stage.Disks[2];
    if (stage.Magic!=ROOT_STAGE_MAGIC || kernel.Count!=1 || kernel.Bytes<0x100000 || kernel.Bytes>kernel.Extents[0].Bytes) {marble_scanout_state[1]=3;return false;}
    const uint64_t address=kernel.Extents[0].Address+kernel.Bytes-0x100000+MARBLE_SCANOUT_OFFSET;
    memory=IOMemoryDescriptor::withAddressRange(address,sizeof(MARBLE_SCANOUT),kIODirectionInOut|kIOMemoryMapperNone,nullptr);
    mailboxMap=memory ? memory->map(kIOMapAnywhere|kIOMapCopybackCache) : nullptr;OSSafeReleaseNULL(memory);
    if (!mailboxMap) {marble_scanout_state[1]=4;return false;}
    mailbox=reinterpret_cast<volatile MARBLE_SCANOUT *>(mailboxMap->getVirtualAddress());refresh();
    if (mailbox->magic!=MARBLE_SCANOUT_MAGIC || !mailbox->ready || mailbox->error) return false;
    PE_Video video={};
    if (PE_current_console(&video) || video.v_depth!=32 || video.v_rotate ||
        !marbleScanoutLayout(video.v_baseAddr,video.v_width,video.v_height,video.v_rowBytes,&layout) ||
        mailbox->base!=video.v_baseAddr || mailbox->span!=layout.slotBytes ||
        mailbox->width!=video.v_width || mailbox->height!=video.v_height || mailbox->stride!=video.v_rowBytes) {marble_scanout_state[1]=5;return false;}
    for (unsigned i=0;i<8;i++) {
        for (unsigned j=0;j<8;j++) marble_scanout_registers[i][j]=mailbox->registers[i][j];
        if ((mailbox->pipe_mask&(1U<<i)) && !marbleScanoutPipeValid(i,marble_scanout_registers[i],video.v_width,video.v_height,video.v_rowBytes)) {marble_scanout_state[1]=6;return false;}
    }
    scanoutLock=IOLockAlloc();if (!scanoutLock) {marble_scanout_state[1]=7;return false;}
    auto *mdpMemory=IODeviceMemory::withRange(0xae00000,0x38000);
    scanoutMdpMap=mdpMemory ? mdpMemory->map(kIOMapAnywhere|kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(mdpMemory);
    if (!scanoutMdpMap) {marble_scanout_state[1]=8;return false;}
    scanoutMdp=reinterpret_cast<volatile uint32_t *>(scanoutMdpMap->getVirtualAddress());
    marble_scanout_state[2]=mailbox->pipe_mask;marble_scanout_state[3]=0x16000;
    marble_scanout_state[10]=mailbox->version;marble_scanout_state[11]=video.v_baseAddr;
    marble_scanout_state[12]=video.v_rowBytes;marble_scanout_state[13]=layout.slotBytes;
    marble_scanout_state[16]=mailbox->flush_mask;
    auto *dsiMemory = IODeviceMemory::withRange(0xae94000, 0x1000);
    scanoutDsiMap = dsiMemory ? dsiMemory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(dsiMemory);
    if (scanoutDsiMap) scanoutDsi = reinterpret_cast<volatile uint32_t *>(scanoutDsiMap->getVirtualAddress());
    unsigned mode=0;
    PE_parse_boot_argn("marble-dpu-ubwc", &mode, sizeof(mode));
    // This path programs VIG0 only. Keep the firmware layout on split-pipe panels.
    const bool verified = mailbox->pipe_mask == 1 && MarbleUbwc::configure(mode,
        [](unsigned off) { return scanoutMdp[off/4]; },
        [](unsigned off,uint32_t v) { scanoutMdp[off/4]=v; },
        []() { __asm__ volatile("dsb sy" ::: "memory"); });
    marble_ubwc_diag[0] = scanoutMdp[0x58 / 4];
    marble_ubwc_diag[1] = scanoutMdp[0x144 / 4];
    marble_ubwc_diag[2] = scanoutMdp[0x150 / 4];
    marble_ubwc_diag[3] = scanoutMdp[0x154 / 4];
    marble_ubwc_diag[4] = scanoutMdp[(kVig0 + 0x38) / 4];
    marble_ubwc_diag[5] = scanoutMdp[(kVig0 + 0x44) / 4];
    marble_ubwc_diag[6] = scanoutMdp[(kVig0 + 0x48) / 4];
    __atomic_store_n(&marble_ubwc_diag[7],verified ? mode : 0u,__ATOMIC_RELEASE);
    IOLog("MarbleScanout: ubwc dec=%x static=%x ctrl=%x pred=%x vig0(op=%x static=%x fetch=%x) mode=%u\n",
          marble_ubwc_diag[0], marble_ubwc_diag[1], marble_ubwc_diag[2], marble_ubwc_diag[3],
          marble_ubwc_diag[4], marble_ubwc_diag[5], marble_ubwc_diag[6], marble_ubwc_diag[7]);
    ready=true;failed=false;marble_scanout_state[0]=2;
    IOLog("MarbleScanout: kernel MMIO buffers=%u pipes=%x span=%llu\n",MarbleScanoutSlots,mailbox->pipe_mask,layout.slotBytes);
    return true;
}
IOReturn scanoutFlip(uint32_t slot) {
    if (!scanoutMdp || (slot>=MarbleScanoutSlots && slot!=0xffffffffU)) return kIOReturnBadArgument;
    const uint32_t mask=mailbox->pipe_mask, flush=mailbox->flush_mask;
    if (!mask || !flush || (mask&~0xffU)) return kIOReturnBadArgument;
    const uint64_t address=slot==0xffffffffU ? mailbox->base : layout.address+slot*layout.slotBytes;
    const uint32_t busyFlush=flush | MarbleDisplay::flushMask;
    if (address>UINT32_MAX || scanoutMdp[0x16018/4]&busyFlush) return kIOReturnBusy;
    // Validate the complete transaction before changing any pipe address.
    for (unsigned i=0;i<8;++i) if (mask&(1U<<i)) {
        const uint64_t source=marble_scanout_registers[i][2];
        if (source<mailbox->base || source-mailbox->base>=layout.slotBytes ||
            address+source-mailbox->base>UINT32_MAX) return kIOReturnBadArgument;
    }
    if (savedTiming) {
        // The panel is asleep. Keep the latest buffer pinned for the first
        // scan on resume, without waiting for a disabled frame boundary.
        deferredSlot = slot;
        hasDeferredFlip = true;
        ++marble_scanout_idle_stats[2];
        return kIOReturnSuccess;
    }
    for (unsigned i=0;i<8;++i) if (mask&(1U<<i))
        scanoutMdp[(kPipeOffsets[i]+0x14)/4]=uint32_t(address+marble_scanout_registers[i][2]-mailbox->base);
    __asm__ volatile("dsb sy" ::: "memory");
    scanoutMdp[0x16018/4]=flush;
    __asm__ volatile("dsb sy" ::: "memory");
    const uint64_t began=mach_absolute_time();uint64_t ns=0;
    while (scanoutMdp[0x16018/4]&flush) {
        IOSleep(1);
        absolutetime_to_nanoseconds(mach_absolute_time()-began,&ns);
        if (ns>=50000000) return kIOReturnTimeout;
    }
    return kIOReturnSuccess;
}
// Called with scanoutLock held, after the DCS sleep-in completes.
void applyVblankLocked(bool);
void restoreVblankLocked();
void parkScanout() {
    if (!scanoutDsi || savedTiming || (scanoutMdp[kActiveInterface] & 6u) != 2u ||
        (scanoutDsi[kDsiControl] & 3u) != 3u) return;
    __atomic_store_n(&scanoutParked, 1u, __ATOMIC_RELEASE);
    // Drain any in-flight direct-scanout flush before stopping the timing engine.
    const uint32_t activeFlush=mailbox->flush_mask | MarbleDisplay::flushMask;
    for (unsigned ms=0;ms<25 && (scanoutMdp[0x16018/4]&activeFlush);++ms) IOSleep(1);
    if(scanoutMdp[0x16018/4]&activeFlush) {
        __atomic_store_n(&scanoutParked,0u,__ATOMIC_RELEASE);
        return;
    }
    const uint32_t timing = scanoutMdp[kTimingEngine];
    if (!timing) {
        __atomic_store_n(&scanoutParked, 0u, __ATOMIC_RELEASE);
        return;
    }
    applyVblankLocked(false);
    scanoutMdp[kTimingEngine] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    // The existing panel modes run at 60/90/120 Hz. Drain the current frame
    // before turning off the DSI video engine. Command mode stays available.
    IOSleep(20);
    scanoutDsi[kDsiControl] = scanoutDsi[kDsiControl] & ~kDsiVideoEngine;
    __asm__ volatile("dsb sy" ::: "memory");
    savedTiming = timing;
    __atomic_store_n(&scanoutDrained,1u,__ATOMIC_RELEASE);
    native_adreno_scanout_released();
    ++marble_scanout_idle_stats[0];
}

bool resumeScanout() {
    if (!savedTiming) return false;
    __atomic_store_n(&scanoutDrained,0u,__ATOMIC_RELEASE);
    scanoutDsi[kDsiControl] = scanoutDsi[kDsiControl] | kDsiVideoEngine;
    __asm__ volatile("dsb sy" ::: "memory");
    scanoutMdp[kTimingEngine] = savedTiming;
    __asm__ volatile("dsb sy" ::: "memory");
    savedTiming = 0;
    restoreVblankLocked();
    return true;
}

void releaseScanout() {
    __atomic_store_n(&scanoutParked, 0u, __ATOMIC_RELEASE);
    ++marble_scanout_idle_stats[1];
    if (hasDeferredFlip) {
        const IOReturn status = scanoutFlip(deferredSlot);
        if (status) ++marble_scanout_idle_stats[3];
        hasDeferredFlip = false;
    }
}

IOReturn flip(uint32_t slot, uint64_t timeoutNs=100000000) {
    refresh();
    if (mailbox->requested!=mailbox->completed) return kIOReturnBusy;
    const uint32_t sequence=mailbox->requested+1;
    mailbox->slot=slot;__asm__ volatile("dmb ishst":::"memory");mailbox->requested=sequence;
    __asm__ volatile("dc cvac,%0\n\tdsb sy\n\tsev"::"r"(reinterpret_cast<uintptr_t>(mailbox)+64):"memory");
    const uint64_t began=mach_absolute_time();uint64_t ns=0;
    do {
        refresh();
        if (mailbox->completed==sequence) return mailbox->error ? kIOReturnIOError : kIOReturnSuccess;
        IOSleep(1);__asm__ volatile("sev":::"memory");
        absolutetime_to_nanoseconds(mach_absolute_time()-began,&ns);
    } while (ns<timeoutNs);
    return kIOReturnTimeout;
}
}
extern "C" bool native_gop_scanout_drained(void) {
    return __atomic_load_n(&scanoutDrained,__ATOMIC_ACQUIRE)!=0;
}
extern "C" bool native_gop_scanout_is_parked(void) {
    return __atomic_load_n(&scanoutParked, __ATOMIC_ACQUIRE) != 0;
}
// Serialize a short register transaction with the power transition. The
// panel command path releases this lock before calling the display work loop.
extern "C" bool native_gop_direct_begin(void) {
    if (native_gop_scanout_is_parked()) return false;
    IOLockLock(scanoutLock);
    if (!native_gop_scanout_is_parked()) return true;
    IOLockUnlock(scanoutLock);
    return false;
}
extern "C" void native_gop_direct_end(void) {
    IOLockUnlock(scanoutLock);
}
extern "C" bool native_gop_scanout_active(void) {
    if (!ready) return false;
    IOLockLock(scanoutLock);
    const bool active = !failed && ownership.shown < MarbleScanoutSlots;
    IOLockUnlock(scanoutLock);
    return active;
}
extern "C" bool native_marble_panel_control_available(void) {
    return configure() && mailbox->reserved[4]==MARBLE_PANEL_DCS_CAP;
}
static IOReturn panelControl(uint32_t operation,uint32_t value) {
    if (!native_marble_panel_control_available()) return kIOReturnUnsupported;
    IOLockLock(scanoutLock);
    unsigned native=0;PE_parse_boot_argn("marble-native-services",&native,sizeof(native));
    const bool panelPower = operation == MARBLE_PANEL_POWER;
    const bool resumed = panelPower && value && resumeScanout();
    IOReturn result;
    if (native) {
        result = native_marble_kernel_panel_control(operation, value, mailbox);
    } else {
        mailbox->reserved[0] = value;
        result = flip(operation, operation == MARBLE_PANEL_REFRESH ? 1000000000 : 500000000);
    }
    // Keep direct flips deferred through sleep-out and display-on.
    if (resumed) {
        if (!result) releaseScanout();
        else parkScanout();
    }
    if (!result && panelPower && !value) parkScanout();
    IOLockUnlock(scanoutLock);
    if (resumed && !result && &native_legacy_direct_resumed) native_legacy_direct_resumed();
    return result;
}
extern "C" IOReturn native_marble_panel_set_brightness(uint32_t value) {
    return panelControl(MARBLE_PANEL_BRIGHTNESS,value<4?4:value>4095?4095:value);
}
extern "C" IOReturn native_marble_panel_set_refresh(uint32_t hz) {
    if (!native_marble_panel_control_available() || mailbox->reserved[3]!=MARBLE_PANEL_REFRESH_CAP)
        return kIOReturnUnsupported;
    return panelControl(MARBLE_PANEL_REFRESH,hz);
}
extern "C" IOReturn native_legacy_panel_power(unsigned long state) {
    return panelControl(MARBLE_PANEL_POWER,state!=0);
}
extern "C" IOMemoryDescriptor *native_gop_scanout_ring(uint32_t *slots,uint64_t *slotBytes) {
    if (!slots || !slotBytes || !configure()) return nullptr;
    auto *memory=IODeviceMemory::withRange(layout.address,layout.bytes);
    if (!memory) return nullptr;
    *slots=MarbleScanoutSlots;*slotBytes=layout.slotBytes;return memory;
}
extern "C" IOReturn native_gop_scanout_present(uint32_t slot) {
    if (!ready) return kIOReturnNotReady;
    IOLockLock(scanoutLock);
    if (failed || !ownership.begin(slot)) {IOLockUnlock(scanoutLock);return kIOReturnNotReady;}
    marble_scanout_state[8]=ownership.pending;const IOReturn status=scanoutFlip(slot);
    if (!status) {
        ownership.latched(slot);marble_scanout_state[7]=ownership.shown;marble_scanout_state[8]=ownership.pending;
        if (!savedTiming) {
            const uint32_t count = marble_scanout_latch_count;
            marble_scanout_latch_ticks[count % 2048] = mach_absolute_time();
            __atomic_store_n(&marble_scanout_latch_count, count + 1, __ATOMIC_RELEASE);
        }
    }
    else failed=true;
    IOLockUnlock(scanoutLock);return status;
}
extern "C" bool native_gop_scanout_snapshot(void *output, uint64_t capacity) {
    if (!ready || !output) return false;
    const uint64_t pictureBytes = uint64_t(mailbox->stride) * mailbox->height;
    if (!pictureBytes || pictureBytes > layout.slotBytes || capacity < pictureBytes) return false;
    IOLockLock(scanoutLock);
    const uint32_t slot = ownership.shown;
    if (slot >= MarbleScanoutSlots) { IOLockUnlock(scanoutLock); return false; }
    auto *memory = IODeviceMemory::withRange(layout.address + uint64_t(slot) * layout.slotBytes,
                                            layout.slotBytes);
    auto *mapping = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(memory);
    if (mapping) {
        const volatile uint32_t *source = reinterpret_cast<const volatile uint32_t *>(mapping->getVirtualAddress());
        auto *destination = static_cast<uint32_t *>(output);
        for (uint64_t word = 0; word < pictureBytes / 4; ++word) destination[word] = source[word];
        mapping->release();
    }
    IOLockUnlock(scanoutLock);
    return mapping != nullptr;
}
// Sample the live linear scanout framebuffer directly above the under-OLED
// TCS3701 sensor (factory CWB center (745, 51) on 1080x2400) for per-channel
// RGB leakage subtraction without allocating or stalling the display path.
extern "C" bool native_marble_sample_als_patch(uint8_t rgbOut[3]) {
    static uint8_t sLastAlsRgb[3];
    static bool sLastAlsRgbValid = false;
    if (!rgbOut) return false;
    if (!ready || !scanoutMdp || !mailbox || native_gop_scanout_is_parked()) {
        sLastAlsRgbValid = false;
        return false;
    }
    if (scanoutMdp[(kVig0 + 0x38) / 4] & 1U) { // BWC_EN (UBWC frame)
        if (sLastAlsRgbValid) {
            rgbOut[0] = sLastAlsRgb[0];
            rgbOut[1] = sLastAlsRgb[1];
            rgbOut[2] = sLastAlsRgb[2];
            return true;
        }
        return false;
    }
    const uint32_t iova = scanoutMdp[(kPipeOffsets[0] + 0x14) / 4];
    const uint32_t stride = scanoutMdp[(kPipeOffsets[0] + 0x24) / 4];
    if (!iova || stride < 1080u * 4u || stride > 8192u * 4u || (stride & 3u)) return false;
    uint32_t srcW = mailbox->width, srcH = mailbox->height;
    if (scaling && marble_scanout_scaler[1]) {
        srcW = marble_scanout_scaler[1] & 0xffffu;
        srcH = marble_scanout_scaler[1] >> 16;
    }
    if (srcW < 320u || srcW > 4096u || srcH < 320u || srcH > 4096u) return false;
    const uint32_t cx = (745u * srcW) / 1080u;
    const uint32_t cy = (51u * srcH) / 2400u;
    const bool useDpu = gDpuTables && gDpuLock &&
                        iova >= kDpuWindow &&
                        uint64_t(iova) < kDpuWindow + uint64_t(kDpuSlots) * kDpuSlotBytes;
    if (!useDpu) return false;
    IOLockLock(gDpuLock);
    uint32_t sumR = 0, sumG = 0, sumB = 0, count = 0;
    for (int dy = -8; dy <= 8; dy += 4) {
        const int py = int(cy) + dy;
        if (py < 0 || uint32_t(py) >= srcH) continue;
        for (int dx = -8; dx <= 8; dx += 4) {
            const int px = int(cx) + dx;
            if (px < 0 || uint32_t(px) >= srcW) continue;
            const uint64_t addr = uint64_t(iova) + uint64_t(py) * stride + uint64_t(px) * 4u;
            const uint64_t rel = addr - kDpuWindow;
            if (rel >= uint64_t(kDpuSlots) * kDpuSlotBytes) continue;
            const uint32_t slot = uint32_t(rel / kDpuSlotBytes);
            const uint32_t pageIdx = uint32_t((rel % kDpuSlotBytes) >> 12);
            const uint64_t pte = gDpuTables[1024 + size_t(slot) * kDpuSlotTables * 512 + pageIdx];
            if ((pte & 3u) != 3u) continue;
            const uint64_t pa = (pte & 0x0000fffffffff000ULL) | (addr & 0xfffULL);
            if (pa < gPhysBase || pa - gPhysBase >= gPhysSize) continue;
            const vm_offset_t kv = phystokv(pa);
            if (!kv) continue;
            const uint32_t pix = *reinterpret_cast<const volatile uint32_t *>(kv);
            sumB += pix & 0xffu;
            sumG += (pix >> 8) & 0xffu;
            sumR += (pix >> 16) & 0xffu;
            ++count;
        }
    }
    IOLockUnlock(gDpuLock);
    if (!count) return false;
    rgbOut[0] = uint8_t(sumR / count);
    rgbOut[1] = uint8_t(sumG / count);
    rgbOut[2] = uint8_t(sumB / count);
    sLastAlsRgb[0] = rgbOut[0];
    sLastAlsRgb[1] = rgbOut[1];
    sLastAlsRgb[2] = rgbOut[2];
    sLastAlsRgbValid = true;
    return true;
}
extern "C" void native_gop_scanout_restore() {
    if (!ready) return;
    IOLockLock(scanoutLock);const IOReturn status=scanoutFlip(0xffffffffU);
    if (!status) {failed=false;ownership.restored();marble_scanout_state[7]=ownership.shown;marble_scanout_state[8]=ownership.pending;}
    else failed=true;
    IOLockUnlock(scanoutLock);
}

extern "C" uint32_t native_ufs_dpu_map (unsigned slot, const uint64_t *pages, unsigned count)
{
  if (!gDpuTables || !pages || !count || slot >= kDpuSlots || count > kDpuSlotBytes / 4096) return 0;
  for (unsigned i=0; i<count; ++i) if (!pages[i] || (pages[i] & 4095u)) return 0;
  IOLockLock(gDpuLock);
  uint64_t *l3 = gDpuTables + 1024 + static_cast<size_t> (slot) * kDpuSlotTables * 512;
  const uint64_t attrs = (1ULL << 10) | (1ULL << 6);
  for (unsigned i = 0; i < kDpuSlotTables * 512; ++i) {
    l3[i] = i < count ? (pages[i] | attrs | 3) : 0;
  }
  dpuClean (l3, kDpuSlotTables * 4096);
  const bool synced = dpuTlbFlush (gDpuCb);
  IOLockUnlock (gDpuLock);
  return synced ? kDpuWindow + slot * kDpuSlotBytes : 0;
}

// Board binding for Sheng's native scanout; firmware supplies the active pipes.
extern "C" bool native_gop_direct_config(uint32_t *pipes,uint32_t *offsets,
                                         uint32_t *mask,uint32_t *flush,
                                         uint32_t *base,uint32_t *stride) {
    if(!configure())return false;
    startDpu();
    if((native_ufs_dpu_state&0xffff0000U)!=0x80000000U)return false;
    for(unsigned i=0;i<8;++i) {
        // NativeLegacyDisplay maps MDP starting at 0xae01000.
        pipes[i]=kPipeOffsets[i]-0x1000;
        offsets[i]=(mailbox->pipe_mask&(1U<<i))?marble_scanout_registers[i][2]-uint32_t(mailbox->base):0;
    }
    *mask=mailbox->pipe_mask;*flush=mailbox->flush_mask;
    *base=uint32_t(mailbox->base);*stride=mailbox->stride;
    return true;
}

// Called on the display workloop before the existing address/stride flush.
// Keep the boot plane's output rectangle and format, and scale its RGB input.
extern "C" bool native_gop_direct_scale_supported(uint32_t width, uint32_t height);
extern "C" bool native_gop_direct_scale(uint32_t width, uint32_t height);

// Panic text is drawn into the firmware plane even when a user surface owns
// VIG0. Use the saved registers with IRQs masked, without sleeping, allocating
// or taking the display work loop's lock. A sleeping panel stays quiescent.
extern "C" uint32_t native_legacy_console_handoff(void);
extern "C" void native_marble_panic_display(void) {
    if (!ready || !scanoutMdp || !mailbox) return;
    uint32_t active=0;
    if (!__atomic_compare_exchange_n(&scanoutParked,&active,1u,false,
                                     __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) return;
    const uint32_t mixerFlush=native_legacy_console_handoff();
    native_gop_direct_scale(0,0);
    for (unsigned i=0;i<8;++i) if (mailbox->pipe_mask & (1u<<i)) {
        scanoutMdp[(kPipeOffsets[i]+0x14)/4]=marble_scanout_registers[i][2];
        scanoutMdp[(kPipeOffsets[i]+0x24)/4]=marble_scanout_registers[i][3];
    }
    __asm__ volatile("dsb sy" ::: "memory");
    scanoutMdp[0x16018/4]=mailbox->flush_mask|mixerFlush;
    __asm__ volatile("dsb sy" ::: "memory");
}

bool native_gop_direct_scale_supported(uint32_t width, uint32_t height)
{
    // The two iOS 18 display zoom modes in profiles/marble-display.toml.
    bool displayMode = (width == 1125 && height == 2436) || (width == 960 && height == 2079);
    // 24B119 can select the native or zoomed iPhone16,2 compositor size.
    displayMode |= (width == 1290 && height == 2796) || (width == 1179 && height == 2556);
    displayMode |= (width == 1170 && height == 2598) || (width == 1170 && height == 2532);
    return displayMode && ready && mailbox->pipe_mask == 1 &&
           mailbox->width == 1080 && mailbox->height == 2400 &&
           marble_scanout_registers[0][1] == 0 &&
           marble_scanout_registers[0][2] == mailbox->base;
}

extern "C" bool native_gop_direct_scale(uint32_t width, uint32_t height)
{
    if (!width && !height) {
        if (scaling) {
            for (unsigned i = 0; i < sizeof(kScalerRegisters) / sizeof(kScalerRegisters[0]); ++i)
                scanoutMdp[kScalerRegisters[i] / 4] = firmwareScalerRegisters[i];
            scaling = false;
            ++marble_scanout_scaler[4];
        }
        return true;
    }
    if (!native_gop_direct_scale_supported(width, height)) return false;
    const uint32_t source = width | height << 16;
    if (scaling && source == marble_scanout_scaler[1]) return true;

    const uint32_t version = scanoutMdp[kQseed / 4];
    marble_scanout_scaler[0] = version;
    if ((version != 0x3001 && version != 0x30010000) ||
        (scanoutMdp[(kVig0 + 0x170) / 4] & 3U))
        return false;

    const uint32_t destination = mailbox->width | mailbox->height << 16;
    const uint32_t stepX = uint32_t((uint64_t(width) << 21) / mailbox->width);
    const uint32_t stepY = uint32_t((uint64_t(height) << 21) / mailbox->height);
    constexpr uint32_t kPreload = 0x02040204;
    constexpr uint32_t kBilinearRgb = (1U << 31) | (3U << 16) | (1U << 14) | 1U;
    const uint32_t values[] = {
        source, source, destination,
        0, 0, source, 0, 0, source, 0, 0, source,
        stepX, stepY, stepX, stepY, kPreload, source, source, destination,
        0, 0, 0, 0, kBilinearRgb,
    };
    static_assert(sizeof(values) == sizeof(firmwareScalerRegisters), "QSEED register count");
    for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        volatile uint32_t &reg = scanoutMdp[kScalerRegisters[i] / 4];
        if (!scaling) firmwareScalerRegisters[i] = reg;
        reg = values[i];
    }
    scaling = true;
    marble_scanout_scaler[1] = source;
    marble_scanout_scaler[2] = destination;
    ++marble_scanout_scaler[3];
    return true;
}

namespace {
struct MarbleUbwcEntry {
    uint64_t physical;
    IOMemoryDescriptor *compDesc;
    uint32_t totalBytes, pixelOffset, pixelPitch, flagPitch, users;
};
constexpr unsigned kMarbleUbwcSlots = 32;
MarbleUbwcEntry gMarbleUbwc[kMarbleUbwcSlots];
IOLock *gMarbleUbwcLock;

bool marbleUbwcCovers(uint32_t bytes, uint32_t offset, uint32_t pitch, uint32_t flags) {
    return bytes <= kDpuSlotBytes && offset >= 4096 && offset < bytes && !(offset & 4095u) &&
           pitch && pitch <= 0xffff && !(pitch & 255u) && flags && flags <= 0xffff && !(flags & 63u) &&
           (pitch / 4u + 15u) / 16u <= flags && offset / flags >= 1u;
}
IOLock *ensureMarbleUbwcLock() {
    IOLock *l = __atomic_load_n(&gMarbleUbwcLock, __ATOMIC_ACQUIRE);
    if (l) return l;
    IOLock *created = IOLockAlloc();
    if (!created) return nullptr;
    IOLock *expected = nullptr;
    if (!__atomic_compare_exchange_n(&gMarbleUbwcLock, &expected, created, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        IOLockFree(created);
        return expected;
    }
    return created;
}
} // namespace

extern "C" bool native_marble_dpu_ubwc_ready(void) {
    return __atomic_load_n(&marble_ubwc_diag[7], __ATOMIC_ACQUIRE) != 0;
}

extern "C" int native_marble_dpu_ubwc_mode(void) {
    return int(__atomic_load_n(&marble_ubwc_diag[7], __ATOMIC_ACQUIRE));
}

extern "C" bool native_marble_note_ubwc_surface(uint64_t iosPa,
    uint32_t totalBytes, uint32_t pixelOffset, uint32_t pixelPitch, uint32_t flagPitch) {
    if (!iosPa || (iosPa & 4095u) ||
        !marbleUbwcCovers(totalBytes, pixelOffset, pixelPitch, flagPitch)) return false;
    IOLock *l = ensureMarbleUbwcLock();
    if (!l) return false;
    bool ok = false;
    IOLockLock(l);
    int empty = -1;
    for (unsigned i = 0; i < kMarbleUbwcSlots; ++i) {
        auto &e = gMarbleUbwc[i];
        if (!e.physical) {
            if (empty < 0) empty = int(i);
            continue;
        }
        if (e.physical == iosPa) {
            if (!e.compDesc && e.totalBytes == totalBytes && e.pixelOffset == pixelOffset &&
                e.pixelPitch == pixelPitch && e.flagPitch == flagPitch && e.users < UINT32_MAX) {
                ++e.users;
                ok = true;
            }
            empty = -1;
            break;
        }
    }
    if (!ok && empty >= 0) {
        gMarbleUbwc[empty] = {iosPa, nullptr, totalBytes, pixelOffset, pixelPitch, flagPitch, 1u};
        ok = true;
    }
    IOLockUnlock(l);
    return ok;
}

extern "C" void native_marble_clear_ubwc_surface(uint64_t iosPa) {
    if (!iosPa) return;
    IOLock *l = __atomic_load_n(&gMarbleUbwcLock, __ATOMIC_ACQUIRE);
    if (!l) return;
    IOLockLock(l);
    for (auto &e : gMarbleUbwc) {
        if (e.physical == iosPa && !e.compDesc && e.users) {
            if (!--e.users) e = {};
            break;
        }
    }
    IOLockUnlock(l);
}

extern "C" bool native_marble_note_ubwc_companion(uint64_t iosPa, IOMemoryDescriptor *compDesc,
    uint32_t totalBytes, uint32_t pixelOffset, uint32_t pixelPitch, uint32_t flagPitch) {
    if (!iosPa || (iosPa & 4095u) || !compDesc ||
        !marbleUbwcCovers(totalBytes, pixelOffset, pixelPitch, flagPitch)) return false;
    IOLock *l = ensureMarbleUbwcLock();
    if (!l) return false;
    compDesc->retain();
    if (compDesc->prepare() != kIOReturnSuccess) {
        compDesc->release();
        return false;
    }
    bool ok = false;
    bool added = false;
    IOLockLock(l);
    int empty = -1;
    for (unsigned i = 0; i < kMarbleUbwcSlots; ++i) {
        auto &e = gMarbleUbwc[i];
        if (!e.physical) {
            if (empty < 0) empty = int(i);
            continue;
        }
        if (e.physical == iosPa) {
            ok = (e.compDesc == compDesc && e.totalBytes == totalBytes &&
                  e.pixelOffset == pixelOffset && e.pixelPitch == pixelPitch &&
                  e.flagPitch == flagPitch);
            empty = -1;
            break;
        }
        if (e.compDesc == compDesc) {
            ok = false;
            empty = -1;
            break;
        }
    }
    if (!ok && empty >= 0) {
        gMarbleUbwc[empty] = {iosPa, compDesc, totalBytes, pixelOffset, pixelPitch, flagPitch, 1u};
        ok = true;
        added = true;
    }
    IOLockUnlock(l);
    if (!added) {
        compDesc->complete();
        compDesc->release();
    }
    return ok;
}

extern "C" void native_marble_clear_ubwc_by_companion(IOMemoryDescriptor *compDesc) {
    if (!compDesc) return;
    IOLock *l = __atomic_load_n(&gMarbleUbwcLock, __ATOMIC_ACQUIRE);
    if (!l) return;
    bool found = false;
    IOLockLock(l);
    for (auto &e : gMarbleUbwc) {
        if (e.compDesc == compDesc) {
            e = {};
            found = true;
            break;
        }
    }
    IOLockUnlock(l);
    if (found) {
        compDesc->complete();
        compDesc->release();
    }
}

extern "C" bool native_marble_query_ubwc_surface(uint64_t iosPa, uint32_t *outTotalBytes,
    uint32_t *outPixelOffset, uint32_t *outPixelPitch, uint32_t *outFlagPitch) {
    if (!iosPa) return false;
    IOLock *l = __atomic_load_n(&gMarbleUbwcLock, __ATOMIC_ACQUIRE);
    if (!l) return false;
    bool found = false;
    IOLockLock(l);
    for (const auto &e : gMarbleUbwc) {
        if (e.physical == iosPa) {
            if (outTotalBytes) *outTotalBytes = e.totalBytes;
            if (outPixelOffset) *outPixelOffset = e.pixelOffset;
            if (outPixelPitch) *outPixelPitch = e.pixelPitch;
            if (outFlagPitch) *outFlagPitch = e.flagPitch;
            found = true;
            break;
        }
    }
    IOLockUnlock(l);
    return found;
}

extern "C" bool native_marble_retain_ubwc_companion(uint64_t iosPa, IOMemoryDescriptor **outCompDesc,
    uint32_t *outTotalBytes, uint32_t *outPixelOffset, uint32_t *outPixelPitch, uint32_t *outFlagPitch) {
    if (outCompDesc) *outCompDesc = nullptr;
    if (!iosPa) return false;
    IOLock *l = __atomic_load_n(&gMarbleUbwcLock, __ATOMIC_ACQUIRE);
    if (!l) return false;
    bool found = false;
    IOLockLock(l);
    for (const auto &e : gMarbleUbwc) {
        if (e.physical == iosPa && e.compDesc) {
            e.compDesc->retain();
            if (e.compDesc->prepare() != kIOReturnSuccess) {
                e.compDesc->release();
                break;
            }
            if (outCompDesc) *outCompDesc = e.compDesc;
            if (outTotalBytes) *outTotalBytes = e.totalBytes;
            if (outPixelOffset) *outPixelOffset = e.pixelOffset;
            if (outPixelPitch) *outPixelPitch = e.pixelPitch;
            if (outFlagPitch) *outFlagPitch = e.flagPitch;
            found = true;
            break;
        }
    }
    IOLockUnlock(l);
    return found;
}

// UniXNU-sheng 7ef6081, ShengDisplayStandby.cpp. Marble has one active
// video interface at MDSS+0x36000, SPI 83 and SDE at MDSS+0x1000.
extern "C" int armcpu_spi_attach(uint32_t,bool,void (*)(void *),void *,uint32_t *,uint64_t *);
extern "C" int armcpu_spi_mask(uint32_t,bool);
namespace {
constexpr uint32_t kMdssIntid=32+83, kIntf1Vsync=1u<<27;
constexpr unsigned kMdpEnable=0x1010/4, kMdpStatus=0x1014/4, kMdpClear=0x1018/4;
struct MarbleVblank {
    bool installed, wanted, faulted;
    unsigned active, spurious;
    uint64_t last, count;
    void (*callback)(void *);
    void *context;
};
MarbleVblank vb;
void restoreVblankLocked() { if(vb.wanted) applyVblankLocked(true); }
void applyVblankLocked(bool enable) {
    if (!vb.installed) return;
    if (enable && !__atomic_load_n(&vb.faulted,__ATOMIC_ACQUIRE)) {
        scanoutMdp[kMdpClear]=kIntf1Vsync;
        scanoutMdp[kMdpEnable]=scanoutMdp[kMdpEnable]|kIntf1Vsync;
    } else {
        scanoutMdp[kMdpEnable]=scanoutMdp[kMdpEnable]&~kIntf1Vsync;
        scanoutMdp[kMdpClear]=kIntf1Vsync;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
void mdssVblankIrq(void *) {
    __atomic_add_fetch(&vb.active,1u,__ATOMIC_SEQ_CST);
    if ((scanoutMdp[0x10/4]&1u) && (scanoutMdp[kMdpStatus]&kIntf1Vsync)) {
        scanoutMdp[kMdpClear]=kIntf1Vsync;
        __asm__ volatile("dsb sy" ::: "memory");
        const uint64_t now=mach_absolute_time();
        __atomic_store_n(&vb.last,now,__ATOMIC_RELEASE);
        __atomic_add_fetch(&vb.count,1ull,__ATOMIC_RELAXED);
        vb.spurious=0;
        auto cb=__atomic_load_n(&vb.callback,__ATOMIC_SEQ_CST);
        if (cb) cb(__atomic_load_n(&vb.context,__ATOMIC_ACQUIRE));
    } else if (++vb.spurious>=64u) {
        // Leave unrelated MDSS sources untouched. The work-loop timer takes over.
        __atomic_store_n(&vb.faulted,true,__ATOMIC_RELEASE);
        armcpu_spi_mask(kMdssIntid,true);
    }
    __atomic_sub_fetch(&vb.active,1u,__ATOMIC_SEQ_CST);
}
}
extern "C" int sheng_dpu_vblank_register(void (*cb)(void *),void *ctx) {
    if (!scanoutLock || !scanoutMdp || !ready) return -1;
    IOLockLock(scanoutLock);
    if (cb && !vb.installed && !scanoutParked && (scanoutMdp[kTimingEngine]&1u)) {
        scanoutMdp[kMdpEnable]=scanoutMdp[kMdpEnable]&~kIntf1Vsync;
        scanoutMdp[kMdpClear]=kIntf1Vsync;
        __asm__ volatile("dsb sy" ::: "memory");
        vb.installed=armcpu_spi_attach(kMdssIntid,false,mdssVblankIrq,nullptr,nullptr,nullptr)==0;
    }
    if (!cb) {
        vb.wanted=false;
        applyVblankLocked(false);
        __atomic_store_n(&vb.callback,nullptr,__ATOMIC_SEQ_CST);
        while (__atomic_load_n(&vb.active,__ATOMIC_SEQ_CST)) IODelay(1);
    }
    __atomic_store_n(&vb.context,ctx,__ATOMIC_RELEASE);
    __atomic_store_n(&vb.callback,cb,__ATOMIC_SEQ_CST);
    const int rc=vb.installed ? 0 : -1;
    IOLockUnlock(scanoutLock);
    return rc;
}
extern "C" void sheng_dpu_vblank_arm(bool on) {
    if (!scanoutLock) return;
    IOLockLock(scanoutLock);
    if (vb.wanted!=on) {
        vb.wanted=on;
        if (!scanoutParked) applyVblankLocked(on);
    }
    IOLockUnlock(scanoutLock);
}
extern "C" uint64_t sheng_dpu_vblank_last_abs() {return __atomic_load_n(&vb.last,__ATOMIC_ACQUIRE);}
extern "C" uint64_t native_marble_vblank_count() {return __atomic_load_n(&vb.count,__ATOMIC_RELAXED);}
