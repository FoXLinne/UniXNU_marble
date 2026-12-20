// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from UniXNU/ShengUfs 99d8bcd3 NativeUfs.cpp. The sole slot uses
// its own generation in Signalled, not the upstream 32-slot gSlotGen table.
// Only TransferPoll may complete a command, on doorbell + OCS + fatal checks.
#pragma once
constexpr unsigned kMarbleUfsIntid = 32 + 265; // SM7475 live device tree
enum UfsCounter : unsigned {
  Schema, Mode, Reason, Ack, Signalled, Sleeps, Woken, Timeouts, Races, Late,
  Spurious, Observed, NoBlock, Refused, GicConfig, Slow, VerySlow, MaxUs,
  MissingRun, SpuriousRun, Count
};
static_assert(Count == 20);
static uint64_t ufsGet(UfsCounter k) {
  return __atomic_load_n(&marble_ufs_irq_stats[k], __ATOMIC_ACQUIRE);
}
static void ufsSet(UfsCounter k, uint64_t n) {
  __atomic_store_n(&marble_ufs_irq_stats[k], n, __ATOMIC_RELEASE);
}
static uint64_t ufsInc(UfsCounter k) {
  return __atomic_add_fetch(&marble_ufs_irq_stats[k], 1ull, __ATOMIC_RELAXED);
}
static uint32_t hostCompletionCount(unsigned slot) {
  return slot ? 0 : static_cast<uint32_t>(ufsGet(Signalled));
}
static event_t ufsEvent() { return (event_t)(uintptr_t)&marble_ufs_irq_stats[Signalled]; }
static bool hostInterruptMode() {
  const auto m = ufsGet(Mode);
  return !gHostPanic && (m == 1 || m == 2);
}
// Modes 0/1/2/3: polling, proving delivery, timed waits, latched fallback.
// No command reissue, controller reset or loss of diagnostic error bits.
static void ufsFallback(unsigned reason) {
  if (__atomic_exchange_n(&marble_ufs_irq_stats[Mode], 3ull, __ATOMIC_ACQ_REL) == 3) return;
  ufsSet(Reason, reason);
  hostWrite(0x24, 0);
  (void)armcpu_spi_mask(kMarbleUfsIntid, true);
}
static void marbleUfsInterrupt(void *) {
  if (!(read32(gHost.hc, 0x20) & 1)) {
    ufsInc(Spurious);
    if (ufsInc(SpuriousRun) >= 8) ufsFallback(5);
    return;
  }
  hostWrite(0x20, 1);
  ufsInc(Ack);
  ufsSet(SpuriousRun, 0);
  if (!(__atomic_load_n(&gOutstanding, __ATOMIC_ACQUIRE) & 1u) ||
      (read32(gHost.hc, 0x58) & 1u)) return;
  __atomic_add_fetch(&marble_ufs_irq_stats[Signalled], 1ull, __ATOMIC_RELEASE);
  if (ufsGet(Mode) == 2) thread_wakeup(ufsEvent());
}
static void marbleUfsEnable() {
  if (ufsGet(Mode) || gHostPanic || gHost.poisoned || !gHost.ready || gSlotCount != 1 ||
      gSlotGeom[0].bit != 1 || read32(gHost.hc, 0x58) || read32(gHost.hc, 0x24) ||
      (read32(gHost.hc, 0x20) & kUfsFatalStatus)) { ufsSet(Reason, 1); return; }
  uint32_t cfg = 0;
  const auto rc = armcpu_spi_attach(kMarbleUfsIntid, false, marbleUfsInterrupt, nullptr, &cfg, nullptr);
  if (rc != kIOReturnSuccess) {
    ufsSet(GicConfig, static_cast<uint32_t>(rc));
    ufsSet(Reason, 2);
    return;
  }
  ufsSet(GicConfig, cfg);
  if ((cfg & 6) != 2) { ufsFallback(3); return; }
  hostWrite(0x20, 1);
  uint64_t prior = 0;
  if (!__atomic_compare_exchange_n(&marble_ufs_irq_stats[Mode], &prior, 1ull, false,
                                   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
  hostWrite(0x24, 1); // UTRCE only
  if (!hostInterruptMode() || read32(gHost.hc, 0x24) != 1) {
    hostWrite(0x24, 0);
    ufsFallback(4);
  }
}
static void hostWaitCompletion(unsigned slot, uint32_t seen, uint64_t) {
  if (slot || gHostPanic || ufsGet(Mode) != 2 || !preemption_enabled()) {
    if (ufsGet(Mode) == 2) ufsInc(NoBlock);
    marbleUfsPoll();
    return;
  }
  if (assert_wait_timeout(ufsEvent(), THREAD_UNINT, 1000, NSEC_PER_USEC) != THREAD_WAITING) {
    ufsInc(Refused);
    marbleUfsPoll();
    return;
  }
  // Recheck after installing the wait to cover interrupt-before-registration.
  if (hostCompletionCount(slot) != seen || ufsGet(Mode) != 2) {
    clear_wait(current_thread(), THREAD_AWAKENED);
    ufsInc(Races);
    return;
  }
  ufsInc(Sleeps);
  const auto result = thread_block(THREAD_CONTINUE_NULL);
  if (hostCompletionCount(slot) != seen) {
    ufsInc(Woken);
    ufsSet(MissingRun, 0);
  } else if (result == THREAD_TIMED_OUT) {
    ufsInc(Timeouts);
    if (!(read32(gHost.hc, 0x58) & 1u)) {
      ufsInc(Late);
      if (ufsInc(MissingRun) >= 4) ufsFallback(7);
    }
  }
}
// Root storage can run before ArmCpu registers SPI handlers. Do not wait
// for the GIC on the boot path. Try once from a later serialized completion,
// after clearing gOutstanding, while the sole request slot is still owned.
// Reason 8 is pending, 9 is claimed. Preserve the exact attach error on failure.
static void marbleUfsArm() {
  if (!ufsGet(Mode) && !ufsGet(Reason)) ufsSet(Reason, 8);
}
static bool marbleUfsTryDeferred() {
  if (ufsGet(Reason) != 8 || gHostPanic || !preemption_enabled() ||
      !__atomic_load_n(&armcpu_gic_ready, __ATOMIC_ACQUIRE) ||
      !__atomic_load_n(&armcpu_cpu_init_completed, __ATOMIC_ACQUIRE) ||
      __atomic_load_n(&gOutstanding, __ATOMIC_ACQUIRE)) return false;
  uint64_t prior = 8;
  if (!__atomic_compare_exchange_n(&marble_ufs_irq_stats[Reason], &prior, 9ull, false,
                                   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return false;
  marbleUfsEnable();
  if (ufsGet(Mode) == 1) ufsSet(Reason, 0);
  return true;
}
static void hostWaitDone(uint64_t started) {
  marbleUfsCountDone();
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time() - started, &ns);
  if (ns >= 1000000) ufsInc(Slow);
  if (ns >= 10000000) ufsInc(VerySlow);
  if (ns / 1000 > ufsGet(MaxUs)) ufsSet(MaxUs, ns / 1000);
  if (!ufsGet(Mode)) { (void)marbleUfsTryDeferred(); return; }
  if (ufsGet(Mode) != 1) return;
  const auto n = ufsInc(Observed);
  if (n >= 32 && ufsGet(Signalled) >= 8) {
    uint64_t prior = 1;
    __atomic_compare_exchange_n(&marble_ufs_irq_stats[Mode], &prior, 2ull, false,
                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  } else if (n >= 128) ufsFallback(6);
}
