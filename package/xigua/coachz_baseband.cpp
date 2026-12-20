// SPDX-License-Identifier: BSD-2-Clause
// The cellular bridge: the IOKit side of Apple's PCIe baseband (AppleBaseband, AppleBasebandPCIControl and one
// AppleBasebandPCIInterface per channel, with the user-client classes the sandbox knows them by) over this SoC's modem. ABM and
// BBUpdater talk to these as to an MHI modem; the QMUX channels go to the modem's QMI services over QRTR (coachz_bb_qmux.h), the
// sahara channel is answered by a device end that reads and drops the firmware it is offered (coachz_bb_sahara.h), and the board
// methods are answered by coachz_bb_control.h. Started only with /chosen/coachz-baseband (tools/xnu_screen.py --baseband).
//
// Threads: the Wi-Fi thread owns QRTR (bsd/dev/coachz_wifi.c): it hands modem messages to coachz_baseband_qrtr and sends what
// coachz_baseband_poll gives it. User threads only queue. One lock covers the bridge state and the queues; user memory is copied
// outside it, and asynchronous reads complete on a thread call.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <kern/thread_call.h>
#include <kern/clock.h>

#include "coachz_bb_qmux.h"
#include "coachz_bb_sahara.h"
#include "coachz_bb_control.h"
#include "coachz_bb_channels.h"
#include "coachz_bb_data.h"
#include "coachz_bb_pdp.h"
#include "coachz_bb_esim.h"

#define BB_FRAME_MAX (64u * 1024u)       // one read or write: a QMUX frame, a SAHARA packet or a READ_DATA answer
// Frames waiting for ABM, per channel. At boot the 53 clients' registrations and indications arrive faster than ABM reads; with 64 the
// queue overflowed every boot (5 to 22 frames), a lost VOICE answer made CommCenter reset the baseband (ATCS_TIMEOUT) and lost UIM and
// NAS frames left the SIM and registration state stale until the SIM was reinserted. A dropped frame is a lost answer: keep room.
#define BB_QUEUE 1024u
#define BB_READS 8u                      // asynchronous reads waiting for a frame, per channel
#define BB_TX 64u                        // QMI messages waiting for the Wi-Fi thread
#define BB_SYNC_READ_SECONDS 30u

// Which SAHARA images the device end asks for. SBL1 (Qualcomm image id 0x15) is the first image a boot loader requests; the rest of
// a Mav16 boot (rpm, tz, apps, acdb, mba, qdsp6sw in the bbfw) follow once BBUpdater's log shows how it takes this one.
static const uint32_t bb_sahara_images[] = { 0x26 }; // Mav24 xbl_cfg.elf

namespace {
struct bb_frame { uint32_t len; uint8_t *data; };
struct bb_read { OSAsyncReference64 reference; IOMemoryDescriptor *memory; uint32_t len; void *owner; };
struct bb_channel {
  bb_frame frames[BB_QUEUE];
  uint32_t head, count;
  bb_read reads[BB_READS];
  uint32_t reads_waiting;
  void *owner;
  uint32_t opens, frames_in, frames_out, frames_dropped, bytes_in, bytes_out;
};
struct bb_tx { uint32_t local_port, node, port, len; uint8_t *data; };
}

static IOLock *bb_lock;
static thread_call_t bb_complete_call;
static thread_call_t bb_sahara_start_call;
struct bb_sahara_start_completion {
  OSAsyncReference64 reference;
  uint64_t ready_at;
  uint32_t generation;
  uint32_t direction;
  IOReturn status;
};
static bb_sahara_start_completion bb_sahara_starts[8];
static unsigned bb_sahara_start_count;
static struct cbq_bridge bb_qmux;
static struct cbs_device bb_sahara;
static struct cbc_state bb_control;
// The published service stays attached for the lifetime of the bridge.
static IOService *bb_pci_control;
static unsigned bb_pci_bootstage;
static IOService *bb_baseband_service;

static bb_channel bb_ch[CBH_PUBLISHED];
#include "XiguaBasebandQueueBounds.h"
static bb_tx bb_txq[XBB_TX_LIMIT];
static uint32_t bb_tx_head,bb_tx_count,bb_tx_dropped,bb_tx_bytes,bb_tx_peak,bb_tx_peak_bytes;
static uint32_t bb_tx_invalid,bb_tx_full,bb_tx_byte_refused,bb_tx_alloc_failed,bb_tx_control_failed;
static void bb_pending_add(const bb_tx &entry){
  bb_txq[(bb_tx_head+bb_tx_count++)%XBB_TX_LIMIT]=entry;
  bb_tx_bytes+=entry.len;
  if(bb_tx_count>bb_tx_peak)bb_tx_peak=bb_tx_count;
  if(bb_tx_bytes>bb_tx_peak_bytes)bb_tx_peak_bytes=bb_tx_bytes;
}
static void (*bb_send)(uint32_t local_port, uint32_t node, uint32_t port, const void *message, uint32_t length);
static void (*bb_del_client)(uint32_t local_port);
static int bb_published;
static uint32_t bb_private_seen[64], bb_private_count, bb_ctl_logged;
static uint8_t bb_out[BB_FRAME_MAX];     // answers built under the lock
static struct cbp_client bb_pdp_clients[CBQ_MAX_CLIENTS];
static uint32_t bb_pdp_owners[CBQ_MAX_CLIENTS];
static struct cbd_setup bb_data;         // the data port setup ModemManager runs for IPA (coachz_bb_data.h)
static int bb_data_slot[2] = { -1, -1 }; // the bridge's own DPM and WDA clients
static uint32_t bb_endpoint_fixes, bb_activations;
static uint8_t bb_fix[2048];
static struct cbe bb_esim;
static int bb_esim_slot = -1;
static bb_tx bb_uim_held[BB_TX];
static uint32_t bb_uim_head, bb_uim_count;
static uint8_t bb_uim_cid[BB_TX];
static uint8_t *bb_esim_in, *bb_esim_resp;
#define BB_ESIM_BYTES (1024u * 1024u)

static uint32_t bb_now_ms(void)
{
  uint64_t ticks, ns;
  clock_get_uptime(&ticks);
  absolutetime_to_nanoseconds(ticks, &ns);
  return (uint32_t)(ns / 1000000u);
}

extern "C" {
int coachz_baseband_enabled(void);
void coachz_baseband_configure(void (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), void (*del_client)(uint32_t));
void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port);
void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port);
int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t src_port, const void *body, uint32_t size);
void coachz_baseband_poll(void);
void coachz_baseband_report(unsigned second);
}

// ------------------------------------------------------------------ device tree
static OSData *bb_chosen(const char *path, const char *key)
{
  IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
  if (!entry) return nullptr;
  OSData *value = OSDynamicCast(OSData, entry->getProperty(key));
  if (value) value->retain();
  entry->release();
  return value;
}

extern "C" int coachz_baseband_enabled(void)
{
  static int cached = -1;
  if (cached < 0) {
    OSData *value = bb_chosen("/chosen", "coachz-baseband");
    uint32_t on = 0;
    if (value && value->getLength() == 4) memcpy(&on, value->getBytesNoCopy(), 4);
    OSSafeReleaseNULL(value);
    cached = on != 0;
  }
  return cached;
}

// ------------------------------------------------------------------ queues (bb_lock held)
static void bb_complete(thread_call_param_t, thread_call_param_t);
static void bb_complete_sahara_start(thread_call_param_t, thread_call_param_t);

static void bb_init(void)
{
  if (bb_lock) return;
  bb_lock = IOLockAlloc();
  bb_complete_call = thread_call_allocate(bb_complete, nullptr);
  bb_sahara_start_call = thread_call_allocate(bb_complete_sahara_start, nullptr);
  cbq_init(&bb_qmux);
  bb_esim_in = static_cast<uint8_t *>(IOMallocData(BB_ESIM_BYTES));
  bb_esim_resp = static_cast<uint8_t *>(IOMallocData(BB_ESIM_BYTES));
  cbe_init(&bb_esim, bb_esim_in, bb_esim_in ? BB_ESIM_BYTES : 0,
           bb_esim_resp, bb_esim_resp ? BB_ESIM_BYTES : 0);
  // Read-only eUICC answers (coachz_bb_esim.h): 16 KiB for each of the four entries.
  uint8_t *cache = static_cast<uint8_t *>(IOMallocData(4u * 16384u));
  cbe_set_cache(&bb_esim, cache, cache ? 4u * 16384u : 0);
  cbc_init(&bb_control);
  cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
}

// Probe: QMI header fields of each message (service, type, message, transaction, length, QMI error), never TLV contents, so no APN,
// ICCID, APDU or address reaches the log. UIM, VINYL and WDS print every message; other services the first 6 of a kind, then each
// power of two. A budget keeps the log ring from filling; the periodic report says how many lines it held back.
#define BB_TRACE_KINDS 512u
#define BB_TRACE_BUDGET 6000u
static uint64_t bb_trace_key[BB_TRACE_KINDS];
static uint32_t bb_trace_count[BB_TRACE_KINDS], bb_trace_lines, bb_trace_held;
static void bb_trace(const char *dir, uint32_t channel, uint32_t service, uint32_t cid, const uint8_t *sdu, uint32_t n)
{
  if (!service || n < 7u) return;   // CTL has its own SDU layout and its own lines
  const uint32_t type = sdu[0], txn = cbd_rd16(sdu + 1), message = cbd_rd16(sdu + 3);
  const uint32_t error = type == 2u ? (cbd_sdu_ok(sdu, n) ? cbd_error(sdu, n) : 0xfffeu) : 0u;
  const uint64_t key = 1u + ((uint64_t)((uint32_t)dir[0] << 8 | (uint32_t)dir[4]) << 48 |(uint64_t)service << 40 | (uint64_t)type << 32 |
    (uint64_t)message << 16 | error);
  uint32_t count = 0;
  for (uint32_t i = 0, at = (uint32_t)(key * 0x9e3779b97f4a7c15ull >> 55) % BB_TRACE_KINDS; i < BB_TRACE_KINDS; i++, at = (at + 1) % BB_TRACE_KINDS) {
    if (bb_trace_key[at] != key && bb_trace_key[at]) continue;
    bb_trace_key[at] = key;
    count = ++bb_trace_count[at];
    break;
  }
  const bool always = service == CBE_SVC_UIM || service == CBE_SVC_VINYL || service == CBD_SVC_WDS;
  if (!always && count > 6u && (count & (count - 1u))) return;
  if (bb_trace_lines >= BB_TRACE_BUDGET) { bb_trace_held++; return; }
  bb_trace_lines++;
  printf("COACHZ qmi: %s ch %u svc 0x%x cid %u type %u msg 0x%x txn %u len %u err 0x%x n %u t %u\n",
         dir, channel, service, cid, type, message, txn, n, error, count, bb_now_ms());
}
// A QMUX frame (I/F type 1, length, flags, service, client id, then the SDU).
static void bb_trace_frame(const char *dir, uint32_t channel, const uint8_t *frame, uint32_t len)
{
  if (len >= CBQ_HDR + 7u && frame[0] == 1u) bb_trace(dir, channel, frame[4], frame[5], frame + CBQ_HDR, len - CBQ_HDR);
}

static void bb_enqueue_owned(uint32_t channel,uint8_t *copy,uint32_t len)
{
  bb_channel *c=&bb_ch[channel];
  c->frames[(c->head + c->count++) % BB_QUEUE] = { len, copy };
  c->frames_out++;
  c->bytes_out += len;
  IOLockWakeup(bb_lock, c, false);
  if (c->reads_waiting && bb_complete_call) thread_call_enter(bb_complete_call);
}

static void bb_push(uint32_t channel, const uint8_t *data, uint32_t len)
{
  if (channel == CBH_QMUX1 || channel == CBH_QMUX2) bb_trace_frame("to-host", channel == CBH_QMUX1 ? 1u : 2u, data, len);
  bb_channel *c = &bb_ch[channel];
  uint8_t *copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
  if (!copy || c->count == BB_QUEUE) {
    if (copy) IOFreeData(copy, len);
    // Probe: which answer was lost (header fields only).
    if (c->frames_dropped < 32u)
      printf("COACHZ baseband: dropped frame for ABM on channel %u (%s, %u queued, %u bytes) svc 0x%x type %u msg 0x%x\n", channel,
             copy ? "queue full" : "no memory", c->count, len, len > 4 ? data[4] : 0u, len > CBQ_HDR ? data[CBQ_HDR] : 0u,
             len > CBQ_HDR + 4 ? (uint32_t)(data[CBQ_HDR + 3] | data[CBQ_HDR + 4] << 8) : 0u);
    c->frames_dropped++;
    return;
  }
  memcpy(copy, data, len);
  bb_enqueue_owned(channel,copy,len);
}

