// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7475 resources from marble_live.dts; transport derived from UniXNU-sheng.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <sys/errno.h>
#include <pexpert/pexpert.h>
#include "MarbleDspImage.h"
#if defined(MARBLE_IOS27)
#include "MarbleMicrosecondDelay.h"
#include "MarbleAppsSmmu.h"
#include "ArmSmmu4KProgram.h"
#include "MarbleSensorRpc.h"
#include "MarbleSensorService.h"
#include "xigua/XiguaFastrpcQueue.h"
extern "C" int armcpu_spi_mask(uint32_t,bool) __attribute__((weak_import));
#endif
extern "C" {
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomScm.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "MarbleAdsp.h"
extern const uint8_t marble_adsp_firmware[];
extern const uint64_t marble_adsp_firmware_size;
extern const uint8_t *marble_slpi_firmware;
extern const uint64_t marble_slpi_firmware_size;
void marble_qrtr_start(void);
void marble_qrtr_slpi_start(void);
uint32_t marble_slpi_pd_status(void);
int marble_ssc_capture_active(void);
void marble_ssc_probe(uint32_t *,uint32_t *,uint32_t *);
bool marble_slpi_survey_copy(int32_t out[20]);
void marble_slpi_stats_copy(int32_t out[16]);
}

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
// [0] stage (see Stage; negative: the step that failed), [1] last error, [2] IPCC interrupts, [3] the DSP's slave-kernel bits (-1 no
// item), [4] items (bit 0 SMP2P in 443, 1 out 429, 2 GLINK 478, 3 479, 4 480, 8 our partition, 9 global partition), [5] QMP state | AOSS
// link bits << 8, [6] RSC DRV id, [7] adsp.mbn KiB, [8] ms from the start call to "ready", [9] GLINK messages in, [10] out, [11] channels
// up (bit per client) | version agreed << 14 | link broken << 15, [12] channel opens nobody serves, [13] last SCM x0, [14] its x1,
// [15] votes: lcx index | lmx index << 8 | RSC done interrupts << 16
extern "C" {
volatile int32_t native_adsp_stats[16];
char native_adsp_text[96];
/* The SLPI object is allocated after boot, but its diagnostic view must be
 * readable by the retained-memory collector without knowing C++ object
 * layout.  Keep this small view in the fixed kernel data segment. */
volatile int32_t native_slpi_stats[16];
/* Retained diagnostic ABI used by the USB snapshot collector.  The live
 * runtime keeps its transport state late-allocated, while this small mirror
 * remains a stable exported symbol for the existing collector and audits. */
int32_t native_slpi_survey[2][10];
}

namespace {
enum Stage {
    StMapped = 1, StSurveyed = 2, StFirmware = 3, StSmp2p = 4, StDoorbells = 5, StLoadState = 6, StRails = 7, StDtb = 8, StLoaded = 9,
    StStarted = 10, StReady = 11, StGlink = 12, StChannel = 13,
};
constexpr uint64_t kSmem = 0x80900000, kSmemSize = 0x200000, kMutex = 0x1f40000 + 3 * 0x1000, kIpcc = 0xed18000, kAoss = 0xc300000;
constexpr uint64_t kRscDrv = 0x17a20000, kRscTcs = 0xd00, kCmdDb = 0x80860000, kCmdDbSize = 0x20000;
constexpr uint64_t kAdspBase = 0x9fd00000, kAdspSize = 0x3100000;
constexpr uint32_t kPasAdsp = 1, kRemotePid = 2, kItemIn = 443, kItemOut = 429, kItemCrash = 423;
constexpr uint64_t kSlpiBase = 0x88000000, kSlpiSize = 0x1900000;
constexpr uint32_t kPasSlpi = 12, kSlpiRemotePid = 3, kSlpiItemIn = 481, kSlpiItemOut = 430;
constexpr uint32_t kSlpiItemCrash = 424;
constexpr uint32_t kItemGlinkDesc = 478, kItemGlinkTx = 479, kItemGlinkRx = 480, kGlinkFifo = 0x4000;
constexpr uint32_t kSpiIpcc = 229, kSpiRsc = 5;
constexpr uint32_t kFatal = 1u << 0, kReady = 1u << 1, kHandover = 1u << 2, kStopAck = 1u << 3;
constexpr uint32_t kEvSmp2p = 1, kEvGlink = 2, kEvAop = 4, kEvRsc = 8, kEvSend = 16, kEvSlpiSmp2p = 32, kEvSlpiGlink = 64;
constexpr unsigned kClients = 4, kQueue = 8;

struct Window {IOMemoryMap *map; volatile uint8_t *va;};
bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
void unmap(Window &w) {if (w.map) w.map->release(); w = {};}
uint32_t rd(const Window &w, uint64_t at) {return *reinterpret_cast<volatile uint32_t *>(w.va + at);}
void wr(const Window &w, uint64_t at, uint32_t value) {*reinterpret_cast<volatile uint32_t *>(w.va + at) = value; __asm__ volatile("dsb sy" ::: "memory");}
void fail(int step, int error) {IOLog("MarbleADSP fail stage=%d error=%d\n",step,error);native_adsp_stats[1] = error; native_adsp_stats[0] = -step;}
void stage(int value) {if(native_adsp_stats[0]!=value)IOLog("MarbleADSP stage=%d\n",value);native_adsp_stats[0] = value;}
void note(const char *prefix, const char *text) {
    size_t at = 0;
    for (; prefix[at] && at < sizeof native_adsp_text - 1; ++at) native_adsp_text[at] = prefix[at];
    for (size_t i = 0; text[i] && at < sizeof native_adsp_text - 1; ++i) native_adsp_text[at++] = text[i];
    native_adsp_text[at] = 0;
}

Window gSmemW, gMutex, gIpcc, gAoss, gRsc;
QcomSmem gSmem;
QcomSmemPartition gPart;
QcomSmp2p gP2p;
int gStopEntry = -1;
QcomQmp gQmp;
QcomGlink gGlink;
bool gGlinkStarted;
QcomRscLayout gLayout;
uint32_t gRscIrqBits;
volatile uint32_t gPending, gRscDone, gSmp2pGeneration;
IOLock *gQmpLock;
MarbleMpssIrqFn gMpssIrqFn;
void *gMpssIrqCtx;
volatile int32_t gAdspReadyForModem;

// ---- clients ----
struct Message {uint32_t length; uint8_t data[MARBLE_ADSP_MAX_MESSAGE];};
}  // namespace
#if defined(MARBLE_IOS27)
#include "MarbleSensorRpc.inc"
#endif

struct MarbleAdspChannel {
    char name[QCOM_GLINK_NAME];
    uint32_t intent_size, intent_count;
    int initiator;
    MarbleAdspClient client;
    void *context;
    uint8_t *storage;
    QcomGlinkChannel *glink;
    Message *queue;  // kQueue slots
    uint32_t head, count;
};

// The SLPI is optional on this board. Keep its channel table and transport
// state in a late allocation so an absent sensor processor does not enlarge
// the fixed native kernel data segment.
struct Image : MarbleDspImage {
    IOBufferMemoryDescriptor *meta;
};
struct SlpiImage : Image {};
struct SlpiRuntime {
    MarbleAdspChannel *clients;
    uint32_t client_count;
    QcomSmemPartition part;
    QcomSmp2p p2p;
    QcomGlink glink;
    SlpiImage image;
    bool proxyVote, running;
    int32_t survey[2][10];
};
SlpiRuntime *gSlpiRuntime;
#define gSlpiClients (gSlpiRuntime->clients)
#define gSlpiClientCount (gSlpiRuntime->client_count)
#define gSlpiPart (gSlpiRuntime->part)
#define gSlpiP2p (gSlpiRuntime->p2p)
#define gSlpiGlink (gSlpiRuntime->glink)
#define gSlpiImage (gSlpiRuntime->image)

