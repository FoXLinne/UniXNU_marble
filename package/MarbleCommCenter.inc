// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bridge to breezeczz/unixnu-xigua, cba129f. See xigua/UPSTREAM.json.
// Included after bb_queue_tx and bb_push, with all state serialized by bb_lock.
static IOService *bb_pci_control, *bb_baseband_service;
static unsigned bb_pci_bootstage;
static XiguaBasebandControlContext bb_native_control;
extern "C" {
volatile uint32_t native_xigua_control[20];
}
// The stock ABP control service publishes a 32-bit bootstage. Both iOS
// readers consider values below two down; the stock driver uses three for
// its completed transition. Only a verified DMS peer controls this property.
static void bb_xigua_publish_bootstage(unsigned stage)
{
  if (!bb_pci_control || stage == bb_pci_bootstage) return;
  if (bb_pci_control->setProperty("bootstage", stage, 32)) {
    bb_pci_bootstage = stage;
    printf("XIGUA ABP bootstage: stage=%u time_ms=%u\n", stage, bb_now_ms());
  }
}

#include "MarbleAbpOwner.inc"
#include "xigua/CommCenterBootState.inc"
#include "MarblePowerWake.inc"

extern "C" void xigua_baseband_control_context(uint64_t epoch, unsigned admitted, uint64_t deadline_ms)
{
  if (!bb_lock) return;
  IOLockLock(bb_lock);
  bb_native_control={epoch,deadline_ms,admitted};
  const unsigned now=bb_now_ms();
  if (bb_abp_reset.pending && !maCurrent()) maCancel();
  bb_native_power_context_updated(now);
  bb_native_boot_context_updated(now);
  IOLockUnlock(bb_lock);
}

static void marble_control_poll()
{
  // Re-arm the read-only observation window after the upstream query budget.
  // Preserve the transaction counter and client instead of recycling its port.
  if (bb_native_boot.queries>=kNativeBootQueryLimit && !bb_native_boot.pending &&
      bb_now_ms()>=bb_native_boot.next_query) bb_native_boot.queries=0;
  bb_native_power_poll();
  bb_native_boot_poll();
  auto *v=native_xigua_control;
  v[0]=uint32_t(bb_native_control.epoch);
  v[1]=bb_native_control.admitted;
  v[2]=bb_pci_bootstage;
  v[3]=bb_native_boot.queries;
  v[4]=bb_native_boot.known;
  v[5]=bb_native_boot.mode;
  v[6]=bb_native_power_requests;
  v[7]=unsigned(bb_native_power.phase);
  v[8]=bb_native_power_ledger.sets;
  v[9]=bb_native_power_ledger.error;
  v[10]=bb_control.powered;
  v[11]=bb_abp_reset.pending || !xigua_baseband_control_context_ready(bb_native_control,bb_now_ms());
  v[14]=bb_tx_dropped;
  v[15]=bb_tx_peak;
  v[16]=bb_tx_peak_bytes;
  v[17]=bb_qmux.dropped;
  v[18]=bb_tx_control_failed;
  v[19]=bb_qmux.modem_slots;
}