static bb_frame bb_pop(uint32_t channel)
{
  bb_channel *c = &bb_ch[channel];
  bb_frame f = { 0, nullptr };
  if (!c->count) return f;
  f = c->frames[c->head];
  c->head = (c->head + 1) % BB_QUEUE;
  c->count--;
  return f;
}

static void bb_flush(uint32_t channel)
{
  for (bb_frame f = bb_pop(channel); f.data; f = bb_pop(channel)) IOFreeData(f.data, f.len);
}

// A QMI message for the modem, sent by the Wi-Fi thread from coachz_baseband_poll.
static bool bb_queue_tx(uint32_t local_port,uint32_t node,uint32_t port,const uint8_t *data,uint32_t len)
{
  const uint32_t slot=local_port-CBQ_PORT_BASE;
  const bool control=slot<CBQ_MAX_CLIENTS&&bb_qmux.client[slot].used&&bb_qmux.client[slot].channel==CBQ_INTERNAL;
  enum XbbTxAdmission allowed=data?xbb_tx_admit(bb_tx_count,bb_tx_bytes,len,control):XbbTxInvalid;
  if(allowed!=XbbTxAccept){
    bb_tx_dropped++;if(control)bb_tx_control_failed++;
    if(allowed==XbbTxFull)bb_tx_full++;else if(allowed==XbbTxBytes)bb_tx_byte_refused++;else bb_tx_invalid++;
    return false;
  }
  uint8_t *copy=static_cast<uint8_t *>(IOMallocData(len));
  if(!copy){bb_tx_dropped++;bb_tx_alloc_failed++;if(control)bb_tx_control_failed++;return false;}
  memcpy(copy,data,len);bb_pending_add({local_port,node,port,len,copy});
  if(control)bb_trace("int-tx",0,bb_qmux.client[slot].service,bb_qmux.client[slot].cid,data,len);
  return true;
}

// BBUEUR13Loader pushes the SBL with SendImage on pbl, frees that transport, opens sahara and waits 40 s for the loaded SBL's HELLO there. So the
// HELLO goes out when sahara opens after a SendImage.
static bool bb_boot_image_sent;

static void bb_sahara_restart(void)
{
  struct cbs_out o;
  bb_flush(CBH_SAHARA);
  cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
  cbs_start(&bb_sahara, &o);
  for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
  printf("COACHZ baseband: sahara hello\n");
}

static void bb_private_note(uint32_t service, uint32_t message)
{
  const uint32_t key = service << 16 | (message & 0xffff);
  for (uint32_t i = 0; i < bb_private_count; i++)
    if (bb_private_seen[i] == key) return;
  if (bb_private_count < 64) bb_private_seen[bb_private_count++] = key;
  printf("COACHZ baseband: private QMI service 0x%x message 0x%x answered not supported\n", service, message);
}

// ------------------------------------------------------------------ data port setup (bb_lock held)
static void bb_data_step(void)
{
  uint8_t sdu[128];
  uint32_t service = 0;
  const uint32_t n = cbd_next(&bb_data, sdu, sizeof sdu, &service);
  if (!n) {
    printf("COACHZ baseband: data port: DPM open %s 0x%x; WDA set data format error 0x%x, link %d, uplink %d, downlink %d (asked %u), %d datagrams, %d bytes\n",
           bb_data.has_dpm ? "error" : "skipped, no service,", bb_data.dpm_error, bb_data.wda_error, (int)bb_data.llp, (int)bb_data.ul_dap,
           (int)bb_data.dl_dap, cbd_daps[bb_data.dap_index], (int)bb_data.dl_datagrams, (int)bb_data.dl_size);
    return;
  }
  int *slot = &bb_data_slot[service == CBD_SVC_DPM ? 0 : 1];
  if (*slot < 0) *slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, service);
  const struct cbq_server *server = cbq_server_find(&bb_qmux, service);
  if (*slot < 0 || !server) {
    printf("COACHZ baseband: data port: no client for service %u\n", service);
    bb_data.step = CBD_DONE;
    return;
  }
  if(!bb_queue_tx(CBQ_PORT_BASE+(uint32_t)*slot,server->node,server->port,sdu,n)){
    if(service==CBD_SVC_DPM)bb_data.dpm_error=0xffffu;else bb_data.wda_error=0xffffu;
    bb_data.get_verified=0;bb_data.step=CBD_DONE;
    printf("XIGUA baseband QMI queue: required data setup enqueue refused service=%u\n",service);
  }
}

static void bb_data_start(void)
{
  if (bb_data.step != CBD_IDLE) return;
  bb_data.has_dpm = cbq_server_find(&bb_qmux, CBD_SVC_DPM) != nullptr;
  bb_data.has_wda = cbq_server_find(&bb_qmux, CBD_SVC_WDA) != nullptr;
  bb_data_step();
}

// WDS is still entirely owned by CommCenter. Observe only wire lifecycle facts, never credentials or addresses.
static void bb_pdp_note(uint32_t local_port, uint32_t cid, uint32_t channel, const uint8_t *sdu, uint32_t n)
{
  const uint32_t slot = local_port - CBQ_PORT_BASE;
  if (slot >= CBQ_MAX_CLIENTS || !cbd_sdu_ok(sdu, n)) return;
  const uint32_t owner = 1u + cid + (channel << 8);
  if (bb_pdp_owners[slot] != owner) {
    bzero(&bb_pdp_clients[slot], sizeof bb_pdp_clients[slot]);
    bb_pdp_clients[slot].family = 4; // WDS default family, overridden by Set IP Family or Start Network
    bb_pdp_owners[slot] = owner;
  }
  cbp_client &c = bb_pdp_clients[slot];
  if (cbp_observe(&c, sdu, n)) {
    const uint16_t msg = cbd_rd16(sdu + 3);
    printf("COACHZ pdp: WDS type %u message 0x%x txn %u mux %u family %u active %u error %u address-fields %u\n",
      sdu[0], msg, cbd_rd16(sdu + 1), c.mux, c.family, c.active,
      sdu[0] == 2 ? cbd_error(sdu, n) : 0, c.settings);
    if (sdu[0] == 0u && msg == 0x0020u) {
      uint32_t plen = 0, alen = 0;
      const uint8_t *prof = cbd_find(sdu, n, 0x31u, &plen);
      const uint8_t *apn = cbd_find(sdu, n, 0x14u, &alen);
      char apn_buf[48] = "-";
      if (apn && alen) {
        const uint32_t copy = alen < sizeof(apn_buf) - 1u ? alen : sizeof(apn_buf) - 1u;
        for (uint32_t k = 0; k < copy; ++k) apn_buf[k] = (apn[k] >= 0x20 && apn[k] < 0x7f) ? static_cast<char>(apn[k]) : '?';
        apn_buf[copy] = '\0';
      }
      printf("XIGUA WDS start: cid=%u mux=%u fam=%u prof=%u apn_len=%u apn=%s time_ms=%u\n",
             cid, c.mux, c.family, (prof && plen >= 1u) ? prof[0] : 0u, alen, apn_buf, bb_now_ms());
    }
  }
}

static void bb_sim_request(const struct cbq_result &r, const uint8_t *sdu);

// A request for the modem, with the data port named as this modem has it.
#include "CommCenterWireObservation.inc"
#include "CommCenterSimAlias.inc"
#define XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING 1
#include "CommCenterSignalBinding.inc"
static uint8_t bb_iccid[2][CBD_ICCID_BYTES], bb_imsi[2][CBD_IMSI_BYTES];
static uint8_t bb_iccid_known[2], bb_imsi_known[2], bb_sim_present[2], bb_sim_known, bb_sim_hotplug_activation;
static uint8_t bb_slot_prov_ready[2];
static uint32_t bb_iccid_time[2];
static void bb_activation_on_slot_registered(unsigned sub);
static void bb_activation_prov_poll(uint32_t now);
static uint8_t bb_act_known, bb_act_channel, bb_act_cid;
#include "CommCenterVirtualReset.inc"
#include "CommCenterCarrierTransfer.inc"
#include "CommCenterWdsBinding.inc"
#include "CommCenterDsdBinding.inc"
#define XIGUA_COMMCENTER_EMBEDDED_BEARER 1
#define XIGUA_COMMCENTER_NR_TRIAL 1
#include "CommCenterDdsSelection.inc"
#include "CommCenterNrTrial.inc"
#include "CommCenterEmbeddedBearer.inc"
#include "CommCenterAttachProfile.inc"
#include "CommCenterNasState.inc"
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

#include "CommCenterAbpReset.inc"
#include "CommCenterBootState.inc"
#include "CommCenterPowerWake.inc"
#include "CommCenterWmsSubscription.inc"

static __attribute__((minsize)) void bb_dsd_wds_alias_reply(const cbq_result &r, uint8_t *sdu, uint32_t bytes)
{
  if (!bb_xigua_alias_allowed() || bytes < 7 || !cbd_sdu_ok(sdu, bytes)) return;
  const uint16_t msg = cbd_rd16(sdu + 3);
  uint8_t target_tlv = 0;
  if (r.service == QM_DSD_SERVICE) {
    if (sdu[0] == 2 && (msg == QmDsdGetBinding || msg == QmDsdCurrent) && !cbd_error(sdu, bytes))
      target_tlv = 0x10;
    else if (sdu[0] == 4 && (msg == QmDsdCurrent || msg == 0x50u || msg == 0x51u))
      target_tlv = 0x01;
    else if (sdu[0] == 4 && msg != 0x26u) {
      static unsigned ind_obs;
      if (ind_obs++ < 16)
        printf("XIGUA baseband DSD ind observed: cid=%u msg=%x bytes=%u\n", r.cid, msg, bytes);
      return;
    }
  } else if (r.service == CBD_SVC_WDS && sdu[0] == 2 && msg == QmWdsGetSubscription && !cbd_error(sdu, bytes)) {
    target_tlv = 0x10;
  }
  if (!target_tlv) return;
  for (uint32_t at = 7; bytes - at >= 3;) {
    const uint8_t type = sdu[at];
    const uint16_t len = cbd_rd16(sdu + at + 1);
    at += 3;
    if (len > bytes - at) return;
    if (type == target_tlv && len == 4) {
      const uint32_t phys = cbd_rd32(sdu + at);
      if (phys == 1u || phys == 2u) {
        const uint32_t logi = 3u - phys;
        sdu[at] = (uint8_t)logi;
        sdu[at + 1] = sdu[at + 2] = sdu[at + 3] = 0;
        static unsigned rep_obs;
        if (rep_obs++ < 16)
          printf("XIGUA baseband %s reply alias: type=%u msg=%x physical=%u logical=%u\n",
                 r.service == QM_DSD_SERVICE ? "DSD" : "WDS", sdu[0], msg, phys, logi);
      }
      return;
    }
    at += len;
  }
}
#include "CommCenterTelephonyReference.inc"

static void bb_xigua_dms_mode_event(const cbq_result &r, const uint8_t *sdu, uint32_t size)
{
  if (r.service != 2 || size < 7 || cbd_rd16(sdu + 5) != size - 7 || !cbd_sdu_ok(sdu, size)) return;
  constexpr unsigned kDmsModeEvent = 1;
  constexpr unsigned kDmsGetMode = 0x2d;
  const unsigned message = cbd_rd16(sdu + 3);
  const bool event = sdu[0] == 4 && message == kDmsModeEvent;
  if (!event) {
    if (sdu[0] != 2 || message != kDmsGetMode) return;
    uint32_t result_size = 0;
    const auto *result = cbd_find(sdu, size, 2, &result_size);
    if (!result || result_size != 4 || cbd_rd32(result)) return;
  }
  uint32_t bytes = 0;
  const auto *mode = cbd_find(sdu, size, event ? 0x14 : 1, &bytes);
  if (!mode || bytes != 1 || (*mode > 7 && *mode != 0xff)) return;
  // RF mode events do not determine whether the firmware/control plane is booted.
  bb_native_boot_mode_event(*mode);
  static unsigned reports;
  if (event && reports < 32 && bb_xigua_nas_trace_enabled()) {
    ++reports;
    printf("XIGUA DMS mode event: ch=%u cid=%u mode=%u time_ms=%u\n", r.channel, r.cid, *mode, bb_now_ms());
  }
}