namespace {
MarbleAdspChannel gClients[kClients];
/* SLPI is optional. Allocate its channel table only after the remote
 * processor has been accepted so it does not enlarge the fixed kernel BSS. */
uint32_t gClientCount;
IOLock *gClientLock;

bool ensureSlpiRuntime();
bool ensureSlpiClients()
{
    if (!gSlpiRuntime && !ensureSlpiRuntime()) return false;
    if (gSlpiClients) return true;
    gSlpiClients = reinterpret_cast<MarbleAdspChannel *>(IOMallocZero(sizeof(MarbleAdspChannel) * kClients));
    return gSlpiClients != nullptr;
}

void wake(uint32_t bits) {
    __atomic_fetch_or(&gPending, bits, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gPending);
}

// ---- interrupts: acknowledge, record, wake ----
void ipccIrq(void *) {
    uint32_t bits = 0;
    for (unsigned n = 0; n < 32; ++n) {
        const uint32_t id = rd(gIpcc, QCOM_IPCC_RECV_ID);
        if (id == QCOM_IPCC_NONE) break;
        wr(gIpcc, QCOM_IPCC_RECV_CLEAR, id);
        if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P)) {
            __atomic_fetch_add(&gSmp2pGeneration, 1, __ATOMIC_RELEASE);
            bits |= kEvSmp2p;
        }
        else if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP)) bits |= kEvGlink;
        else if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_SLPI, QCOM_IPCC_SIGNAL_SMP2P)) {
            if (gSlpiRuntime)
                __atomic_fetch_add(reinterpret_cast<volatile uint32_t *>(&native_slpi_stats[14]), 1, __ATOMIC_RELEASE);
            bits |= kEvSlpiSmp2p;
        }
        else if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_SLPI, QCOM_IPCC_SIGNAL_GLINK_QMP)) bits |= kEvSlpiGlink;
        else if (id == qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP)) bits |= kEvAop;
        else if ((id >> 16) == QCOM_IPCC_CLIENT_MPSS) {
            MarbleMpssIrqFn fn = __atomic_load_n(&gMpssIrqFn, __ATOMIC_ACQUIRE);
            if (fn) fn(id & 0xffffu, __atomic_load_n(&gMpssIrqCtx, __ATOMIC_ACQUIRE));
        }
    }
    native_adsp_stats[2] = native_adsp_stats[2] + 1;
    if (bits) wake(bits);
}
void rscIrq(void *) {
    const uint32_t status = rd(gRsc, kRscTcs + gLayout.irq_status) & gRscIrqBits;
    if (!status) return;
    wr(gRsc, kRscTcs + gLayout.irq_clear, status);
    __atomic_fetch_or(&gRscDone, status, __ATOMIC_RELEASE);
    native_adsp_stats[15] = native_adsp_stats[15] + (1 << 16);
    wake(kEvRsc);
}

// Waits for an event up to ms milliseconds; returns the event bits (0: the deadline passed).
uint32_t waitEvents(uint32_t ms) {
    uint32_t bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) return bits;
    assert_wait_timeout((event_t)&gPending, THREAD_UNINT, ms, kMillisecondScale);
    bits = __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
    if (bits) {clear_wait(current_thread(), THREAD_AWAKENED); return bits;}
    thread_block(THREAD_CONTINUE_NULL);
    return __atomic_exchange_n(&gPending, 0, __ATOMIC_ACQ_REL);
}

void ring(uint32_t client, uint32_t signal) {wr(gIpcc, QCOM_IPCC_SEND, qcom_ipcc_id(client, signal));}
void kickAop(void *) {ring(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP);}
void kickGlink(void *) {ring(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP);}
void kickSmp2p() {ring(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P);}

// ---- SMEM helpers (allocation under the TCSR hardware mutex) ----
bool lockSmem() {
    // The mutex is held only for the few writes of one allocation by whichever processor has it; it is tried a bounded number of times.
    for (unsigned i = 0; i < 1000; ++i) {
        wr(gMutex, 0, 1);
        if (rd(gMutex, 0) == 1) return true;
        IODelay(10);
    }
    return false;
}
void unlockSmem() {wr(gMutex, 0, 0);}
int allocItem(uint16_t item, uint32_t size) {
    if (!lockSmem()) return -16;
    const int rc = qcom_smem_alloc(&gSmem, &gPart, item, size);
    unlockSmem();
    return rc == QcomSmemExists ? 0 : rc;
}
int allocItemPart(QcomSmemPartition *part, uint16_t id, uint32_t size) {
    if (!part || !part->size || !lockSmem()) return -16;
    const int rc = qcom_smem_alloc(&gSmem, part, id, size);
    unlockSmem();
    return rc == QcomSmemExists ? 0 : rc;
}
volatile uint8_t *item(uint16_t id, uint32_t *size) {
    uint32_t at = 0, bytes = 0;
    if (qcom_smem_find(&gSmem, &gPart, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return gSmemW.va + at;
}
volatile uint8_t *itemPart(const QcomSmemPartition *part, uint16_t id, uint32_t *size) {
    uint32_t at = 0, bytes = 0;
    if (!part || qcom_smem_find(&gSmem, part, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return gSmemW.va + at;
}

void readCrashReason(uint16_t itemId = kItemCrash) {
    QcomSmemPartition global;
    uint32_t at = 0, size = 0;
    if (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) ||
        qcom_smem_find(&gSmem, &global, itemId, &at, &size) || !size)
        return;
    char text[80];
    size_t n = 0;
    for (; n < sizeof text - 1 && n < size; ++n) {const char c = (char)gSmemW.va[at + n]; if (!c) break; text[n] = c >= 32 && c < 127 ? c : '.';}
    text[n] = 0;
    if (n) note(itemId == kSlpiItemCrash ? "SLPI: " : "crash: ", text);
}

// Inspect the firmware handoff before starting the DSP.
void survey() {
    int32_t bits = 0;
    if (!qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kRemotePid, &gPart)) {
        bits |= 1 << 8;
        const uint16_t ids[5] = {kItemIn, kItemOut, kItemGlinkDesc, kItemGlinkTx, kItemGlinkRx};
        for (unsigned i = 0; i < 5; ++i) if (item(ids[i], nullptr)) bits |= 1 << i;
    }
    QcomSmemPartition global;
    if (!qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global)) bits |= 1 << 9;
    native_adsp_stats[4] = bits;
    native_adsp_stats[3] = -1;
    if (volatile uint8_t *in = item(kItemIn, nullptr)) {
        QcomSmp2p view = {};
        view.in = reinterpret_cast<volatile uint32_t *>(in);
        view.local_pid = 0; view.remote_pid = kRemotePid;
        const int index = qcom_smp2p_check_in(view.in, 0, kRemotePid) ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
        if (index >= 0) native_adsp_stats[3] = (int32_t)qcom_smp2p_in_value(&view, index);
    }
    const uint32_t up = 0xffff;
    native_adsp_stats[5] = (rd(gAoss, 0) == 0x4d41494cu ? 1 : 0) << 12 | (rd(gAoss, 0xc) == up) << 8 | (rd(gAoss, 0x24) == up) << 9 |
                           (rd(gAoss, 0x14) == up) << 10 | (rd(gAoss, 0x2c) == up) << 11;
    native_adsp_stats[6] = (int32_t)rd(gRsc, 0);
    readCrashReason();
}

void service(uint32_t bits);

// ---- RPMh proxy votes ----
bool readCmdDb(uint8_t *copy) {
    Window db = {};
    if (!mapWindow(db, kCmdDb, kCmdDbSize)) return false;
    for (uint64_t i = 0; i < kCmdDbSize; i += 4) {const uint32_t w = rd(db, i); memcpy(copy + i, &w, 4);}
    unmap(db);
    return true;
}
QcomRpmhResource gLcx, gLmx, gXo;
int gTcs = -1;

// Votes LPASS CX, LPASS MX and the RPMh XO clock through active TCS 1 and waits up to 100 ms for its done interrupt. The active TCSs are 0
// to 2 (tcs-config lists the active type first); the WiFi bring-up sends through TCS 0, so the two never share one. A request whose done
// interrupt is not seen still counts (bit 15 of [15]): the WiFi rails show such requests take effect.
int vote(uint32_t lcx, uint32_t lmx) {
    if (gTcs < 0) {
        gTcs = 1;
        gRscIrqBits = 1u << gTcs;
        wr(gRsc, kRscTcs + 0, rd(gRsc, kRscTcs + 0) | gRscIrqBits);  // IRQ_ENABLE for our TCS
    }
    const uint32_t addresses[3] = {gLcx.address, gLmx.address, gXo.address}, values[3] = {lcx, lmx, (lcx || lmx) ? 3u : 0u};
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gLayout, (unsigned)gTcs, addresses, values, 3, writes, 16);
    if (!n) return -22;
    __atomic_store_n(&gRscDone, 0, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < n; ++i) wr(gRsc, kRscTcs + writes[i].offset, writes[i].value);
    uint64_t deadline;
    clock_interval_to_deadline(100, kMillisecondScale, &deadline);
    while (!(__atomic_load_n(&gRscDone, __ATOMIC_ACQUIRE) & gRscIrqBits) && mach_absolute_time() < deadline) service(waitEvents(20));
    bool done = (__atomic_load_n(&gRscDone, __ATOMIC_ACQUIRE) & gRscIrqBits) != 0;
    if (!done && (rd(gRsc, kRscTcs + gLayout.irq_status) & gRscIrqBits)) done = true;  // one look in case the line is not ours
    const unsigned m = qcom_rpmh_finish(&gLayout, (unsigned)gTcs, writes, 16);
    for (unsigned i = 0; i < m; ++i) wr(gRsc, kRscTcs + writes[i].offset, writes[i].value);
    native_adsp_stats[15] = (native_adsp_stats[15] & ~0xffff) | (int32_t)(lcx | lmx << 8 | (done ? 0 : 1u << 15));
    return 0;
}

// ---- secure world calls ----
struct ScmResult {int64_t x0; uint64_t x1;};
ScmResult scm(uint32_t command, uint32_t arginfo, uint64_t a, uint64_t b, uint64_t c) {
    ScmResult result = {-1, 0};
    for (unsigned busy = 0; busy < 20; ++busy) {
        uint64_t function = qcom_scm_fn(QCOM_SCM_SVC_PIL, command), session = 0;
        unsigned resumes = 0;
        for (;;) {
            register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = arginfo, x2 __asm__("x2") = a, x3 __asm__("x3") = b,
                              x4 __asm__("x4") = c, x5 __asm__("x5") = 0, x6 __asm__("x6") = session, x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            result = {(int64_t)x0, x1};
            if ((int64_t)x0 != QCOM_SCM_INTERRUPTED || ++resumes > 100000) break;
            function = QCOM_SCM_INTERRUPTED;  // resume the interrupted call in its session
            session = x6;
        }
        if (result.x0 != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    native_adsp_stats[13] = (int32_t)result.x0;
    native_adsp_stats[14] = (int32_t)result.x1;
    return result;
}
bool scmOk(const ScmResult &r) {return r.x0 == 0 && r.x1 == 0;}

void cleanToPoc(const void *start, size_t length) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1); a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

// ---- a firmware image: parsed from its file, metadata handed over, segments written into the carveout ----
Image gAdspImage;

bool ensureSlpiRuntime()
{
    if (gSlpiRuntime) return true;
    gSlpiRuntime = reinterpret_cast<SlpiRuntime *>(IOMallocZero(sizeof(SlpiRuntime)));
    return gSlpiRuntime != nullptr;
}

void release(Image &image) {
    if (image.meta) {image.meta->complete(); image.meta->release();}
    image.meta = nullptr;
}
int openImage(Image &image) {
    return image.open(marble_adsp_firmware, marble_adsp_firmware_size);
}
// init_image with the metadata in physically contiguous memory, then the memory setup of a relocatable image.
int authenticateHeader(Image &image, uint32_t pas, uint64_t base) {
    const uint64_t bytes = qcom_mdt_metadata_size(&image.mdt);
    image.meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous, bytes,
                                                                 0xfffffffffffff000ull);
    if (!image.meta) return -12;
    if (image.meta->prepare() != kIOReturnSuccess) {
        image.meta->release();
        image.meta = nullptr;
        return -12;
    }
    uint8_t *va = static_cast<uint8_t *>(image.meta->getBytesNoCopy());
    if (image.metadata(va, bytes)) return -5;
    cleanToPoc(va, bytes);
    const uint64_t phys = image.meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!scmOk(scm(QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0), pas, phys, 0))) return -1;
    if (image.mdt.relocatable &&
        !scmOk(scm(QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0), pas, base, qcom_mdt_span(&image.mdt))))
        return -2;
    return 0;
}
int loadSegments(Image &image, uint64_t base, uint64_t size) {
    Window region = {};
    if (!mapWindow(region, base, size, kIOMapWriteCombineCache)) return -12;
    constexpr size_t kChunk = 256 * 1024;
    uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(kChunk));
    int rc = bounce ? 0 : -12;
    for (unsigned i = 0; !rc && i < image.mdt.count; ++i) {
        const QcomMdtSegment &s = image.mdt.segment[i];
        uint64_t at = 0;
        if (!s.load) continue;
        if (qcom_mdt_place(&image.mdt, i, base, size, &at)) {rc = -7; break;}
        uint8_t *to = const_cast<uint8_t *>(region.va) + at;
        for (uint64_t done = 0; !rc && done < s.file_size;) {
            const size_t n = s.file_size - done < kChunk ? (size_t)(s.file_size - done) : kChunk;
            if (image.segment(s, done, bounce, n)) {rc = -5; break;}
            memcpy(to + done, bounce, n);
            done += n;
        }
        if (!rc && s.memory_size > s.file_size) bzero(to + s.file_size, (size_t)(s.memory_size - s.file_size));
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (bounce) IOFreeData(bounce, kChunk);
    unmap(region);
    return rc;
}

// ---- events ----
uint32_t gSlave;
bool gHandedOver;
void serviceSmp2p() {
    if (!gP2p.out) return;
    if (!gP2p.in) {
        if (volatile uint8_t *in = item(kItemIn, nullptr)) gP2p.in = reinterpret_cast<volatile uint32_t *>(in);
        else return;
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&gP2p, "slave-kernel", &value, &changed)) kickSmp2p();
    gSlave = value;
    native_adsp_stats[3] = (int32_t)value;
    if ((changed & value & kFatal)) readCrashReason();
    if ((value & kHandover) && !gHandedOver) {
        gHandedOver = true;
        if (!gSlpiRuntime || !gSlpiRuntime->proxyVote) vote(0, 0);
    }
}