static void bb_to_modem(const struct cbq_result &r, const uint8_t *sdu)
{
  bb_xigua_wire_request(r.service,sdu,r.len);
  bb_dms_track_bind(r, sdu);
  if (bb_native_power_block_radio_request(r,sdu)) return;
  bb_uim_recovery_request(r, sdu);
  bb_dds_host_request(r,sdu);
  if (bb_abp_dms_reset(r,sdu)) return;
  if (r.service == kPdcService &&
      bb_carrier_refresh(r.channel ? CBH_QMUX2 : CBH_QMUX1,r,sdu,true)) return;
  if (!bb_embedded_selected() && bb_virtual_reset(r,sdu)) {
    bb_carrier_reset();
    return;
  }
  const bool board_allowed = cbd_board_request_allowed(r.service,sdu,r.len);
  if (board_allowed && bb_attach_answer(r,sdu)) return;
  if (!board_allowed && cbd_format_ready(&bb_data) && r.len >= 7 && sdu[0] == 0 && cbd_sdu_ok(sdu, r.len)) {
    const uint32_t msg = cbd_rd16(sdu + 3);
    if ((r.service == CBD_SVC_WDA && msg == CBD_WDA_SET_DATA_FORMAT) ||
        (r.service == CBD_SVC_DPM && (msg == CBD_DPM_OPEN_PORT || msg == 0x21u))) {
      uint8_t tlvs[64];
      uint32_t w = 0;
      if (r.service == CBD_SVC_WDA) {
        uint32_t len = 0;
        const uint8_t *qos = cbd_find(sdu, r.len, 0x10, &len);
        const uint8_t qv = (qos && len == 1u) ? qos[0] : 0u;
        w += cbd_tlv(tlvs + w, sizeof tlvs - w, 0x10, &qv, 1u);
        static const uint8_t kTypes[5] = {0x11, 0x12, 0x13, 0x15, 0x16};
        const uint32_t kDefaults[5] = {CBD_LLP_RAW_IP, bb_data.ul_dap, bb_data.dl_dap,
                                       bb_data.dl_datagrams, bb_data.dl_size};
        for (unsigned i = 0; i < 5u; ++i) {
          const uint32_t v = cbd_u32(sdu, r.len, kTypes[i]);
          w += cbd_tlv_u32(tlvs + w, sizeof tlvs - w, kTypes[i], v != 0xffffffffu ? v : kDefaults[i]);
        }
      }
      const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, 0, tlvs, w, bb_out, sizeof bb_out);
      if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
      static unsigned acked;
      if (acked++ < 8) printf("XIGUA baseband: data port format acked service=%u message=%x\n", r.service, msg);
      return;
    }
  }
  if (!board_allowed||!bb_embedded_host_allowed(r.service,sdu,r.len)) {
    const uint32_t n=cbq_private_answer(sdu,r.service,r.cid,CBQ_ERR_NOT_SUPPORTED,nullptr,0,bb_out,sizeof bb_out);
    if (n) bb_push(r.channel?CBH_QMUX2:CBH_QMUX1,bb_out,n);
    static unsigned refused;
    if (refused++<8) printf("XIGUA baseband: board owner refused service=%u message=%x\n",r.service,cbd_rd16(sdu+3));
    return;
  }
  // iOS 27 CommCenter adds NAS requests that the iOS 16 release never sent. The stock MPSS accepts
  // message 0x99 as one of its own, and its NAS task stops answering every later request.
  if (r.service==3 && r.len>=7 && sdu[0]==0) {
    const uint32_t message=cbd_rd16(sdu+3);
    // The D94AP stack uses these exact extension-only SET forms. The shared
    // mode, domain and roaming requests remain owned by the modem.
    const bool vendor_hint = message == 0x33 &&
      ((r.len == 11 && (sdu[7] == 0xa7 || sdu[7] == 0xa8 || sdu[7] == 0x34)) ||
       (r.len == 18 && sdu[7] == 0x2e && cbd_rd16(sdu + 8) == 4 && sdu[14] == 0xa4) ||
       (r.len == 23 && sdu[7] == 0xa5 && cbd_rd16(sdu + 8) == 1 && sdu[11] == 0xa4 &&
        cbd_rd16(sdu + 12) == 1 && sdu[15] == 0xa6 && cbd_rd16(sdu + 16) == 5));
    // These Apple NAS extensions have no request or response entries in the
    // SM8550 NAS IDL. Complete each stock transaction with Not Supported before
    // handing it to QRTR. The QMI numbers are scoped to NAS.
    const bool apple_extension = message == 0x5556 || message == 0x5557 ||
                                 message == 0x5562 || message == 0x5569 ||
                                 (r.len == 7 && !cbd_rd16(sdu + 5) &&
                                  (message == 0x0073 || message == 0x0110));
    if (message == 0x99 || vendor_hint || apple_extension) {
      const bool already_supported = vendor_hint && r.len == 11 && sdu[7] == 0xa8;
      const uint32_t n=cbq_private_answer(sdu,r.service,r.cid,already_supported?0:CBQ_ERR_NOT_SUPPORTED,nullptr,0,bb_out,sizeof bb_out);
      if (n) bb_push(r.channel?CBH_QMUX2:CBH_QMUX1,bb_out,n);
      static unsigned kept;
      if (kept++<16) printf("XIGUA baseband: iOS 27 NAS request kept from MPSS message=%x bytes=%u\n",message,r.len);
      return;
    }
  }
  if (bb_wms_route_bind(r,sdu)||bb_dds_alias_switch(r,sdu)||bb_dsd_request(r,sdu)||bb_wds_bind_request(r,sdu)) return;
  if (r.service == CBD_SVC_WDS) bb_pdp_note(r.local_port, r.cid, r.channel, sdu, r.len);
  bb_sim_request(r, sdu);
  if (r.service == CBE_SVC_UIM && bb_esim.route_failed) {
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_INTERNAL, nullptr, 0, bb_out, sizeof bb_out);
    if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
    return;
  }
  if (r.service == CBE_SVC_UIM && bb_esim_in && bb_esim_resp &&
      (bb_esim.freeze || (!bb_esim.slots.known && r.len >= 7 && cbd_rd16(sdu + 3) == CBE_UIM_GET_CARD_STATUS))) {
    uint8_t *copy = bb_uim_count < BB_TX ? static_cast<uint8_t *>(IOMallocData(r.len)) : nullptr;
    if (copy) {
      memcpy(copy, sdu, r.len);
      const uint32_t slot = (bb_uim_head + bb_uim_count++) % BB_TX;
      bb_uim_held[slot] = { r.local_port, r.node, r.port, r.len, copy };
      bb_uim_cid[slot] = r.cid;
    } else {
      const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_DEVICE_IN_USE, nullptr, 0, bb_out, sizeof bb_out);
      if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
    }
    return;
  }
  bb_nas_state_request(r,sdu);
  if (bb_nas_relay_request(r,sdu)) return;
  if (bb_nas_answer_signal(r,sdu) || bb_nas_proxy_signal_subscription(r,sdu)) return;
  struct cbq_result wire = r;
  if (bb_nas_handle_register(wire, sdu, wire.len)) return;
  if (bb_signal_request(wire,sdu)) return;
  const auto *original = sdu;
  sdu=bb_xigua_request_alias(wire.service,sdu,wire.len);
  bb_xigua_uim_file_request(wire,original,sdu);
  bb_nas_state_binding(wire,sdu);
  if (wire.service == 5 && wire.len >= 7 &&
      wire.len + 4 <= sizeof bb_fix && sdu[0] == 0 && cbd_rd16(sdu + 3) == 0x20u) {
    const unsigned wslot = wire.local_port - CBQ_PORT_BASE;
    const unsigned wsub = wslot < XIGUA_BB_QRTR_LIFETIME_PORTS && bb_wms_client_sub[wslot] == 1 ? 1u : 0u;
    uint32_t wms_len = 0;
    if (bb_nas_nr_ps_promoted[wsub] && !cbd_find(sdu, wire.len, 0x13u, &wms_len)) {
      memcpy(bb_fix, sdu, wire.len);
      static const uint8_t kSmsIms[4] = { 0x13, 1, 0, 1 };
      memcpy(bb_fix + wire.len, kSmsIms, 4);
      wire.len += 4;
      cbq_wr16(bb_fix + 5, wire.len - 7);
      sdu = bb_fix;
    }
  }
  const struct cbd_fix f = cbd_endpoint_fix(wire.service, sdu, wire.len, bb_fix, sizeof bb_fix);
  if (!f.len) {
    if (bb_queue_tx(wire.local_port, wire.node, wire.port, sdu, wire.len)) {
      bb_voice_bind_sent(wire, original, sdu);
      bb_attach_record_request(wire, sdu);
    }
    return;
  }
  if (bb_endpoint_fixes++ < 8)
    printf("COACHZ baseband: data port: service %u message 0x%x endpoint %u/%u %s %u/%u\n", r.service, (uint32_t)(sdu[3] | sdu[4] << 8),
           f.before_type, f.before_interface, f.inserted ? "added as" : "now", CBD_EP_EMBEDDED, CBD_EP_INTERFACE);
  bb_queue_tx(r.local_port, r.node, r.port, bb_fix, f.len);
}

// eSIM control runs on the same QRTR owner as the other QMI traffic (bb_lock held).
// Only explicit VINYL commands may switch slots or send an APDU. Idle discovery reads slot status.
static void bb_esim_step(void)
{
  if (!bb_esim_in || !bb_esim_resp) return;
  const struct cbq_server *server = cbq_server_find(&bb_qmux, CBE_SVC_UIM);
  if (!server) return;
  if (bb_esim_slot < 0) bb_esim_slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, CBE_SVC_UIM);
  if (bb_esim_slot < 0) return;
  const uint32_t now = bb_now_ms();
  while (!bb_esim.freeze && !bb_esim.route_failed && (bb_esim.slots.known || (bb_esim.step == CBE_S_IDLE && bb_esim.txn)) &&
         bb_uim_count) {
    bb_tx &held = bb_uim_held[bb_uim_head];
    const uint32_t index = held.local_port - CBQ_PORT_BASE;
    if (index < CBQ_MAX_CLIENTS && bb_qmux.client[index].used && bb_qmux.client[index].service == CBE_SVC_UIM &&
        bb_qmux.client[index].cid == bb_uim_cid[bb_uim_head]) {
      if(xbb_tx_admit(bb_tx_count,bb_tx_bytes,held.len,0)!=XbbTxAccept)break;
      bb_pending_add(held);
    } else IOFreeData(held.data, held.len);
    bb_uim_head = (bb_uim_head + 1) % BB_TX; bb_uim_count--;
  }
  for (uint32_t i = 0; i < CBE_JOBS; i++) {
    struct cbe_job *j = &bb_esim.job[i];
    if (j->state && cbq_client_find(&bb_qmux, j->channel, CBE_SVC_VINYL, j->cid) < 0) {
      if ((int)i == bb_esim.active) cbe_finish(&bb_esim, 1, CBE_R_INACTIVE, 0, now);
      else j->state = CBE_J_FREE;
    }
  }
  if (bb_esim.session && bb_esim.active < 0 &&
      cbq_client_find(&bb_qmux, bb_esim.session_channel, CBE_SVC_VINYL, bb_esim.session_cid) < 0)
    cbe_session_release(&bb_esim, now, 2);
  cbe_tick(&bb_esim, now);
  if (bb_esim.req_len) {
    const uint32_t queued = bb_tx_count;
    bb_queue_tx(CBQ_PORT_BASE + (uint32_t)bb_esim_slot, server->node, server->port, bb_esim.req, bb_esim.req_len);
    if (bb_tx_count != queued) bb_esim.req_len = 0;
  }
  for (uint32_t i = 0; i < 4 && bb_esim.done_pending; i++) {
    const struct cbe_job *done = &bb_esim.done;
    if (cbq_client_find(&bb_qmux, done->channel, CBE_SVC_VINYL, done->cid) < 0) {
      if (bb_esim.step == CBE_S_IDLE) bb_esim.done_pending = 0;
      break;
    }
    const uint32_t channel = done->channel ? CBH_QMUX2 : CBH_QMUX1;
    if (bb_ch[channel].count == BB_QUEUE) break;
    const uint32_t chunk = bb_esim.done_chunk, pending = bb_esim.done_pending, queued = bb_ch[channel].count;
    uint8_t qmux = 0;
    const uint32_t n = cbe_output(&bb_esim, &qmux, bb_out, sizeof bb_out);
    if (!n) break;
    bb_push(channel, bb_out, n);
    if (bb_ch[channel].count == queued) { bb_esim.done_chunk = chunk; bb_esim.done_pending = (uint8_t)pending; break; }
  }
  struct cbe_event event;
  while (cbe_take_event(&bb_esim, &event))
    printf("COACHZ baseband: esim event %u a%u b%u c%u d%u e%u\n", event.kind, event.a, event.b, event.c, event.d, event.e);
}