void applyClients();
void pumpSends();
void serviceSlpiSmp2p();
void serviceGlink() {
    if (!gGlinkStarted) return;
    if (!gGlink.rx.data) {
        uint32_t size = 0;
        if (volatile uint8_t *rx = item(kItemGlinkRx, &size)) qcom_glink_set_rx(&gGlink, rx, size);
    }
    qcom_glink_poll(&gGlink);
    pumpSends();
    uint32_t up = 0;
    for (unsigned i = 0; i < gClientCount; ++i) if (gClients[i].glink && gClients[i].glink->up) up |= 1u << i;
    native_adsp_stats[9] = (int32_t)gGlink.rx_messages;
    native_adsp_stats[10] = (int32_t)gGlink.tx_messages;
    native_adsp_stats[11] = (int32_t)(up | (uint32_t)gGlink.version_agreed << 14 | (uint32_t)gGlink.broken << 15);
    native_adsp_stats[12] = (int32_t)gGlink.unknown_opens;
    if (gGlink.unknown_opens && strncmp(native_adsp_text, "crash: ", 7)) note("open: ", gGlink.unknown_names);
    if (gGlink.version_agreed && native_adsp_stats[0] >= StReady && native_adsp_stats[0] < StGlink) stage(StGlink);
    if (up && native_adsp_stats[0] >= StGlink) stage(StChannel);
}
void serviceSlpiGlink() {
    if (!gSlpiRuntime || !gSlpiRuntime->running || !gSlpiGlink.tx.data) return;
    if (!gSlpiGlink.rx.data) {
        uint32_t size = 0;
        if (volatile uint8_t *rx = itemPart(&gSlpiPart, kItemGlinkRx, &size)) qcom_glink_set_rx(&gSlpiGlink, rx, size);
    }
    qcom_glink_poll(&gSlpiGlink);
    pumpSends();
    uint32_t up = 0;
    for (unsigned i = 0; gSlpiRuntime && i < gSlpiClientCount; ++i) if (gSlpiClients[i].glink && gSlpiClients[i].glink->up) up |= 1u << i;
    native_slpi_stats[9] = (int32_t)gSlpiGlink.rx_messages;
    native_slpi_stats[10] = (int32_t)gSlpiGlink.tx_messages;
    native_slpi_stats[11] = (int32_t)(up | (uint32_t)gSlpiGlink.version_agreed << 14 | (uint32_t)gSlpiGlink.broken << 15);
    native_slpi_stats[12] = (int32_t)gSlpiGlink.unknown_opens;
    native_slpi_stats[13] = (int32_t)gSlpiGlink.dropped;
    if (gSlpiGlink.version_agreed && native_slpi_stats[0] >= StReady && native_slpi_stats[0] < StGlink) native_slpi_stats[0] = StGlink;
    if ((up & 1) && native_slpi_stats[0] >= StGlink) native_slpi_stats[0] = StChannel;
}
void service(uint32_t bits) {
    if (bits & kEvAop) {
        if (gQmpLock) IOLockLock(gQmpLock);
        qcom_qmp_step(&gQmp);
        if (gQmpLock) IOLockUnlock(gQmpLock);
    }
    if (bits & (kEvSmp2p | kEvGlink)) serviceSmp2p();
    if (bits & (kEvGlink | kEvSend)) {applyClients(); serviceGlink();}
    if (bits & kEvSlpiSmp2p) serviceSlpiSmp2p();
    if (bits & (kEvSlpiGlink | kEvSend)) serviceSlpiGlink();
}
// Runs events until done() holds or ms pass; returns done().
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

// ---- client glue (DSP thread side) ----
void clientState(void *context, QcomGlinkChannel *, int up) {
    MarbleAdspChannel *c = static_cast<MarbleAdspChannel *>(context);
    if (c->client.state) c->client.state(c->context, up);
}
void clientReceive(void *context, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
    MarbleAdspChannel *c = static_cast<MarbleAdspChannel *>(context);
    if (c->client.receive) c->client.receive(c->context, data, length);
}
void applyClients() {
    const QcomGlinkClient glue = {clientState, clientReceive};
    IOLockLock(gClientLock);
    for (unsigned i = 0; i < gClientCount; ++i) {
        MarbleAdspChannel &c = gClients[i];
        if (gGlinkStarted && !c.glink) c.glink = qcom_glink_channel(&gGlink, c.name, c.intent_size, c.intent_count, c.storage, &glue, &c, c.initiator);
    }
    for (unsigned i = 0; gSlpiRuntime && i < gSlpiClientCount; ++i) {
        MarbleAdspChannel &c = gSlpiClients[i];
        if (gSlpiRuntime && gSlpiGlink.tx.data && !c.glink) c.glink = qcom_glink_channel(&gSlpiGlink, c.name, c.intent_size, c.intent_count, c.storage, &glue, &c, c.initiator);
    }
    IOLockUnlock(gClientLock);
}
void pumpSends() {
    for (unsigned i = 0; i < gClientCount; ++i) {
        MarbleAdspChannel &c = gClients[i];
        if (!c.glink || !c.glink->up) continue;
        for (;;) {
            IOLockLock(gClientLock);
            if (!c.count) {IOLockUnlock(gClientLock); break;}
            Message *m = &c.queue[c.head];
            IOLockUnlock(gClientLock);
            // Only this thread takes messages off the queue, so m stays valid while the lock is dropped for the send.
            const int rc = qcom_glink_send(&gGlink, c.glink, m->data, m->length);
            if (rc != QcomGlinkOk) break;
            IOLockLock(gClientLock);
            c.head = (c.head + 1) % kQueue;
            c.count--;
            IOLockUnlock(gClientLock);
        }
    }
    for (unsigned i = 0; gSlpiRuntime && i < gSlpiClientCount; ++i) {
        MarbleAdspChannel &c = gSlpiClients[i];
        if (!gSlpiRuntime->running || !c.glink || !c.glink->up) continue;
        for (;;) {
            IOLockLock(gClientLock);
            if (!c.count) {IOLockUnlock(gClientLock); break;}
            Message *m = &c.queue[c.head];
            IOLockUnlock(gClientLock);
            const int rc = qcom_glink_send(&gSlpiGlink, c.glink, m->data, m->length);
            if (rc != QcomGlinkOk) break;
            IOLockLock(gClientLock);
            c.head = (c.head + 1) % kQueue;
            c.count--;
            IOLockUnlock(gClientLock);
        }
    }
}

// ---- the bring-up ----
bool gIrq;
bool attachIrqs() {
    if (gIrq) return true;
    if (!armcpu_spi_attach) return false;
    int rc = 0;
    for (unsigned tries = 0;; ++tries) {  // the GIC driver may not have started yet (as ButtonProbe found)
        rc = armcpu_spi_attach(32 + kSpiIpcc, false, ipccIrq, nullptr, nullptr, nullptr);
        if (rc != kIOReturnNotReady || tries == 240) break;
        IOSleep(250);
    }
    if (rc) {fail(StDoorbells, rc); return false;}
    if (armcpu_spi_attach(32 + kSpiRsc, false, rscIrq, nullptr, nullptr, nullptr)) native_adsp_stats[15] |= 0x80 << 16;
    const uint32_t enable[7] = {qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_SMP2P),
                                qcom_ipcc_id(QCOM_IPCC_CLIENT_LPASS, QCOM_IPCC_SIGNAL_GLINK_QMP),
                                qcom_ipcc_id(QCOM_IPCC_CLIENT_SLPI, QCOM_IPCC_SIGNAL_SMP2P),
                                qcom_ipcc_id(QCOM_IPCC_CLIENT_SLPI, QCOM_IPCC_SIGNAL_GLINK_QMP),
                                qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP),
                                qcom_ipcc_id(QCOM_IPCC_CLIENT_MPSS, QCOM_IPCC_SIGNAL_SMP2P),
                                qcom_ipcc_id(QCOM_IPCC_CLIENT_MPSS, QCOM_IPCC_SIGNAL_GLINK_QMP)};
    unsigned modem = 0;
    PE_parse_boot_argn("marble-modem", &modem, sizeof(modem));
    for (uint32_t id : enable) {
        if ((id >> 16) == QCOM_IPCC_CLIENT_MPSS && modem != 1) continue;
        wr(gIpcc, QCOM_IPCC_RECV_ENABLE, id);
    }
    gIrq = true;
    return true;
}

bool shutdownDsp() {return scmOk(scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0));}

bool loadState(bool enabled) {
    qcom_qmp_init(&gQmp, reinterpret_cast<volatile uint32_t *>(gAoss.va), 0x400, kickAop, nullptr);
    for (int phase = 0; phase < 4 && qcom_qmp_step(&gQmp) > 0 && gQmp.state != QcomQmpOpen; ++phase)
        waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen || gQmp.state < 0;});
    native_adsp_stats[5] = (native_adsp_stats[5] & ~0xff) | (gQmp.state & 0xff);
    if (gQmp.state != QcomQmpOpen) {fail(StLoadState, gQmp.state); return false;}
    const int sent = qcom_qmp_send(&gQmp, enabled ?
        "{class: image, res: load_state, name: adsp, val: on}" :
        "{class: image, res: load_state, name: adsp, val: off}");
    if (sent != QcomQmpSending) {fail(StLoadState, sent); return false;}
    if (!waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen;})) {
        qcom_qmp_abandon(&gQmp);
        fail(StLoadState, -60); return false;
    }
    return true;
}

bool startGlink(bool reconnect);

bool start() {
    Image &adsp = gAdspImage;
    int rc = openImage(adsp);
    if (rc) {fail(StFirmware, rc); return false;}
    native_adsp_stats[7] = (int32_t)(marble_adsp_firmware_size >> 10);
    stage(StFirmware);

    // Our SMP2P item, before the DSP starts (it looks for it at boot).
    if ((rc = allocItem(kItemOut, QCOM_SMP2P_ITEM_BYTES))) {fail(StSmp2p, rc); release(adsp); return false;}
    if (!gP2p.out) {
        qcom_smp2p_init_out(&gP2p, reinterpret_cast<volatile uint32_t *>(item(kItemOut, nullptr)), 0, kRemotePid);
        gStopEntry = qcom_smp2p_add_entry(&gP2p, "master-kernel");
    }
    stage(StSmp2p);
    if (!attachIrqs()) {release(adsp); return false;}
    kickSmp2p();
    stage(StDoorbells);

    if (!loadState(true)) {release(adsp); return false;}
    stage(StLoadState);

    // A copy of the command database, held only while the levels are looked up (a static copy would sit in the kernel's __DATA).
    struct CmdDbCopy {uint8_t *bytes = static_cast<uint8_t *>(IOMallocData(kCmdDbSize)); ~CmdDbCopy() {if (bytes) IOFreeData(bytes, kCmdDbSize);}} copy;
    uint8_t *const db = copy.bytes;
    uint32_t lcx = 0, lmx = 0;
    if (!db || !readCmdDb(db) || qcom_cmd_db_find(db, kCmdDbSize, "lcx.lvl", &gLcx) || qcom_cmd_db_find(db, kCmdDbSize, "lmx.lvl", &gLmx) || qcom_cmd_db_find(db, kCmdDbSize, "xo.lvl", &gXo) ||
        qcom_rpmh_level_index(&gLcx, 0x180u, &lcx) || qcom_rpmh_level_index(&gLmx, 0x180u, &lmx)) {
        fail(StRails, -2); release(adsp); return false;
    }
    if ((rc = vote(lcx, lmx))) {fail(StRails, rc); release(adsp); return false;}
    stage(StRails);

    if ((rc = authenticateHeader(adsp, kPasAdsp, kAdspBase)) || (rc = loadSegments(adsp, kAdspBase, kAdspSize))) {
        fail(StLoaded, rc);  vote(0, 0); release(adsp); return false;
    }
    stage(StLoaded);
    // Reset the APPS FIFO indices while the DSP is halted.
    if (!startGlink(false)) {vote(0, 0); release(adsp); return false;}
    gGlinkStarted = false;
    const uint64_t began = mach_absolute_time();
    gSlave = 0;
    gHandedOver = false;
    __atomic_fetch_and(&gPending, ~(kEvSmp2p | kEvGlink), __ATOMIC_ACQ_REL);
    const uint32_t generation = __atomic_load_n(&gSmp2pGeneration, __ATOMIC_ACQUIRE);
    if (!scmOk(scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), kPasAdsp, 0, 0))) {
        fail(StStarted, -3);  vote(0, 0); release(adsp); return false;
    }
    stage(StStarted);
    const bool ready = waitUntil(5000, [generation] {
        if (__atomic_load_n(&gSmp2pGeneration, __ATOMIC_ACQUIRE) == generation) return false;
        serviceSmp2p();
        return (gSlave & (kReady | kFatal | kStopAck)) == kReady || (gSlave & kFatal);
    });
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    native_adsp_stats[8] = (int32_t)(ns / 1000000);
    release(adsp);  // the metadata may go once the images are authenticated
    if (!ready || (gSlave & kFatal)) {
        readCrashReason();
        fail(StReady, ready ? -5 : -60);
        shutdownDsp();
        if (!gHandedOver) vote(0, 0);
        return false;
    }
    stage(StReady);
    gGlinkStarted = true;
    applyClients();
    serviceGlink();
    return true;
}

bool startGlink(bool reconnect) {
    int rc = allocItem(kItemGlinkDesc, 32);
    if (!rc) rc = allocItem(kItemGlinkTx, kGlinkFifo);
    uint32_t size = 0;
    volatile uint8_t *desc = item(kItemGlinkDesc, nullptr), *txf = item(kItemGlinkTx, &size);
    if (rc || !desc || !txf) {fail(StGlink, rc ? rc : -2); return false;}
    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(desc);
    // Descriptor words: our FIFO's tail and head, then the DSP's FIFO's tail and head.
    const QcomGlinkFifo tx = {&d[1], &d[0], txf, size}, rx = {&d[3], &d[2], nullptr, 0};
    if (reconnect) {
        uint32_t receiveBytes = 0;
        volatile uint8_t *receive = item(kItemGlinkRx, &receiveBytes);
        const QcomGlinkFifo liveRx = {rx.head, rx.tail, receive, receiveBytes};
        if (!receive || qcom_glink_reconnect(&gGlink, tx, liveRx, kickGlink, nullptr, 6)) {fail(StGlink, -5); return false;}
        for (unsigned i = 0; i < gClientCount; ++i) gClients[i].initiator = 1;
    } else {
        qcom_glink_init(&gGlink, tx, rx, kickGlink, nullptr);
    }
    gGlinkStarted = true;
    return true;
}

bool startSlpiGlink() {
    if (!ensureSlpiClients()) {
        if (gSlpiRuntime) {
            native_slpi_stats[0] = -StGlink;
            native_slpi_stats[1] = ENOMEM;
        }
        return false;
    }
    int rc = allocItemPart(&gSlpiPart, kItemGlinkDesc, 32);
    if (!rc) rc = allocItemPart(&gSlpiPart, kItemGlinkTx, kGlinkFifo);
    uint32_t size = 0, descSize = 0;
    volatile uint8_t *desc = itemPart(&gSlpiPart, kItemGlinkDesc, &descSize);
    volatile uint8_t *txf = itemPart(&gSlpiPart, kItemGlinkTx, &size);
    if (rc || !desc || descSize < 16 || !txf || size < 64 || (size & 7)) {native_slpi_stats[0] = -StGlink; native_slpi_stats[1] = rc ? rc : -2; return false;}
    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(desc);
    const QcomGlinkFifo tx = {&d[1], &d[0], txf, size}, rx = {&d[3], &d[2], nullptr, 0};
    qcom_glink_init(&gSlpiGlink, tx, rx, [](void *) { ring(QCOM_IPCC_CLIENT_SLPI, QCOM_IPCC_SIGNAL_GLINK_QMP); }, nullptr);
    return true;
}