// The activation indication (coachz_bb_data.h) to the BSP client that registered, with slot 1 & slot 2 ICCID/IMSI.
// When include_sim_identity is false, emit only the base activation + DSDS capability TLVs (no 0x4f/0x50/0x51/ICCID/IMSI)
// so CommCenter transitions isBasebandActivated() to true first before receiving 0 -> kProvisioned per-slot transitions.
static void bb_activation_indicate(bool include_sim_identity = true)
{
  if (!bb_act_known) return;
  uint8_t tlvs[CBD_ACTIVATION_DUAL_TLVS + 2 * (3 + 4)];
  const uint8_t p0 = !include_sim_identity ? 0u :
      (bb_sim_known ? bb_sim_present[0] : (bb_esim.slots.known ? bb_esim.slots.present[0] : (bb_iccid_known[0] ? 1u : 0u)));
  const uint8_t p1 = !include_sim_identity ? 0u :
      (bb_sim_known ? bb_sim_present[1] : (bb_esim.slots.known ? bb_esim.slots.present[1] : (bb_iccid_known[1] ? 1u : 0u)));
  const uint8_t emb0 = bb_esim.caps[0] != 0u ? 1u : 0u;
  const uint8_t emb1 = bb_esim.caps[1] != 0u ? 1u : 0u;
  const bool s0_ok = include_sim_identity && bb_iccid_known[0] && bb_slot_prov_ready[0];
  const bool s1_ok = include_sim_identity && bb_iccid_known[1] && bb_slot_prov_ready[1];
  uint32_t t = cbd_activation_state_dual(tlvs, sizeof tlvs,
      p0, s0_ok ? bb_iccid[0] : nullptr,
          (s0_ok && bb_imsi_known[0]) ? bb_imsi[0] : nullptr,
      p1, s1_ok ? bb_iccid[1] : nullptr,
          (s1_ok && bb_imsi_known[1]) ? bb_imsi[1] : nullptr,
      emb0, emb1);
  t += bb_carrier_activation_versions(tlvs + t, sizeof tlvs - t);
  const uint32_t n = cbq_private_indication(CBD_BSP_ACTIVATION_REGISTER, CBD_SVC_BSP, bb_act_cid, tlvs, t, bb_out, sizeof bb_out);
  if (n) bb_push(bb_act_channel, bb_out, n);
}

static void bb_activation_on_slot_registered(unsigned sub)
{
  if (sub >= 2 || bb_slot_prov_ready[sub] || !bb_iccid_known[sub]) return;
  bb_slot_prov_ready[sub] = 1;
  printf("COACHZ baseband: slot %u registered PLMN, releasing deferred activation provisioning (time_ms=%u)\n",
         sub + 1u, bb_now_ms());
  bb_activation_indicate(true);
}

static void bb_activation_prov_poll(uint32_t now)
{
  bool release = false;
  for (unsigned s = 0; s < 2; ++s) {
    if (!bb_iccid_known[s] || bb_slot_prov_ready[s]) continue;
    if (bb_nas_slot_registered(s) || (bb_iccid_time[s] && now - bb_iccid_time[s] >= 4000u)) {
      bb_slot_prov_ready[s] = 1;
      printf("COACHZ baseband: slot %u activation provisioning released (registered=%u elapsed=%u)\n",
             s + 1u, bb_nas_slot_registered(s) ? 1u : 0u, bb_iccid_time[s] ? now - bb_iccid_time[s] : 0u);
      release = true;
    }
  }
  if (release) bb_activation_indicate(true);
}

// Observe physical card presence from UIM Get Card Status (0x2f) / Card Status Change (0x32).
// Feed dual-slot UIM GW reprovisioning recovery, and clear removed SIMs cleanly on hot-unplug.
static void bb_uim_card_observe(uint32_t service, const uint8_t *sdu, uint32_t n)
{
  if (service != CBE_SVC_UIM || !sdu || n < 7u || !cbd_sdu_ok(sdu, n)) return;
  const uint16_t msg = cbd_rd16(sdu + 3);
  const bool is_get = sdu[0] == 2u && msg == CBE_UIM_GET_CARD_STATUS && !cbd_error(sdu, n);
  const bool is_ind = sdu[0] == 4u && msg == CBE_UIM_CARD_STATUS_CHANGE;
  if (!is_get && !is_ind) return;
  bb_uim_recovery_card(sdu, n);
  uint8_t states[2] = {};
  unsigned slots = 0;
  if (!bb_uim_extract_card_states(sdu, n, states, &slots)) return;
  bool any_changed = false;
  for (unsigned s = 0; s < 2; ++s) {
    const uint8_t now_present = (s < slots && states[s] == 1u) ? 1u : 0u;
    if (bb_sim_known && bb_sim_present[s] != now_present) {
      any_changed = true;
      printf("XIGUA baseband SIM hotplug: slot=%u present=%u->%u\n", s + 1u, bb_sim_present[s], now_present);
      if (!now_present) {
        bb_iccid_known[s] = 0;
        bb_imsi_known[s] = 0;
        bb_slot_prov_ready[s] = 0;
        bb_iccid_time[s] = 0;
        bb_nas_nr_ps_promoted[s] = 0;
        bb_carrier_clear_slot(s);
        bb_sim_hotplug_activation = 1;
      }
    }
    bb_sim_present[s] = now_present;
  }
  bb_sim_known = 1;
  if (any_changed && bb_esim.slots.known && !bb_esim.freeze &&
      bb_esim.step == CBE_S_IDLE && bb_esim.active < 0) {
    bb_esim.slots.known = 0;
  }
}

static void bb_uim_hotplug_notify(void)
{
  if (!bb_sim_hotplug_activation) return;
  bb_sim_hotplug_activation = 0;
  bb_activation_indicate();
}

// CommCenter's own EF_ICCID and EF_IMSI reads: client, transaction, file and slot (0 or 1). Never logged.
struct bb_sim_read { uint8_t used, channel, cid, sim_slot; uint16_t txn, file; };
static bb_sim_read bb_sim_reads[16];
static uint32_t bb_sim_next;
static void bb_sim_request(const struct cbq_result &r, const uint8_t *sdu)
{
  if (r.service != CBD_SVC_UIM) return;
  const uint32_t file = cbd_uim_read_file(sdu, r.len);
  if (file != CBD_EF_ICCID && file != CBD_EF_IMSI) return;
  const int slot = cbd_uim_read_slot(sdu, r.len);
  const uint8_t sim_slot = slot == 1 ? 1u : 0u;
  bb_sim_reads[bb_sim_next++ % 16] = { 1, r.channel, r.cid, sim_slot, cbd_rd16(sdu + 1), (uint16_t)file };
}
static void bb_sim_answer(const struct cbq_result &r, const uint8_t *sdu, uint32_t n)
{
  if (r.service != CBD_SVC_UIM || n < 7u || sdu[0] != 2u || cbd_rd16(sdu + 3) != CBD_UIM_READ_TRANSPARENT) return;
  for (auto &q : bb_sim_reads) {
    if (!q.used || q.channel != r.channel || q.cid != r.cid || q.txn != cbd_rd16(sdu + 1)) continue;
    q.used = 0;
    const unsigned s = q.sim_slot < 2 ? q.sim_slot : 0u;
    uint8_t ef[16], value[CBD_ICCID_BYTES];
    const uint32_t len = cbd_uim_read_content(sdu, n, ef, sizeof ef);
    const bool iccid = q.file == CBD_EF_ICCID;
    if (iccid ? !cbd_iccid_from_ef(ef, len, value) : !cbd_imsi_from_ef(ef, len, value)) return;
    uint8_t *have = iccid ? bb_iccid[s] : bb_imsi[s];
    uint8_t *known = iccid ? &bb_iccid_known[s] : &bb_imsi_known[s];
    const uint32_t size = iccid ? CBD_ICCID_BYTES : CBD_IMSI_BYTES;
    if (*known && !memcmp(value, have, size)) return;
    memcpy(have, value, size); *known = 1;
    if (iccid) {
      bb_iccid_time[s] = bb_now_ms();
      if (bb_nas_slot_registered(s)) bb_slot_prov_ready[s] = 1;
    }
    printf("COACHZ baseband: slot %u %s read from the card, activation indication %s\n", s + 1u,
           iccid ? "ICCID" : "IMSI",
           !bb_act_known ? "waits for registration" :
           (bb_slot_prov_ready[s] ? "sent again with it" : "deferred until PLMN registered"));
    if (bb_slot_prov_ready[s]) bb_activation_indicate();
    return;
  }
}

// A private request the bridge answers itself: 1 when it did.
#include "CommCenterChipInformation.h"
static int bb_private_answer(uint32_t channel, const struct cbq_result &r, const uint8_t *sdu)
{
  if (bb_carrier_transfer(channel,r,sdu)) return 1;
  if (r.service == CBD_SVC_BSP &&
      bb_carrier_set_policy(channel,r,sdu,true)) return 1;
  const uint32_t chip_answer=xigua_bsp_chip_answer(&r,sdu,bb_out,sizeof bb_out);
  if (chip_answer) {
    bb_push(channel,bb_out,chip_answer);
    static unsigned reported;
    if (reported++<8) printf("XIGUA baseband BSP chip information served from virtual boot identity\n");
    return 1;
  }
  const uint32_t message = (uint32_t)(sdu[3] | sdu[4] << 8);
  if (r.service == CBE_SVC_VINYL) {
    const uint32_t n = bb_esim_in && bb_esim_resp ?
      cbe_host(&bb_esim, r.channel, r.cid, sdu, r.len, bb_out, sizeof bb_out, bb_now_ms()) :
      cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_NO_MEMORY, nullptr, 0, bb_out, sizeof bb_out);
    if (!n) return 0;
    if (n != CBE_DEFERRED) bb_push(channel, bb_out, n);
    return 1;
  }
  const bool mfse_sync = r.service == 0x2cu && message == 0x0020u;
  if (mfse_sync || (r.service == 0x2cu && message == 0x0800u) ||
      (r.service == CBD_SVC_BSP && message == CBD_BSP_ACTIVATION_REGISTER)) {
    static const uint8_t kNoSync[7] = { 0x11, 4, 0, 0x1f, 0, 0, 0 };
    const uint32_t n = cbq_private_answer(sdu, r.service, r.cid, mfse_sync ? 0x1fu : 0u,
                                          mfse_sync ? kNoSync : nullptr, mfse_sync ? 7u : 0u,
                                          bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    if (r.service == CBD_SVC_BSP) {
      bb_act_known = 1; bb_act_channel = (uint8_t)channel; bb_act_cid = r.cid;
      /* Always send base activation (0x01=0 + DSDS/NR/accepted/embedded, no 0x4f/0x50/0x51)
       * first so CommCenter marks baseband activated with slot provisioned == kUnknown, then
       * follow with per-slot 0x4f/0x50/0x51 once ICCIDs are known (immediately on reconnect). */
      bb_activation_indicate(false);
      if ((bb_iccid_known[0] && bb_slot_prov_ready[0]) || (bb_iccid_known[1] && bb_slot_prov_ready[1]))
        bb_activation_indicate(true);
      if (bb_activations++ < 4)
        printf("COACHZ baseband: activation register answered, state activated, slot1=%u/%u slot2=%u/%u\n",
               bb_iccid_known[0], bb_imsi_known[0], bb_iccid_known[1], bb_imsi_known[1]);
    }
    return 1;
  }
  return 0;
}

// One write from ABM on a channel, after its bytes were copied in.
static void bb_host_write(uint32_t channel, const uint8_t *data, uint32_t len)
{
  bb_channel *c = &bb_ch[channel];
  c->frames_in++;
  c->bytes_in += len;
  if (channel == CBH_SAHARA) {
    const enum cbs_state before = bb_sahara.state;
    for (uint32_t at = 0; at < len && bb_sahara.state != CBS_FAILED;) {
      struct cbs_out o;
      const uint32_t used = cbs_receive(&bb_sahara, data + at, len - at, &o);
      for (uint32_t i = 0; i < o.count; i++) bb_push(CBH_SAHARA, o.data[i], o.len[i]);
      if (!used) break;
      at += used;
    }
    if (bb_sahara.state != before && bb_sahara.state == CBS_COMMAND)
      printf("COACHZ baseband: sahara command mode\n");
    if (bb_sahara.state != before && (bb_sahara.state == CBS_FINISHED || bb_sahara.state == CBS_FAILED || bb_sahara.state == CBS_WAIT_DONE))
      printf("COACHZ baseband: sahara %s, image %u of %u (id 0x%x), host mode %u status %u, last command %u, %u requests, %llu bytes\n",
             bb_sahara.state == CBS_FINISHED ? "finished" : bb_sahara.state == CBS_FAILED ? "failed" : "image read",
             bb_sahara.image_index + 1, bb_sahara.image_count, bb_sahara.images[bb_sahara.image_index], bb_sahara.host_mode,
             bb_sahara.host_status, bb_sahara.last_command, bb_sahara.requests, bb_sahara.bytes);
    return;
  }
  if (channel != CBH_QMUX1 && channel != CBH_QMUX2) return;   // counted above, nothing behind it yet
  const uint32_t qmux = channel == CBH_QMUX1 ? 0 : 1;
  bb_trace_frame("host", qmux + 1u, data, len);
  const struct cbq_result r = cbq_from_host(&bb_qmux, qmux, data, len, bb_out, sizeof bb_out);
  switch (r.kind) {
  case CBQ_TO_HOST:
    bb_push(channel, bb_out, r.len);
    // The first WDS client ABM takes: set the data port up as ModemManager does before its first bind.
    if (r.service == CBD_SVC_WDS && r.local_port && cbq_rd16(data + CBQ_HDR + 2) == CBQ_CTL_GET_CLIENT_ID) bb_data_start();
    if (bb_qmux.ctl_other != bb_ctl_logged) {
      bb_ctl_logged = bb_qmux.ctl_other;
      printf("COACHZ baseband: CTL message 0x%x accepted without action\n", (uint32_t)(data[CBQ_HDR + 2] | data[CBQ_HDR + 3] << 8));
    }
    break;
  case CBQ_TO_MODEM:
    bb_to_modem(r, data + CBQ_HDR);
    break;
  case CBQ_PRIVATE: {
    const uint8_t *sdu = data + CBQ_HDR;
    bb_xigua_bsp_file(r,sdu);
    if (bb_private_answer(channel, r, sdu)) break;
    bb_private_note(r.service, (uint32_t)(sdu[3] | sdu[4] << 8));
    const uint32_t n = cbq_private_unsupported(sdu, r.service, r.cid, bb_out, sizeof bb_out);
    if (n) bb_push(channel, bb_out, n);
    break;
  }
  case CBQ_DROP:
    break;
  }
}

// ------------------------------------------------------------------ asynchronous completions
// IOUserClient::sendAsyncResult64 is a protected static; this never-instantiated subclass only forwards to it.
class CoachzBasebandAsync : public IOUserClient {
public:
  static IOReturn send(OSAsyncReference64 reference, IOReturn result, io_user_reference_t *args, UInt32 count)
  {
    return sendAsyncResult64(reference, result, args, count);
  }
};

// The stock channel start owns an async completion. Finish after leaving the user-client method.
static void bb_complete_sahara_start(thread_call_param_t, thread_call_param_t)
{
  for (;;) {
    IOLockLock(bb_lock);
    if (!bb_sahara_start_count) {
      IOLockUnlock(bb_lock);
      return;
    }
    const uint64_t deadline = bb_sahara_starts[0].ready_at;
    uint64_t now;
    clock_get_uptime(&now);
    if (now < deadline) {
      thread_call_enter_delayed(bb_sahara_start_call, deadline);
      IOLockUnlock(bb_lock);
      return;
    }
    bb_sahara_start_completion completion = bb_sahara_starts[0];
    memmove(bb_sahara_starts, bb_sahara_starts + 1, --bb_sahara_start_count * sizeof completion);
    const bb_channel &channel = bb_ch[CBH_SAHARA];
    if (!channel.owner || channel.opens != completion.generation) completion.status = kIOReturnAborted;
    IOLockUnlock(bb_lock);

    const IOReturn sent = CoachzBasebandAsync::send(completion.reference, completion.status, nullptr, 0);
    IOUserClient::releaseAsyncReference64(completion.reference);
    static unsigned seen;
    if (__atomic_fetch_add(&seen, 1, __ATOMIC_RELAXED) < 24) {
      printf("COACHZ baseband: sahara start direction=%u status=0x%x send=0x%x\n",
             completion.direction, unsigned(completion.status), unsigned(sent));
    }
  }
}