void serviceSlpiSmp2p() {
    if (!gSlpiRuntime || !gSlpiRuntime->running || !gSlpiP2p.out) return;
    if (!gSlpiP2p.in) {
        uint32_t size = 0;
        volatile uint8_t *in = itemPart(&gSlpiPart, kSlpiItemIn, &size);
        if (!in || size < QCOM_SMP2P_ITEM_BYTES) return;
        gSlpiP2p.in = reinterpret_cast<volatile uint32_t *>(in);
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&gSlpiP2p, "slave-kernel", &value, &changed)) ring(QCOM_IPCC_CLIENT_SLPI, QCOM_IPCC_SIGNAL_SMP2P);
    native_slpi_stats[3] = (int32_t)value;
    if (changed & value & kFatal) {
        readCrashReason(kSlpiItemCrash);
        if (native_slpi_stats[0] >= StReady) {
            native_slpi_stats[0] = -StReady;
            native_slpi_stats[1] = -5;
            gSlpiRuntime->running = false;
        }
    }
    if ((value & kHandover) && gSlpiRuntime->proxyVote) {
        gSlpiRuntime->proxyVote = false;
        if (gHandedOver) vote(0, 0);
    }
}

bool slpiFailed() {
    gSlpiRuntime->running = false;
    release(gSlpiImage);
    if (gSlpiRuntime->proxyVote) {
        gSlpiRuntime->proxyVote = false;
        if (gHandedOver) vote(0, 0);
    }
    native_slpi_stats[15] = marble_adsp_qmp_send("{class: image, res: load_state, name: slpi, val: off}");
    return false;
}

bool startSlpi() {
    if (!ensureSlpiRuntime()) {
        native_slpi_stats[0] = -StFirmware; native_slpi_stats[1] = ENOMEM; return false;
    }
    native_slpi_stats[0] = 0;
    // Never rewrite a carveout owned by a live remote.
    if (gSlpiRuntime->survey[0][8] == 0 && gSlpiRuntime->survey[0][9] >= 0 &&
        (gSlpiRuntime->survey[0][9] & kReady)) {
        native_slpi_stats[0] = -StSurveyed; native_slpi_stats[1] = EBUSY; return false;
    }
    if (!marble_slpi_firmware) { native_slpi_stats[0] = -StFirmware; native_slpi_stats[1] = -19; return false; }
    int rc = gSlpiImage.open(marble_slpi_firmware, marble_slpi_firmware_size);
    if (rc) {native_slpi_stats[0] = -StFirmware; native_slpi_stats[1] = rc; return false;}
    native_slpi_stats[7] = (int32_t)(marble_slpi_firmware_size >> 10);
    native_slpi_stats[0] = StFirmware;
    if (!gSlpiPart.size || (rc = allocItemPart(&gSlpiPart, kSlpiItemOut, QCOM_SMP2P_ITEM_BYTES))) {
        native_slpi_stats[0] = -StSmp2p; native_slpi_stats[1] = rc ? rc : -2; return false;
    }
    if (!gSlpiP2p.out) {
        uint32_t size = 0;
        volatile uint8_t *out = itemPart(&gSlpiPart, kSlpiItemOut, &size);
        if (!out || size < QCOM_SMP2P_ITEM_BYTES) {
            native_slpi_stats[0] = -StSmp2p; native_slpi_stats[1] = -2; return false;
        }
        qcom_smp2p_init_out(&gSlpiP2p, reinterpret_cast<volatile uint32_t *>(out), 0, kSlpiRemotePid);
        if (qcom_smp2p_add_entry(&gSlpiP2p, "master-kernel") < 0) {native_slpi_stats[0] = -StSmp2p; native_slpi_stats[1] = -3; return false;}
    }
    native_slpi_stats[0] = StSmp2p;
    if (!attachIrqs()) { native_slpi_stats[0] = -StDoorbells; return false; }
    ring(QCOM_IPCC_CLIENT_SLPI, QCOM_IPCC_SIGNAL_SMP2P);
    native_slpi_stats[0] = StDoorbells;
    char qmp[96]; snprintf(qmp, sizeof qmp, "{class: image, res: load_state, name: slpi, val: on}");
    if ((rc = marble_adsp_qmp_send(qmp))) {native_slpi_stats[0] = -StLoadState; native_slpi_stats[1] = rc; return false;}
    native_slpi_stats[0] = StLoadState;
    uint32_t lcx = 0, lmx = 0;
    // Both remote processors use the same active TCS. Keep the proxy
    // level until each running processor has taken over its own vote.
    gSlpiRuntime->proxyVote = true;
    if (qcom_rpmh_level_index(&gLcx, 0x180u, &lcx) || qcom_rpmh_level_index(&gLmx, 0x180u, &lmx) || vote(lcx, lmx)) {
        native_slpi_stats[0] = -StRails; native_slpi_stats[1] = -2; return slpiFailed();
    }
    native_slpi_stats[0] = StRails;
    if ((rc = authenticateHeader(gSlpiImage, kPasSlpi, kSlpiBase)) || (rc = loadSegments(gSlpiImage, kSlpiBase, kSlpiSize))) {
        native_slpi_stats[0] = -StLoaded; native_slpi_stats[1] = rc; return slpiFailed();
    }
    native_slpi_stats[0] = StLoaded;
    if (!startSlpiGlink()) return slpiFailed();
    // Bind IPCRTR before the first remote OPEN can be consumed.
    marble_qrtr_slpi_start();
    if (marble_ssc_capture_active()) {
#if defined(MARBLE_IOS27)
        SensorSession::channel=marble_slpi_channel("fastrpcglink-apps-dsp",100,16,1,&SensorSession::callbacks,nullptr);
        native_slpi_stats[2]=SensorSession::channel ? 1 : -1;
#endif
    }
    applyClients();
    if (!gSlpiClientCount || !gSlpiClients[0].glink) {
        native_slpi_stats[0] = -StGlink; native_slpi_stats[1] = -12; return slpiFailed();
    }
    __atomic_fetch_and(&gPending, ~(kEvSlpiSmp2p | kEvSlpiGlink), __ATOMIC_ACQ_REL);
    const uint64_t began = mach_absolute_time();
    const uint32_t generation = __atomic_load_n(reinterpret_cast<volatile uint32_t *>(&native_slpi_stats[14]), __ATOMIC_ACQUIRE);
    if (!scmOk(scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), kPasSlpi, 0, 0))) {
        native_slpi_stats[0] = -StStarted; native_slpi_stats[1] = -3; return slpiFailed();
    }
    gSlpiRuntime->running = true;
    native_slpi_stats[0] = StStarted;
    const bool ready = waitUntil(5000, [generation] {
        if (__atomic_load_n(reinterpret_cast<volatile uint32_t *>(&native_slpi_stats[14]), __ATOMIC_ACQUIRE) == generation) return false;
        serviceSlpiSmp2p();
        const uint32_t state = native_slpi_stats[3];
        return (state & (kReady | kFatal | kStopAck)) == kReady || (state & kFatal);
    });
    uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    native_slpi_stats[8] = (int32_t)(ns / 1000000);
    if (!ready || (native_slpi_stats[3] & kFatal)) {
        native_slpi_stats[0] = -StReady; native_slpi_stats[1] = ready ? -5 : -60; readCrashReason(kSlpiItemCrash);
        scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), kPasSlpi, 0, 0); return slpiFailed();
    }
    release(gSlpiImage);
    native_slpi_stats[0] = StReady;
    serviceSlpiGlink();
    return true;
}