static IOReturn bb_queue_sahara_start(IOExternalMethodArguments *args, void *owner)
{
  if (args->scalarInputCount != 1 || args->scalarInput[0] > 1) return kIOReturnBadArgument;
  if (!bb_sahara_start_call) return kIOReturnNoResources;
  IOLockLock(bb_lock);
  const bb_channel &channel = bb_ch[CBH_SAHARA];
  if (channel.owner != owner || bb_sahara_start_count == sizeof bb_sahara_starts / sizeof *bb_sahara_starts) {
    IOLockUnlock(bb_lock);
    return kIOReturnNoResources;
  }
  bb_sahara_start_completion &completion = bb_sahara_starts[bb_sahara_start_count++];
  memset(&completion, 0, sizeof completion);
  memcpy(completion.reference, args->asyncReference, sizeof(io_user_reference_t) *
         (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
  completion.generation = channel.opens;
  completion.direction = (uint32_t)args->scalarInput[0];
  completion.status = kIOReturnSuccess;
  clock_interval_to_deadline(1, kMillisecondScale, &completion.ready_at);
  thread_call_enter_delayed(bb_sahara_start_call, bb_sahara_starts[0].ready_at);
  IOLockUnlock(bb_lock);
  return kIOReturnSuccess;
}

static void bb_cancel_sahara_start(IOExternalMethodArguments *args, void *owner)
{
  if (args->scalarInputCount != 1 || args->scalarInput[0] > 1) return;
  IOLockLock(bb_lock);
  const bb_channel &channel = bb_ch[CBH_SAHARA];
  if (channel.owner == owner) {
    for (unsigned i = 0; i < bb_sahara_start_count; ++i) {
      bb_sahara_start_completion &entry = bb_sahara_starts[i];
      if (entry.generation == channel.opens && entry.direction == args->scalarInput[0])
        entry.status = kIOReturnAborted;
    }
  }
  IOLockUnlock(bb_lock);
}

static void bb_finish_read(bb_read *read, IOReturn result, const uint8_t *data, uint32_t len)
{
  io_user_reference_t args[1] = { 0 };
  if (data && read->memory) {
    const uint32_t n = len < read->len ? len : read->len;
    args[0] = read->memory->writeBytes(0, data, n);
    if (len > read->len) result = kIOReturnOverrun;
  }
  if (read->memory) {
    read->memory->complete();
    read->memory->release();
    read->memory = nullptr;
  }
  CoachzBasebandAsync::send(read->reference, result, args, 1);
}

static void bb_complete(thread_call_param_t, thread_call_param_t)
{
  for (;;) {
    bb_read read;
    bb_frame frame = { 0, nullptr };
    bool found = false;
    IOLockLock(bb_lock);
    for (uint32_t c = 0; c < CBH_PUBLISHED && !found; c++) {
      bb_channel *ch = &bb_ch[c];
      if (!ch->reads_waiting || !ch->count) continue;
      read = ch->reads[0];
      memmove(&ch->reads[0], &ch->reads[1], (--ch->reads_waiting) * sizeof ch->reads[0]);
      frame = bb_pop(c);
      found = true;
    }
    IOLockUnlock(bb_lock);
    if (!found) return;
    bb_finish_read(&read, kIOReturnSuccess, frame.data, frame.len);
    IOFreeData(frame.data, frame.len);
  }
}

// Every read a client has waiting ends with `result` (close, abort).
static void bb_abort_reads(uint32_t channel, void *owner, IOReturn result)
{
  bb_read ended[BB_READS];
  uint32_t n = 0;
  IOLockLock(bb_lock);
  bb_channel *ch = &bb_ch[channel];
  for (uint32_t i = 0; i < ch->reads_waiting;) {
    if (!owner || ch->reads[i].owner == owner) {
      ended[n++] = ch->reads[i];
      memmove(&ch->reads[i], &ch->reads[i + 1], (--ch->reads_waiting - i) * sizeof ch->reads[0]);
    } else {
      i++;
    }
  }
  IOLockWakeup(bb_lock, ch, false);
  IOLockUnlock(bb_lock);
  for (uint32_t i = 0; i < n; i++) bb_finish_read(&ended[i], result, nullptr, 0);
}

// ------------------------------------------------------------------ user memory
static uint8_t *bb_copy_in(task_t task, mach_vm_address_t address, uint32_t len)
{
  if (!len || len > BB_FRAME_MAX) return nullptr;
  IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddressRange(address, len, kIODirectionOut, task);
  uint8_t *copy = static_cast<uint8_t *>(IOMallocData(len));
  bool ok = memory && copy && memory->prepare() == kIOReturnSuccess;
  if (ok) {
    ok = memory->readBytes(0, copy, len) == len;
    memory->complete();
  }
  OSSafeReleaseNULL(memory);
  if (!ok && copy) {
    IOFreeData(copy, len);
    copy = nullptr;
  }
  return copy;
}

static bool bb_async(IOExternalMethodArguments *args) { return args->asyncWakePort != MACH_PORT_NULL && args->asyncReference; }

static void bb_reply(IOExternalMethodArguments *args, IOReturn result, uint32_t count, uint64_t a = 0, uint64_t b = 0)
{
  io_user_reference_t values[2] = { a, b };
  OSAsyncReference64 reference;
  memset(reference, 0, sizeof reference);
  memcpy(reference, args->asyncReference, sizeof(io_user_reference_t) *
         (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
  CoachzBasebandAsync::send(reference, result, values, count);
}

// ------------------------------------------------------------------ AppleBasebandPCIInterface
class AppleBasebandPCIUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandPCIUserClient)
  task_t fTask;
  uint32_t fChannel;
public:
  bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override
  {
    fTask = task;
    return IOUserClient::initWithTask(task, security, type, properties);
  }
  void setChannel(uint32_t channel) { fChannel = channel; }
  IOReturn clientClose() override
  {
    closeChannel();
    terminate();
    return kIOReturnSuccess;
  }
  void closeChannel()
  {
    bb_abort_reads(fChannel, this, kIOReturnAborted);
    IOLockLock(bb_lock);
    if (bb_ch[fChannel].owner == this) bb_ch[fChannel].owner = nullptr;
    IOLockUnlock(bb_lock);
  }
  IOReturn write(IOExternalMethodArguments *args);
  IOReturn read(IOExternalMethodArguments *args);
  IOReturn readRegister(IOExternalMethodArguments *args);
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override;
};
OSDefineMetaClassAndStructors(AppleBasebandPCIUserClient, IOUserClient)

IOReturn AppleBasebandPCIUserClient::write(IOExternalMethodArguments *args)
{
  uint8_t *copy = nullptr;
  uint32_t len = 0;
  if (bb_async(args)) {
    if (args->scalarInputCount < 2) return kIOReturnBadArgument;
    len = (uint32_t)args->scalarInput[1];
    copy = bb_copy_in(fTask, args->scalarInput[0], len);
  } else if (args->structureInputDescriptor) {
    IOMemoryDescriptor *memory = args->structureInputDescriptor;
    len = (uint32_t)memory->getLength();
    copy = len && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    bool ok = copy && memory->prepare() == kIOReturnSuccess;
    if (ok) {
      ok = memory->readBytes(0, copy, len) == len;
      memory->complete();
    }
    if (!ok && copy) {
      IOFreeData(copy, len);
      copy = nullptr;
    }
  } else if (args->structureInput && args->structureInputSize) {
    len = args->structureInputSize;
    copy = len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : nullptr;
    if (copy) memcpy(copy, args->structureInput, len);
  }
  if (!copy) return kIOReturnBadArgument;
  IOLockLock(bb_lock);
  bb_host_write(fChannel, copy, len);
  IOLockUnlock(bb_lock);
  IOFreeData(copy, len);
  if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 1, len);
  return kIOReturnSuccess;
}

IOReturn AppleBasebandPCIUserClient::read(IOExternalMethodArguments *args)
{
  if (bb_async(args)) {
    if (args->scalarInputCount < 2 || !args->scalarInput[1]) return kIOReturnBadArgument;
    bb_read r;
    memset(&r, 0, sizeof r);
    memcpy(r.reference, args->asyncReference, sizeof(io_user_reference_t) *
           (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
    r.len = (uint32_t)args->scalarInput[1];
    r.owner = this;
    r.memory = IOMemoryDescriptor::withAddressRange(args->scalarInput[0], r.len, kIODirectionIn, fTask);
    if (!r.memory || r.memory->prepare() != kIOReturnSuccess) {
      OSSafeReleaseNULL(r.memory);
      return kIOReturnVMError;
    }
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[fChannel];
    const bool queued = ch->reads_waiting < BB_READS;
    if (queued) ch->reads[ch->reads_waiting++] = r;
    if (queued && ch->count && bb_complete_call) thread_call_enter(bb_complete_call);
    IOLockUnlock(bb_lock);
    if (!queued) {
      r.memory->complete();
      r.memory->release();
      return kIOReturnNoResources;
    }
    return kIOReturnSuccess;
  }
  // synchronous: the next frame, waiting up to BB_SYNC_READ_SECONDS
  uint64_t deadline = 0;
  clock_interval_to_deadline(BB_SYNC_READ_SECONDS, kSecondScale, &deadline);
  IOLockLock(bb_lock);
  bb_channel *ch = &bb_ch[fChannel];
  int waited = THREAD_AWAKENED;
  while (!ch->count && ch->owner == this && waited == THREAD_AWAKENED)
    waited = IOLockSleepDeadline(bb_lock, ch, deadline, THREAD_INTERRUPTIBLE);
  bb_frame frame = bb_pop(fChannel);
  IOLockUnlock(bb_lock);
  if (!frame.data) return waited == THREAD_TIMED_OUT ? kIOReturnTimeout : kIOReturnAborted;
  IOReturn result = kIOReturnSuccess;
  if (args->structureOutputDescriptor) {
    IOMemoryDescriptor *memory = args->structureOutputDescriptor;
    const uint32_t room = (uint32_t)memory->getLength(), n = frame.len < room ? frame.len : room;
    if (memory->prepare() == kIOReturnSuccess) {
      memory->writeBytes(0, frame.data, n);
      memory->complete();
      args->structureOutputDescriptorSize = n;
    } else {
      result = kIOReturnVMError;
    }
    if (frame.len > room) result = kIOReturnOverrun;
  } else if (args->structureOutput) {
    const uint32_t n = frame.len < args->structureOutputSize ? frame.len : args->structureOutputSize;
    memcpy(args->structureOutput, frame.data, n);
    if (frame.len > args->structureOutputSize) result = kIOReturnOverrun;
    args->structureOutputSize = n;
  } else {
    result = kIOReturnBadArgument;
  }
  IOFreeData(frame.data, frame.len);
  return result;
}

// IOABPClass::readRegister: one scalar, the register, and a structure output of the size asked for.
IOReturn AppleBasebandPCIUserClient::readRegister(IOExternalMethodArguments *args)
{
  if (args->scalarInputCount < 1) return kIOReturnBadArgument;
  const uint32_t reg = (uint32_t)args->scalarInput[0];   // pbl
  static uint32_t seen;
  if (reg < 32 && !(__atomic_fetch_or(&seen, 1u << reg, __ATOMIC_RELAXED) & (1u << reg)))
    printf("COACHZ baseband: %s register %u read, %u bytes\n", cbh_published[fChannel], reg,
           args->structureOutputDescriptor ? (uint32_t)args->structureOutputDescriptor->getLength() : args->structureOutputSize);
  if (args->structureOutput && args->structureOutputSize) {
    cbs_read_register(reg, static_cast<uint8_t *>(args->structureOutput), args->structureOutputSize);
    return kIOReturnSuccess;
  }
  if (IOMemoryDescriptor *memory = args->structureOutputDescriptor) {
    const uint32_t size = (uint32_t)memory->getLength();
    if (!size || size > BB_FRAME_MAX) return kIOReturnBadArgument;
    uint8_t *data = static_cast<uint8_t *>(IOMallocData(size));
    if (!data) return kIOReturnNoMemory;
    cbs_read_register(reg, data, size);
    IOReturn result = memory->prepare();
    if (result == kIOReturnSuccess) {
      memory->writeBytes(0, data, size);
      memory->complete();
      args->structureOutputDescriptorSize = size;
    }
    IOFreeData(data, size);
    return result;
  }
  return kIOReturnBadArgument;
}

// Selectors and shapes: coachz_bb_channels.h (libIOABP's IOConnectCall* sites).
IOReturn AppleBasebandPCIUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                                                    OSObject *, void *)
{
  if (!args) return kIOReturnBadArgument;
  if (fChannel == CBH_SAHARA) {
    static unsigned seen;
    if (__atomic_fetch_add(&seen, 1, __ATOMIC_RELAXED) < 48) {
      printf("COACHZ baseband: sahara method=%u async=%u scalars=%u input=%u output=%u\n",
             selector, bb_async(args), args->scalarInputCount, args->structureInputSize,
             args->structureOutputDescriptor ? (uint32_t)args->structureOutputDescriptor->getLength()
                                             : args->structureOutputSize);
    }
  }
  switch (selector) {
  case 0: {   // open
    IOLockLock(bb_lock);
    bb_channel *ch = &bb_ch[fChannel];
    const bool free_channel = !ch->owner || ch->owner == this;
    if (free_channel) {
      ch->owner = this;
      if (!ch->opens++) printf("COACHZ baseband: %s opened\n", cbh_published[fChannel]);
      if (fChannel == CBH_SAHARA && bb_boot_image_sent) {
        bb_boot_image_sent = false;
        bb_sahara_restart();
      }
    }
    IOLockUnlock(bb_lock);
    return free_channel ? kIOReturnSuccess : kIOReturnExclusiveAccess;
  }
  case 1:     // close
    closeChannel();
    return kIOReturnSuccess;
  case 2:
    return write(args);
  case 3:
    return read(args);
  case 4:     // sendImage (BHI): the modem is already running; the image is accepted and dropped
    printf("COACHZ baseband: %s sendImage %llu bytes dropped\n", cbh_published[fChannel], args->scalarInputCount > 1 ? args->scalarInput[1] : 0ull);
    IOLockLock(bb_lock);
    if (fChannel == CBH_PBL) bb_boot_image_sent = true;
    IOLockUnlock(bb_lock);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 2, args->scalarInputCount > 1 ? args->scalarInput[1] : 0, 0);
    return kIOReturnSuccess;
  case 5:
    return readRegister(args);
  case 6:     // abort channel: pending reads end
    if (fChannel == CBH_SAHARA) bb_cancel_sahara_start(args, this);
    bb_abort_reads(fChannel, this, kIOReturnAborted);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 7:     // start channel
    if (fChannel == CBH_SAHARA && bb_async(args)) return bb_queue_sahara_start(args, this);
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 9:     // map shared memory: nothing here reads it
  case 10:    // unmap
  case 12:    // deregister time event
    if (bb_async(args)) bb_reply(args, kIOReturnSuccess, 0);
    return kIOReturnSuccess;
  case 11:    // register time event: none is ever sent
    return kIOReturnSuccess;
  default:    // 8 time sync: no time base behind this channel
    printf("COACHZ baseband: channel %s selector %u unsupported\n", cbh_published[fChannel], selector);
    return kIOReturnUnsupported;
  }
}

class AppleBasebandPCIInterface : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIInterface)
  uint32_t fChannel;
public:
  bool setup(uint32_t channel)
  {
    fChannel = channel;
    return setProperty(CBH_PROTOCOL_KEY, cbh_published[channel]);
  }
  // IOABPClass::start_nl puts ABPInterfaceProtocol straight in the IOServiceMatching dictionary. IOKit does not compare a key it does not know: the
  // family's matchPropertyTable does, and without it every client gets whichever channel comes first.
  bool matchPropertyTable(OSDictionary *table, SInt32 *score) override
  {
    return IOService::matchPropertyTable(table, score) && matchProtocol(table);
  }
  bool matchPropertyTable(OSDictionary *table) override
  {
    return IOService::matchPropertyTable(table) && matchProtocol(table);
  }
  bool matchProtocol(OSDictionary *table) const
  {
    OSString *wanted = OSDynamicCast(OSString, table->getObject(CBH_PROTOCOL_KEY));
    return !wanted || wanted->isEqualTo(cbh_published[fChannel]);
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) override
  {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    static uint32_t seen;
    if (!(__atomic_fetch_or(&seen, 1u << fChannel, __ATOMIC_RELAXED) & (1u << fChannel)))
      printf("COACHZ baseband: first user client on %s\n", cbh_published[fChannel]);
    AppleBasebandPCIUserClient *client = OSTypeAlloc(AppleBasebandPCIUserClient);
    if (!client) return kIOReturnNoMemory;
    client->setChannel(fChannel);
    if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
      client->release();
      return kIOReturnError;
    }
    if (!client->start(this)) {
      client->detach(this);
      client->release();
      return kIOReturnError;
    }
    *out = client;
    return kIOReturnSuccess;
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(task, security, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIInterface, IOService)

// ------------------------------------------------------------------ AppleBasebandPCIControl
class AppleBasebandPCIControlUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandPCIControlUserClient)
  OSAsyncReference64 fLogs;
  bool fLogsPending;
public:
  void endLogs()
  {
    if (!fLogsPending) return;
    fLogsPending = false;
    io_user_reference_t none[1] = { 0 };
    CoachzBasebandAsync::send(fLogs, kIOReturnAborted, none, 1);
  }
  IOReturn clientClose() override
  {
    endLogs();
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    switch (selector) {
    case 0:   // open
    case 3:   // logger tune
      return kIOReturnSuccess;
    case 1:   // close
      endLogs();
      return kIOReturnSuccess;
    case 2:   // read logs: there are none; the request waits until close
      if (!bb_async(args) || fLogsPending) return kIOReturnBadArgument;
      memset(fLogs, 0, sizeof fLogs);
      memcpy(fLogs, args->asyncReference, sizeof(io_user_reference_t) *
             (args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count));
      fLogsPending = true;
      return kIOReturnSuccess;
    default:
      return kIOReturnUnsupported;
    }
  }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControlUserClient, IOUserClient)

template <class Client>
static IOReturn bb_open(IOService *service, task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out)
{
  if (!out) return kIOReturnBadArgument;
  *out = nullptr;
  Client *client = OSTypeAlloc(Client);
  if (!client) return kIOReturnNoMemory;
  if (!client->initWithTask(task, security, type, properties) || !client->attach(service)) {
    client->release();
    return kIOReturnError;
  }
  if (!client->start(service)) {
    client->detach(service);
    client->release();
    return kIOReturnError;
  }
  *out = client;
  return kIOReturnSuccess;
}

class AppleBasebandPCIControl : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIControl)
public:
  bool start(IOService *provider) override
  {
    if (!IOService::start(provider) || !setProperty("bootstage", uint64_t{0}, 32)) return false;
    IOLockLock(bb_lock);
    bb_pci_control = this;
    IOLockUnlock(bb_lock);
    return true;
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    static uint32_t seen;
    if (!__atomic_exchange_n(&seen, 1, __ATOMIC_RELAXED)) printf("COACHZ baseband: first user client on AppleBasebandPCIControl\n");
    return bb_open<AppleBasebandPCIControlUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBasebandPCIControl, IOService)

// ------------------------------------------------------------------ AppleBaseband
class AppleBasebandUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleBasebandUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    uint64_t out[4] = { 0 };
    uint32_t nout = args->scalarOutputCount < 4 ? args->scalarOutputCount : 4;
    IOLockLock(bb_lock);
    const int result = cbc_call(&bb_control, selector, args->scalarInput, args->scalarInputCount, out, &nout);
    // Bounded API shape/result diagnostics; no scalar values, user pointers or data.
    static unsigned api_reports;
    static uint8_t api_samples[65];
    const unsigned api_slot = selector < 64 ? selector : 64;
    if (api_reports < 256 && api_samples[api_slot] < 4) {
        ++api_reports;
        ++api_samples[api_slot];
        printf("XIGUA CBC API: selector=%u result=%x scalar_in=%u scalar_room=%u scalar_out=%u struct_in=%llu struct_room=%llu time_ms=%u\n",
               selector, unsigned(result), args->scalarInputCount, args->scalarOutputCount, nout,
               static_cast<unsigned long long>(args->structureInputSize),
               static_cast<unsigned long long>(args->structureOutputSize), bb_now_ms());
    }

    const bool reset = selector == CBC_RESET_MODEM || selector == CBC_POWERCYCLE;
    if (!result && (reset || selector == CBC_POWER)) {
        bb_native_boot_retire();
        bb_native_power_request(selector);
    }
    if (!result && reset && bb_embedded_selected() && bb_baseband_service) bb_abp_reset_begin();
    if (!result && selector == CBC_GET_RESET && bb_abp_reset.pending) out[0] = 1;
    static unsigned control_reports;
    if (control_reports < 160 && bb_xigua_nas_trace_enabled() &&
        (selector == CBC_GET_RESET || selector == CBC_RESET_MODEM || selector == CBC_POWERCYCLE ||
         selector == CBC_POWER || selector == CBC_GET_RESET_REQUEST || selector == CBC_SET_BASEBAND_STATE)) {
      const bool have_input = args->scalarInputCount &&
          (selector == CBC_POWER || selector == CBC_SET_BASEBAND_STATE);
      const unsigned input = have_input ? static_cast<unsigned>(args->scalarInput[0]) : 0;
      printf("XIGUA radio control: selector=%u result=%x input=%u output=%u time_ms=%u\n",
             selector, unsigned(result), input, nout ? static_cast<unsigned>(out[0]) : 0, bb_now_ms());
      ++control_reports;
    }
    // A reset or power-on goes back to before SendImage: nothing greets until the next one.
    if (!result && (reset || (selector == CBC_POWER && args->scalarInputCount && args->scalarInput[0])) &&
        !bb_abp_reset.pending) {
      bb_boot_image_sent = false;
      bb_flush(CBH_SAHARA);
    }
    IOLockUnlock(bb_lock);
    if (result == CBC_UNSUPPORTED) printf("COACHZ baseband: AppleBaseband selector %u unsupported\n", selector);
    for (uint32_t i = 0; i < nout; i++) args->scalarOutput[i] = out[i];
    args->scalarOutputCount = nout;
    return result;
  }
};
OSDefineMetaClassAndStructors(AppleBasebandUserClient, IOUserClient)

class AppleBaseband : public IOService {
  OSDeclareDefaultStructors(AppleBaseband)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    return bb_open<AppleBasebandUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleBaseband, IOService)

#include "coachz_bb_pdp.cpp"

// ------------------------------------------------------------------ the data plane's kernel services
// ABM's data::TransportService calls ApplePDPHelperInterface::getInstance()->enableMetadataTrailer() without a null check, and getInstance
// is null without an AppleIPAppender service to open. ApplePDPHelper picks its variant by which PDP manager is registered; this is the Mav
// one. Nothing is behind them until pdp_ip exists: every AppleIPAppender method (0 addFlow ... 20 registerFilterRuleCallBack, libApplePDPHelper)
// succeeds with zeroed outputs, and the first use of each selector is logged.
class AppleIPAppenderUserClient : public IOUserClient {
  OSDeclareDefaultStructors(AppleIPAppenderUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
  {
    if (!args) return kIOReturnBadArgument;
    if (selector == 16) {
      if (args->scalarInputCount != 2) return kIOReturnBadArgument;
      return bb_pdp_block(static_cast<uint32_t>(args->scalarInput[0]), static_cast<uint32_t>(args->scalarInput[1]));
    }
    static uint32_t seen;
    if (selector < 32 && !(__atomic_fetch_or(&seen, 1u << selector, __ATOMIC_RELAXED) & (1u << selector)))
      printf("COACHZ baseband: AppleIPAppender selector %u answered with zeros\n", selector);
    for (uint32_t i = 0; i < args->scalarOutputCount; i++) args->scalarOutput[i] = 0;
    if (args->structureOutput && args->structureOutputSize) bzero(args->structureOutput, args->structureOutputSize);
    if (args->structureOutputDescriptor) args->structureOutputDescriptorSize = 0;
    return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(AppleIPAppenderUserClient, IOUserClient)

class AppleIPAppender : public IOService {
  OSDeclareDefaultStructors(AppleIPAppender)
public:
  IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
  {
    return bb_open<AppleIPAppenderUserClient>(this, t, s, type, p, out);
  }
  IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override { return newUserClient(t, s, type, nullptr, out); }
};
OSDefineMetaClassAndStructors(AppleIPAppender, IOService)

class AppleH6CamIn : public IOService {
  OSDeclareDefaultStructors(AppleH6CamIn)
};
OSDefineMetaClassAndStructors(AppleH6CamIn, IOService)

// libPCITransport's pci::event::PDPListener matches the base class, ApplePDPHelper the leaf and AppleBasebandPCIPDPManager.
class AppleBasebandPCIPDPManagerBase : public IOService {
  OSDeclareDefaultStructors(AppleBasebandPCIPDPManagerBase)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManagerBase, IOService)

class AppleBasebandPCIPDPManager : public AppleBasebandPCIPDPManagerBase {
  OSDeclareDefaultStructors(AppleBasebandPCIPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIPDPManager, AppleBasebandPCIPDPManagerBase)

class AppleBasebandPCIMAVPDPManager : public AppleBasebandPCIPDPManager {
  OSDeclareDefaultStructors(AppleBasebandPCIMAVPDPManager)
};
OSDefineMetaClassAndStructors(AppleBasebandPCIMAVPDPManager, AppleBasebandPCIPDPManager)

// ------------------------------------------------------------------ publication and the Wi-Fi thread's entry points
template <class Service>
static Service *bb_publish(IOService *provider, uint32_t channel = ~0u)
{
  Service *service = OSTypeAlloc(Service);
  bool ok = service && service->init();
  if (ok && channel != ~0u) {
    AppleBasebandPCIInterface *interface = OSDynamicCast(AppleBasebandPCIInterface, service);
    ok = interface && interface->setup(channel);
  }
  ok = ok && service->attach(provider);
  if (ok && !service->start(provider)) {
    service->detach(provider);
    ok = false;
  }
  if (!ok) {
    OSSafeReleaseNULL(service);
    return nullptr;
  }
  service->registerService();
  return service;
}

// The modem's QRTR is up (GLINK started): publish the services ABM looks for. `send` and `del_client` run on the Wi-Fi thread only.
extern "C" void coachz_baseband_configure(void (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), void (*del_client)(uint32_t))
{
  if (!coachz_baseband_enabled() || bb_published) return;
  bb_init();
  bb_pdp_init();
  bb_send = send;
  bb_del_client = del_client;
  IOService *provider = IOService::getResourceService();
  int made = 0;
  if (provider) {
    IOService *service = bb_publish<AppleBaseband>(provider);
    IOLockLock(bb_lock);
    bb_baseband_service = service;
    IOLockUnlock(bb_lock);
    made += service != nullptr;
  }
  made += provider && bb_publish<AppleBasebandPCIControl>(provider);
  for (uint32_t c = 0; c < CBH_PUBLISHED; c++) made += provider && bb_publish<AppleBasebandPCIInterface>(provider, c);
  made += provider && bb_publish<AppleBasebandPCIMAVPDPManager>(provider);
  made += provider && bb_publish<AppleIPAppender>(provider);
  if (provider && bb_publish<AppleH6CamIn>(provider))
    printf("XIGUA27 voice: published AppleH6CamIn fast-probe sentinel for AUVoiceIO\n");
  bb_published = 1;
  printf("COACHZ baseband: %d of %u services published (AppleBaseband, AppleBasebandPCIControl, %u channels, the PDP manager, AppleIPAppender)\n", made, 4u + CBH_PUBLISHED, CBH_PUBLISHED);
}

extern "C" void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port)
{
  if (!coachz_baseband_enabled()) return;
  bb_init();
  IOLockLock(bb_lock);
  cbq_server_new(&bb_qmux, service, version_instance, node, port);
  IOLockUnlock(bb_lock);
}

extern "C" void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port)
{
  if (!bb_lock) return;
  IOLockLock(bb_lock);
  const auto *old_dms = service == 2 ? cbq_server_find(&bb_qmux, service) : nullptr;
  const bool dms_lost = old_dms && old_dms->node == node && old_dms->port == port;
  cbq_server_del(&bb_qmux, service, node, port);
  if (service == 9) bb_voice_peer_removed(node, port);
  if (dms_lost) bb_xigua_publish_bootstage(0);
  if (service == CBD_SVC_WDS) {
    bb_attach_peer_removed(node,port);
    bzero(bb_pdp_clients, sizeof bb_pdp_clients);
  }
  IOLockUnlock(bb_lock);
}

// QRTR data for one of the bridge's client ports: 1 when the port is the bridge's.
extern "C" int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t src_port, const void *body, uint32_t size)
{
  if (dst_port < CBQ_PORT_BASE || dst_port >= CBQ_PORT_BASE + XIGUA_BB_QRTR_LIFETIME_PORTS) return 0;
  if (!bb_lock) return 1;
  IOLockLock(bb_lock);
  const struct cbq_result r = cbq_from_modem_peer(&bb_qmux, dst_port, src_node, src_port, static_cast<const uint8_t *>(body), size, bb_out, sizeof bb_out);
  if (r.kind == CBQ_TO_HOST && r.channel == CBQ_INTERNAL) {
    bb_trace("int-rx", 0, r.service, r.cid, static_cast<const uint8_t *>(body), size);
    if (bb_uim_recovery_reply(r, src_node, src_port, static_cast<const uint8_t *>(body), size) ||
        bb_telephony_reference_reply(r, static_cast<const uint8_t *>(body), size) ||
        bb_native_power_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size)||
        bb_native_boot_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size)||
        bb_abp_reset_reply(r,static_cast<const uint8_t *>(body),size)||
        bb_nr_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size)||
        bb_nas_state_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size)||
        bb_embedded_reply(r,src_node,src_port,static_cast<const uint8_t *>(body),size)||
        bb_dds_reply(r,static_cast<const uint8_t *>(body),size)) {
      IOLockUnlock(bb_lock);
      return 1;
    }
    if (bb_esim_slot >= 0 && dst_port == CBQ_PORT_BASE + (uint32_t)bb_esim_slot) {
      cbe_answer(&bb_esim, static_cast<const uint8_t *>(body), size, bb_now_ms());
      static unsigned slot_view_reported;
      if (bb_esim.slots.known && bb_esim.slots.count==2 && !slot_view_reported++) {
        const auto &v=bb_esim.slots;
        printf("XIGUA baseband UIM physical map: present=%u/%u active=%u/%u logical=%u/%u\n",
               v.present[0],v.present[1],v.is_active[0],v.is_active[1],v.logical_of[0],v.logical_of[1]);
      }
    } else if (cbd_answer(&bb_data, r.service, static_cast<const uint8_t *>(body), size)) bb_data_step();
  } else if (r.kind == CBQ_TO_HOST) {
    if (r.service == CBD_SVC_WDS) bb_pdp_note(dst_port, r.cid, r.channel, static_cast<const uint8_t *>(body), size);
    // A temporary eUICC card-status indication is not the restored logical SIM.
    const uint8_t *sdu = static_cast<const uint8_t *>(body);
    bb_attach_observe(r,src_port,sdu,size);
    // The shared NAS owner reports the data subscription's serving system.
    if (r.service != 3 || !bb_nas_owner_serving()) bb_dds_observe(r,src_port,sdu,size);
    if (bb_dsd_reply(r,src_node,src_port,sdu,size)||bb_wds_bind_reply(r,src_node,src_port,sdu,size)||
        bb_signal_reply(r,src_node,src_port,sdu,size)) {
      IOLockUnlock(bb_lock);
      return 1;
    }
    bb_nas_registration_observe(r,sdu,size);
    bb_nas_state_register_reply(r,sdu,size);
    bb_nr_note_signal(r,sdu,size);
    bb_xigua_wire_reply(r.service,sdu,size);
    bb_xigua_dms_mode_event(r,sdu,size);
    bb_xigua_uim_file_reply(r,sdu,size);
    bb_uim_recovery_observe(r, src_node, src_port, sdu, size);
    if (bb_esim.freeze && r.service == CBE_SVC_UIM && size >= 7 &&
        sdu[0] == CBQ_QMI_INDICATION && cbd_rd16(sdu + 3) == 0x32u) {
      IOLockUnlock(bb_lock);
      return 1;
    }
    bb_uim_card_observe(r.service, sdu, size);
    const uint8_t *mapped=bb_xigua_card_alias(r.service,sdu,size);
    const uint32_t fixed=cbe_card_status_fix(&bb_esim,r.service,mapped,size,bb_fix,sizeof bb_fix);
    static uint8_t bb_csim_fix[2048];
    const uint8_t *uim_src = fixed ? bb_fix : mapped;
    const uint32_t uim_len = fixed ? fixed : size;
    int csim_stripped = 0;
    const uint32_t csim_len = (r.service == CBE_SVC_UIM && uim_len <= sizeof bb_csim_fix)
      ? xigua_uim_strip_csim_when_usim_ready(r.service, uim_src, uim_len, bb_csim_fix, sizeof bb_csim_fix, &csim_stripped)
      : 0u;
    if (csim_len && csim_stripped) {
      static unsigned csim_logs;
      if (csim_logs++ < 16)
        printf("XIGUA UIM: stripped %d CSIM/RUIM app(s) on host-bound msg=0x%x new_bytes=%u\n",
               csim_stripped, cbd_rd16(uim_src + 3), csim_len);
    }
    uint32_t serial_bytes=0;
    const uint8_t *serial=(csim_len || fixed || mapped!=sdu)?nullptr:bb_xigua_serial_fix(r,sdu,size,&serial_bytes);
    if (serial) {
      cbq_frame_header(bb_out,serial_bytes,r.service,r.cid);
      memcpy(bb_out+CBQ_HDR,serial,serial_bytes);
      bb_push(r.channel==0?CBH_QMUX1:CBH_QMUX2,bb_out,CBQ_HDR+serial_bytes);
    } else if (csim_len || fixed || mapped!=sdu) {
      const uint8_t *src_buf = csim_len ? bb_csim_fix : (fixed ? bb_fix : mapped);
      const uint32_t bytes = csim_len ? csim_len : (fixed ? fixed : size);
      cbq_frame_header(bb_out,bytes,r.service,r.cid);
      memcpy(bb_out+CBQ_HDR,src_buf,bytes);
      bb_push(r.channel==0?CBH_QMUX1:CBH_QMUX2,bb_out,CBQ_HDR+bytes);
    } else {
      bb_nas_direct_reply(r, bb_out + CBQ_HDR, size);
      bb_wms_binding_reply(r, src_port, bb_out + CBQ_HDR, size);
      bb_dsd_wds_alias_reply(r, bb_out + CBQ_HDR, size);
      bb_voice_status_reply(r, src_node, src_port, bb_out + CBQ_HDR, size);
      bb_push(r.channel == 0 ? CBH_QMUX1 : CBH_QMUX2, bb_out, r.len);
    }
    if (r.service == CBD_SVC_WDS) {
      const uint32_t slot = dst_port - CBQ_PORT_BASE;
      const uint8_t fam = slot < CBQ_MAX_CLIENTS ? bb_pdp_clients[slot].family : 0u;
      uint8_t fail_ind[64];
      const uint32_t fail_len = xigua_wds_build_start_fail_status_ind(sdu, size, fam, fail_ind, sizeof fail_ind);
      if (fail_len && CBQ_HDR + fail_len <= sizeof bb_out) {
        cbq_frame_header(bb_out, fail_len, r.service, r.cid);
        memcpy(bb_out + CBQ_HDR, fail_ind, fail_len);
        bb_push(r.channel == 0 ? CBH_QMUX1 : CBH_QMUX2, bb_out, CBQ_HDR + fail_len);
        uint32_t vlen = 0;
        const uint8_t *v11 = cbd_find(sdu, size, 0x11u, &vlen);
        static unsigned start_fail_logs;
        if (start_fail_logs++ < 32)
          printf("XIGUA WDS start_fail_ind: cid=%u fam=%u vtype=%u vreason=%u time_ms=%u\n",
                 r.cid, fam, v11 && vlen == 4u ? cbd_rd16(v11) : 0u,
                 v11 && vlen == 4u ? cbd_rd16(v11 + 2u) : 0u, bb_now_ms());
      }
    }
    bb_sim_answer(r, sdu, size);   // after the answer itself: bb_activation_indicate reuses bb_out
    bb_uim_hotplug_notify();       // re-emit activation after hot-unplug clears a removed SIM
  }
  IOLockUnlock(bb_lock);
  return 1;
}