// SM7475 dsps edge from marble_live.dts. Only inspect existing SMEM items.
// No SLPI doorbell, allocation, power vote or PAS operation in this probe.
void surveySlpi(unsigned phase) {
    if (phase >= 2 || !ensureSlpiRuntime()) return;
    QcomSmemPartition part = {};
    int32_t values[10] = {};
    values[1] = qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, kSlpiRemotePid, &part);
    if (!values[1]) gSlpiPart = part;
    values[2] = (int32_t)part.size;
    values[8] = values[9] = -1;
    if (!values[1]) {
        const uint16_t ids[] = {481, 430, 478, 479, 480}; // inbound, outbound, descriptor, TX, RX
        for (unsigned i = 0; i < 5; ++i) {
            uint32_t at = 0, bytes = 0;
            int rc = qcom_smem_find(&gSmem, &part, ids[i], &at, &bytes);
            values[3+i] = rc ? rc : (int32_t)bytes;
            if (i || rc || bytes < QCOM_SMP2P_ITEM_BYTES || (at & 3) ||
                at > gSmem.size || bytes > gSmem.size - at) continue;
            QcomSmp2p view = {};
            view.local_pid = 0; view.remote_pid = kSlpiRemotePid;
            view.in = reinterpret_cast<volatile uint32_t *>(gSmem.base + at);
            values[8] = qcom_smp2p_check_in(view.in, 0, kSlpiRemotePid);
            if (!values[8]) {
                int index = qcom_smp2p_find_in(&view, "slave-kernel");
                if (index >= 0) values[9] = (int32_t)qcom_smp2p_in_value(&view, index);
            }
        }
    }
    for (unsigned i = 1; i < 10; ++i) {
        gSlpiRuntime->survey[phase][i] = values[i];
        native_slpi_survey[phase][i] = values[i];
    }
    native_slpi_survey[phase][0] = 1;
    __atomic_store_n(&gSlpiRuntime->survey[phase][0], 1, __ATOMIC_RELEASE);
}

extern "C" bool marble_slpi_survey_copy(int32_t out[20]) {
    if (!gSlpiRuntime || !out) return false;
    bool any = false;
    for (unsigned phase = 0; phase < 2; ++phase) {
        if (__atomic_load_n(&gSlpiRuntime->survey[phase][0], __ATOMIC_ACQUIRE)) {
            any = true;
            for (unsigned i = 0; i < 10; ++i)
                out[10 * phase + i] = gSlpiRuntime->survey[phase][i];
        }
    }
    return any;
}

extern "C" void marble_slpi_stats_copy(int32_t out[16]) {
    if (!out) return;
    for (unsigned i = 0; i < 16; ++i)
        out[i] = __atomic_load_n(&native_slpi_stats[i], __ATOMIC_ACQUIRE);
}

void adspThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "marble-adsp");
    if (!mapWindow(gSmemW, kSmem, kSmemSize) || !mapWindow(gMutex, kMutex, 0x1000) || !mapWindow(gIpcc, kIpcc, 0x1000) ||
        !mapWindow(gAoss, kAoss, 0x1000) || !mapWindow(gRsc, kRscDrv, 0x10000)) {
        fail(StMapped, -12);
        return;
    }
    gSmem = {gSmemW.va, (uint32_t)kSmemSize};
    gLayout = qcom_rsc_layout(rd(gRsc, 0));
    stage(StMapped);
    survey();
    surveySlpi(0);
    stage(StSurveyed);
    if ((native_adsp_stats[3] & (kReady | kFatal)) == kReady) {
        gHandedOver = true;
        gP2p.out = reinterpret_cast<volatile uint32_t *>(item(kItemOut, nullptr));
        gP2p.in = reinterpret_cast<volatile uint32_t *>(item(kItemIn, nullptr));
        gP2p.local_pid = 0; gP2p.remote_pid = kRemotePid;
        if (!gP2p.out || !gP2p.in || !attachIrqs()) return;
        QcomSmp2p outgoing = {};
        outgoing.in = gP2p.out;
        const int stop = qcom_smp2p_find_in(&outgoing, "master-kernel");
        if (stop < 0) {fail(StStarted, -2); return;}
        gStopEntry = stop;
        if (qcom_smp2p_update(&gP2p, stop, 1, 1)) kickSmp2p();
        const bool stopped = waitUntil(5000, [] {serviceSmp2p(); return (gSlave & kStopAck) != 0;});
        if (qcom_smp2p_update(&gP2p, stop, 1, 0)) kickSmp2p();
        if (!stopped) IOLog("MarbleADSP stop acknowledgement timeout slave=%x\n", gSlave);
        if (!shutdownDsp()) {fail(StStarted, -3); return;}
        if (!loadState(false)) return;
        IOLog("MarbleADSP previous instance stopped\n");
    }
    if (!start()) {
        __atomic_store_n(&gAdspReadyForModem, gIrq ? 1 : -1, __ATOMIC_RELEASE);
        return;
    }
    __atomic_store_n(&gAdspReadyForModem, 1, __ATOMIC_RELEASE);
    /* The SSC service lives on the independent SLPI, not on ADSP. Bring it up
     * only after ADSP has established the shared AOSS/QMP link. */
    if (!startSlpi()) IOLog("MarbleSLPI unavailable stage=%d error=%d\n", gSlpiRuntime ? native_slpi_stats[0] : -StFirmware, gSlpiRuntime ? native_slpi_stats[1] : ENOMEM);
    surveySlpi(1);
    uint64_t probeStart = mach_absolute_time(), previousProbe = probeStart;
    bool probing = marble_ssc_capture_active() && native_slpi_stats[0] >= StReady;
    // From here on the thread only answers doorbells and client sends; with nothing pending it sleeps without a deadline, except while
    // a send waits for an intent or FIFO room (then it looks again every second).
    for (;;) {
        bool pending = false;
        IOLockLock(gClientLock);
        for (unsigned i = 0; i < gClientCount; ++i) pending |= gClients[i].count != 0;
        if (gSlpiRuntime && gSlpiRuntime->running)
            for (unsigned i = 0; i < gSlpiClientCount; ++i) pending |= gSlpiClients[i].count != 0;
        IOLockUnlock(gClientLock);
        service(waitEvents((pending || probing) ? 1000 : 3600u * 1000u) | (pending ? kEvSend : 0));
        if (probing) {
            uint64_t now = mach_absolute_time(), ns = 0;
            absolutetime_to_nanoseconds(now - previousProbe,&ns);
            if (ns >= 2000000000ULL) {
                uint32_t reply,found,round;
                marble_ssc_probe(&reply,&found,&round);
                native_slpi_stats[4] = reply; native_slpi_stats[5] = found; native_slpi_stats[6] = round;
                previousProbe = now;
                absolutetime_to_nanoseconds(now - probeStart,&ns);
                if (ns >= 62000000000ULL || round >= 30) probing = false;
            }
        }
    }
}
}  // namespace

extern "C" MarbleAdspChannel *marble_adsp_channel(const char *name, uint32_t intent_size, uint32_t intent_count, int initiator,
                                                const MarbleAdspClient *client, void *context) {
    if (!gClientLock || !name || !client || !intent_size || !intent_count || intent_count > QCOM_GLINK_MAX_LOCAL_INTENTS) return nullptr;
    uint8_t *storage = static_cast<uint8_t *>(IOMallocData((vm_size_t)intent_size * intent_count));
    Message *queue = static_cast<Message *>(IOMallocData(sizeof(Message) * kQueue));
    IOLockLock(gClientLock);
    MarbleAdspChannel *c = gClientCount < kClients && storage && queue ? &gClients[gClientCount] : nullptr;
    if (c) {
        bzero(c, sizeof *c);
        strlcpy(c->name, name, sizeof c->name);
        c->intent_size = intent_size; c->intent_count = intent_count; c->initiator = initiator;
        c->client = *client; c->context = context; c->storage = storage; c->queue = queue;
        __atomic_store_n(&gClientCount, gClientCount + 1, __ATOMIC_RELEASE);
    }
    IOLockUnlock(gClientLock);
    if (!c) {
        if (storage) IOFreeData(storage, (vm_size_t)intent_size * intent_count);
        if (queue) IOFreeData(queue, sizeof(Message) * kQueue);
        return nullptr;
    }
    wake(kEvSend);
    return c;
}

extern "C" MarbleAdspChannel *marble_slpi_channel(const char *name, uint32_t intent_size, uint32_t intent_count, int initiator,
                                                  const MarbleAdspClient *client, void *context) {
    if (!gClientLock || !name || !client || !intent_size || !intent_count || intent_count > QCOM_GLINK_MAX_LOCAL_INTENTS) return nullptr;
    uint8_t *storage = static_cast<uint8_t *>(IOMallocData((vm_size_t)intent_size * intent_count));
    Message *queue = static_cast<Message *>(IOMallocData(sizeof(Message) * kQueue));
    IOLockLock(gClientLock);
    MarbleAdspChannel *c = gSlpiRuntime && gSlpiClients && gSlpiClientCount < kClients && storage && queue ? &gSlpiClients[gSlpiClientCount] : nullptr;
    if (c) {
        bzero(c, sizeof *c);
        strlcpy(c->name, name, sizeof c->name);
        c->intent_size = intent_size; c->intent_count = intent_count; c->initiator = initiator;
        c->client = *client; c->context = context; c->storage = storage; c->queue = queue;
        __atomic_store_n(&gSlpiClientCount, gSlpiClientCount + 1, __ATOMIC_RELEASE);
    }
    IOLockUnlock(gClientLock);
    if (!c) {
        if (storage) IOFreeData(storage, (vm_size_t)intent_size * intent_count);
        if (queue) IOFreeData(queue, sizeof(Message) * kQueue);
        return nullptr;
    }
    wake(kEvSend);
    return c;
}

extern "C" int marble_adsp_send(MarbleAdspChannel *c, const void *data, uint32_t length) {
    if (!c || !data || !length) return -2;
    if (length > MARBLE_ADSP_MAX_MESSAGE) return -1;
    IOLockLock(gClientLock);
    if (c->count == kQueue) {IOLockUnlock(gClientLock); return -1;}
    Message &m = c->queue[(c->head + c->count) % kQueue];
    memcpy(m.data, data, length);
    m.length = length;
    c->count++;
    IOLockUnlock(gClientLock);
    wake(kEvSend);
    return 0;
}

extern "C" int marble_slpi_send(MarbleAdspChannel *c, const void *data, uint32_t length) {
    if (!c || !gSlpiRuntime || !gSlpiClients || c < gSlpiClients || c >= gSlpiClients + gSlpiClientCount || !data || !length) return -2;
    if (length > MARBLE_ADSP_MAX_MESSAGE) return -1;
    IOLockLock(gClientLock);
    if (c->count == kQueue) {IOLockUnlock(gClientLock); return -1;}
    Message &m = c->queue[(c->head + c->count) % kQueue];
    memcpy(m.data, data, length); m.length = length; c->count++;
    IOLockUnlock(gClientLock);
    wake(kEvSend);
    return 0;
}

extern "C" bool marble_adsp_prepare(void) {
    if (gClientLock) return true;
    gClientLock = IOLockAlloc();
    gQmpLock = IOLockAlloc();
    if (!gClientLock || !gQmpLock) {fail(StMapped, -12); return false;}
    marble_qrtr_start();
    return true;
}

extern "C" void marble_adsp_set_mpss_irq(MarbleMpssIrqFn fn, void *context) {
    __atomic_store_n(&gMpssIrqCtx, context, __ATOMIC_RELEASE);
    __atomic_store_n(&gMpssIrqFn, fn, __ATOMIC_RELEASE);
}

extern "C" void marble_adsp_ring_ipcc(uint32_t client, uint32_t signal) {
    if (gIpcc.va) ring(client, signal);
}

extern "C" int marble_adsp_ready_for_modem(void) {
    return __atomic_load_n(&gAdspReadyForModem, __ATOMIC_ACQUIRE);
}

extern "C" int marble_adsp_qmp_send(const char *message) {
    if (!message || !gAoss.va || !gQmpLock) return -22;
    IOLockLock(gQmpLock);
    if (gQmp.state != QcomQmpOpen) {
        qcom_qmp_init(&gQmp, reinterpret_cast<volatile uint32_t *>(gAoss.va), 0x400, kickAop, nullptr);
        for (unsigned tries = 0; tries < 100 && gQmp.state != QcomQmpOpen && gQmp.state >= 0; ++tries) {
            qcom_qmp_step(&gQmp);
            if (gQmp.state == QcomQmpOpen || gQmp.state < 0) break;
            IOLockUnlock(gQmpLock);
            IOSleep(10);
            IOLockLock(gQmpLock);
        }
    }
    if (gQmp.state != QcomQmpOpen) {
        int st = gQmp.state;
        IOLockUnlock(gQmpLock);
        return st < 0 ? st : -60;
    }
    const int sent = qcom_qmp_send(&gQmp, message);
    if (sent != QcomQmpSending) {
        IOLockUnlock(gQmpLock);
        return sent;
    }
    for (unsigned tries = 0; tries < 100; ++tries) {
        if (qcom_qmp_step(&gQmp) == QcomQmpOpen) {
            IOLockUnlock(gQmpLock);
            return 0;
        }
        IOLockUnlock(gQmpLock);
        IOSleep(10);
        IOLockLock(gQmpLock);
    }
    qcom_qmp_abandon(&gQmp);
    IOLockUnlock(gQmpLock);
    return -60;
}

extern "C" void marble_adsp_start(void) {
    if (!gClientLock || native_adsp_stats[0]) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(adspThread, nullptr, &thread) != KERN_SUCCESS) {fail(StMapped, -7); return;}
    thread_deallocate(thread);
}

extern "C" unsigned marble_adsp_report(char *out, unsigned capacity) {
    unsigned at = 0;
    if (gP2p.in && capacity > 180) {
        const int slave = qcom_smp2p_find_in(&gP2p, "slave-kernel");
        at += snprintf(out, capacity, "ADSPSmp2p version=%x flags=%x live=%x cached=%x master=%x\n",
            gP2p.in[1], gP2p.in[4], slave >= 0 ? qcom_smp2p_in_value(&gP2p, slave) : 0,
            gSlave, gStopEntry >= 0 ? qcom_smp2p_out_value(&gP2p, gStopEntry) : 0);
    }
    for (unsigned i = 0; i < QCOM_GLINK_MAX_CHANNELS && at + 160 < capacity; ++i) {
        const QcomGlinkChannel &c = gGlink.channel[i];
        if (!c.used) continue;
        at += snprintf(out + at, capacity - at,
            "ADSPChannel %s local=%u remote=%u sent=%u ack=%u remote_open=%u up=%u closing=%x\n",
            c.name, c.lcid, c.rcid, c.open_sent, c.open_acked, c.remote_open, c.up, gGlink.pending_closes);
    }
    return at;
}