// On the Wi-Fi thread: QMI requests for the modem, then DEL_CLIENT for released clients.
static unsigned bb_retire_calls;

extern "C" void coachz_baseband_poll(void)
{
  if (!bb_lock || !bb_send) return;
  bb_tx batch[16];
  uint32_t n = 0, released[16], r = 0, port;
  IOLockLock(bb_lock);
  const unsigned reset_message = bb_abp_reset_poll();
  bb_native_power_poll();
  bb_native_boot_poll();
  const unsigned boot_message = bb_native_boot_event();
  IOService *reset_service = bb_baseband_service;
  bb_esim_step();
  bb_signal_expire();
  bb_wds_bind_expire();
  bb_dsd_expire();
  bb_nr_poll(bb_embedded.epoch,bb_embedded.admitted,bb_embedded.closed);
  bb_embedded_poll();
  bb_nas_state_poll();
  bb_nas_ack_consumers();
  bb_dds_poll();
  bb_telephony_reference_poll();
  bb_uim_recovery_poll();
  // Drain the old modem lifetimes before submitting replacement client DATA.
  while (bb_del_client && r < 16 && (port = cbq_next_release(&bb_qmux))) released[r++] = port;
  while (!r && bb_tx_count && n < 16) {
    const bb_tx queued = bb_txq[bb_tx_head];
    const uint32_t slot = queued.local_port - CBQ_PORT_BASE;
    if (slot < bb_qmux.modem_slots && bb_qmux.client[slot].used) batch[n++] = queued;
    else IOFreeData(queued.data, queued.len);
    bb_tx_bytes-=queued.len;
    bb_tx_head=(bb_tx_head+1)%XBB_TX_LIMIT;
    bb_tx_count--;
  }
  IOLockUnlock(bb_lock);
  if ((reset_message || boot_message) && reset_service) {
    const unsigned message = reset_message ? reset_message : boot_message;
    const auto result = reset_service->messageClients(message);
    printf("XIGUA ABP reset: event=%x result=%x time_ms=%u\n", message, unsigned(result), bb_now_ms());
  }
  for (uint32_t i = 0; i < r; i++) bb_del_client(released[i]);
  bb_retire_calls+=r;
  for (uint32_t i = 0; i < n; i++) {
    bb_send(batch[i].local_port, batch[i].node, batch[i].port, batch[i].data, batch[i].len);
    IOFreeData(batch[i].data, batch[i].len);
  }

}

extern "C" void coachz_baseband_report(unsigned second)
{
  if (!bb_lock || !bb_published) return;
  bb_pdp_report(second);
  IOLockLock(bb_lock);
  uint32_t clients = 0, servers = 0;
  for (uint32_t i = 0; i < CBQ_MAX_CLIENTS; i++) clients += bb_qmux.client[i].used;
  for (uint32_t i = 0; i < CBQ_MAX_SERVERS; i++) servers += bb_qmux.server[i].present;
  printf("COACHZ baseband: %u s: %u QMI services, %u clients, dropped %u/%u; sahara state %u, %u executes, %u requests; board calls %u (%u unsupported); data port step %u, %u endpoints named, %u activations\n",
         second, servers, clients, bb_qmux.dropped, bb_tx_dropped, bb_sahara.state, bb_sahara.executes, bb_sahara.requests, bb_control.calls, bb_control.unsupported,
         bb_data.step, bb_endpoint_fixes, bb_activations);
  printf("COACHZ qmi: %u s: %u trace lines, %u held back by the budget\n", second, bb_trace_lines, bb_trace_held);
  printf("XIGUA baseband QMUX: capacity=%u occupied=%u CTL_alloc=%u exhausted=%u last_service=%u\n",
         XIGUA_BB_QMUX_WIDE_CLIENTS,clients,bb_qmux.ctl_allocations,bb_qmux.ctl_exhausted,bb_qmux.ctl_last_exhausted_service);
  printf("XIGUA baseband QRTR lifetimes: issued=%u late_dropped=%u ports=%u\n",
         bb_qmux.modem_slots,bb_qmux.retired_replies,XIGUA_BB_QRTR_LIFETIME_PORTS);
  printf("XIGUA baseband QRTR retire: release_callbacks=%u\n",bb_retire_calls);
  printf("XIGUA baseband QMI queue: count=%u bytes=%u peak=%u/%u full=%u byte_refused=%u alloc_failed=%u invalid=%u control_failed=%u\n",
         bb_tx_count,bb_tx_bytes,bb_tx_peak,bb_tx_peak_bytes,bb_tx_full,bb_tx_byte_refused,bb_tx_alloc_failed,bb_tx_invalid,bb_tx_control_failed);
  printf("XIGUA baseband QMI client budget: modem_grants=%u refused=%u max=%u\n",
         bb_qmux.ctl_modem_grants,bb_qmux.ctl_budget_refused,XBB_MODEM_CLIENT_GRANTS);
  for (uint32_t c = 0; c < CBH_PUBLISHED; c++) {
    const bb_channel *ch = &bb_ch[c];
    if (ch->opens)
      printf("COACHZ baseband: %s: opens %u, in %u frames %u bytes, out %u frames %u bytes, dropped %u, queued %u, reads waiting %u\n",
             cbh_published[c], ch->opens, ch->frames_in, ch->bytes_in, ch->frames_out, ch->bytes_out, ch->frames_dropped, ch->count,
             ch->reads_waiting);
  }
  IOLockUnlock(bb_lock);
}

/* Board reads this on the same owner thread after independent WDA GET.
 * It remains a protocol predicate; board CSR/buffer/lease gates still apply. */
extern "C" int xigua_baseband_data_format_ready(void)
{
  if (!bb_lock) return 0;
  IOLockLock(bb_lock);
  int ready=cbd_format_ready(&bb_data);
  IOLockUnlock(bb_lock);
  return ready;
}
extern "C" const uint32_t xigua_commcenter_bridge_version=1;

extern "C" const uint32_t xigua_commcenter_qmux_capacity=XIGUA_BB_QMUX_WIDE_CLIENTS;
extern "C" const uint32_t xigua_commcenter_qmi_lifetime_ports=XIGUA_BB_QRTR_LIFETIME_PORTS;

extern "C" const uint32_t xigua_commcenter_wire_observation_version=1;

extern "C" const uint32_t xigua_commcenter_qmi_queue_capacity=XBB_TX_LIMIT;
extern "C" const uint32_t xigua_commcenter_qmi_modem_client_budget=XBB_MODEM_CLIENT_GRANTS;

extern "C" const uint32_t xigua_commcenter_chip_information_version=1;

extern "C" const uint32_t xigua_commcenter_retire_first_version=1;
