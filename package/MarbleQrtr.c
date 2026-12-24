/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The IPC router link to the audio DSP (GLINK channel "IPCRTR", which the DSP opens) and the service locator on it. The DSP's protection
 * domains (audio, charger, sensors) ask the application processor's locator which domains provide a service before they start; the
 * battery manager runs in the charger domain. Everything runs in the DSP thread's callbacks: each packet is
 * handled at once and any answer is queued with marble_adsp_send, so nothing here waits. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "QcomQrtr.h"
#include "MarbleAdsp.h"
#include "MarbleSsc.h"
#if defined(KERNEL)
#include <IOKit/IOLib.h>
#endif

/* [0] stage (1 channel registered, 2 link up, 3 the DSP's hello, negative: registration failed), [1] packets in, [2] data packets in,
 * [3] bad packets, [4] packets out, [5] sends refused, [6] locator requests, [7] locator answers, [8] the DSP's node, [9] services the
 * DSP announced, [10] link ups, [11] link downs, [12] data for ports we do not have, [13] the last locator request's service name
 * length | its first byte << 8 */
volatile int32_t native_qrtr_stats[16];
/* the services the DSP announced, as service:instance in hex */
char native_qrtr_text[96];
/* Fixed diagnostic views.  Transport state and the publication object are
 * late allocations, while the collector needs stable symbols it can read
 * from retained kernel memory. */
volatile int32_t native_ssc_stats[16];
volatile int32_t native_ssc_samples[28];

enum {kLocalNode = 1, kLocatorPort = 1};
enum {kSscPort = 2, kSensorCount = 4};

/* SSC discovery and diagnostic subscription telemetry. It is deliberately separate from the QRTR counters so a
 * failed or absent SLPI cannot make the existing audio locator look healthy. */
struct MarbleSscPublication {
    uint32_t generation;
    uint32_t words[115]; /* original 80 words, four samples, requests, service count */
};
#if !defined(KERNEL)
static struct MarbleSscPublication gHostSscPublication;
#endif
static struct MarbleSscPublication *gSscPublication;

static int ensure_ssc_publication(void)
{
    if (gSscPublication) return 1;
#if defined(KERNEL)
    gSscPublication = (struct MarbleSscPublication *)IOMallocZero(sizeof(*gSscPublication));
#else
    gSscPublication = &gHostSscPublication;
#endif
    return gSscPublication != NULL;
}

static uint32_t peer_node, peer_port;
static int copy_snapshot(uint32_t *out, unsigned count)
{
    struct MarbleSscPublication *publication = gSscPublication;
    if (!publication || !out) return 0;
    for (unsigned retry = 0; retry < 3; ++retry) {
        uint32_t before = __atomic_load_n(&publication->generation, __ATOMIC_ACQUIRE);
        if (before & 1) continue;
        for (unsigned i = 0; i < count; ++i) out[i] = __atomic_load_n(&publication->words[i], __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (before == __atomic_load_n(&publication->generation, __ATOMIC_RELAXED)) return 1;
    }
    return 0;
}

int marble_ssc_snapshot(uint32_t *out) { return copy_snapshot(out, 80); }
int marble_ssc_diagnostics(uint32_t *out) { return copy_snapshot(out, 115); }

int marble_ssc_samples_copy(int32_t *out)
{
    uint32_t snapshot[115];
    if (!out || !marble_ssc_diagnostics(snapshot)) return 0;
    memcpy(out, snapshot + 80, 28 * sizeof(*out));
    return 1;
}

// Only the dedicated pre-mount collector asks for streaming measurements.
static int gCapture;
static volatile int gDesiredDisplayOn = 1;
static int gAppliedDisplayOn = 1;
extern void marble_adsp_wake_ssc(void) __attribute__((weak_import));
void marble_ssc_enable_capture(void) { gCapture = 1; }
void marble_ssc_display_power(int on) {
    const int next = on ? 1 : 0;
    if (__atomic_exchange_n(&gDesiredDisplayOn, next, __ATOMIC_ACQ_REL) != next) {
        if (marble_adsp_wake_ssc) marble_adsp_wake_ssc();
    }
}

struct SensorQuery { const char *name; uint8_t asked; uint8_t attr, requested; MarbleSscSuid suid; uint32_t rate, stream; };
static struct SensorQuery gSensors[kSensorCount] = {
    {"accel", 0, 0, 0, {0, 0}, 0, 0}, {"gyro", 0, 0, 0, {0, 0}, 0, 0},
    {"ambient_light", 0, 0, 0, {0, 0}, 0, 0}, {"proximity", 0, 0, 0, {0, 0}, 0, 0},
};
static uint16_t gSscTxn;
// Software sensors provide a positive control while board sensors await registry data.
static const char *const gControls[] = {"registry", "resampler", "timer"};
static unsigned gControlReply, gControlFound, gProbeRound;
int marble_ssc_capture_active(void) { return gCapture; }

static const char *const kAudio[] = {"avs/audio", NULL};
static const char *const kGps[] = {"gps/gps_service", NULL};
static const QcomPdDomain kDomains[] = {
    {"msm/adsp/audio_pd", 74, kAudio},   {"msm/adsp/root_pd", 74, NULL}, {"msm/adsp/charger_pd", 74, NULL},
    {"msm/slpi/root_pd", 90, NULL},      {"msm/slpi/sensor_pd", 90, NULL},
    {"msm/adsp/sensor_pd", 74, NULL},    {"msm/cdsp/root_pd", 76, NULL}, {"msm/modem/root_pd", 180, kGps},
};

static QcomQrtr gQrtr;
#if !defined(KERNEL)
/* Host-only tests use the same late-state shape without an IOKit allocator. */
#endif
typedef struct { QcomQrtr *q; MarbleAdspChannel *channel; uint8_t slpi; } QrtrLink;
typedef struct {
    QcomQrtr qrtr;
    MarbleAdspChannel *channel;
    QrtrLink link;
} SlpiQrtrRuntime;
#if !defined(KERNEL)
static SlpiQrtrRuntime gHostSlpiRuntime;
#endif
static SlpiQrtrRuntime *gSlpiQrtrRuntime;
static MarbleAdspChannel *gChannel;
static QrtrLink gAdspLink = { &gQrtr, NULL, 0 };
static QcomQrtr *sensor_qrtr(void)
{
    /* SSC normally lives on the independent SLPI link. Keep the original
     * ADSP endpoint as a compatibility path for boards/firmware that still
     * advertise service 400 there, and for host protocol tests that exercise
     * the legacy link without constructing an SLPI channel. */
    return (gSlpiQrtrRuntime && gSlpiQrtrRuntime->channel)
        ? &gSlpiQrtrRuntime->qrtr : &gQrtr;
}
static void hex(char *out, unsigned *at, unsigned cap, uint32_t value);

static int send(void *context, const uint8_t *packet, uint32_t length)
{
    QrtrLink *link = (QrtrLink *)context;
    if (!link || !link->channel) return -1;
    if (link->slpi) return marble_slpi_send(link->channel, packet, length) ? -1 : 0;
    return marble_adsp_send(link->channel, packet, length) ? -1 : 0;
}

static void hex(char *out, unsigned *at, unsigned cap, uint32_t value)
{
    char digits[8];
    unsigned n = 0;
    do {digits[n++] = "0123456789abcdef"[value & 15]; value >>= 4;} while (value && n < 8);
    while (n && *at + 1 < cap) out[(*at)++] = digits[--n];
}

static int ssc_send(const uint8_t *packet, size_t length)
{
    QcomQrtr *q = sensor_qrtr();
    if (!q) return -1;
    const int index = qcom_qrtr_find_remote(q, MARBLE_SSC_SERVICE);
    if (index < 0 || length > 512) return -1;
    return qcom_qrtr_send_data(q, kSscPort, q->remote[index].node, q->remote[index].port, packet, (uint32_t)length);
}

static int same_suid(MarbleSscSuid a, MarbleSscSuid b)
{
    return a.low == b.low && a.high == b.high;
}

static void publish_sample(unsigned sensor, uint32_t id, uint64_t ticks,
                           const int32_t values[3], unsigned count)
{
    if (sensor >= kSensorCount || !values || count > 3) return;
    volatile int32_t *slot = &native_ssc_samples[sensor * 7];
    uint32_t sequence = __atomic_load_n((volatile uint32_t *)&slot[0], __ATOMIC_RELAXED);
    if (sequence & 1) ++sequence;
    __atomic_store_n((volatile uint32_t *)&slot[0], sequence + 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    slot[1] = (int32_t)(uint32_t)ticks;
    slot[2] = (int32_t)(uint32_t)(ticks >> 32);
    slot[3] = (int32_t)((id << 8) | count);
    slot[4] = values[0];
    slot[5] = values[1];
    slot[6] = values[2];
    __atomic_store_n((volatile uint32_t *)&slot[0], sequence + 2, __ATOMIC_RELEASE);
}

static void reset_sensor(unsigned i)
{
    static const int32_t empty[3] = {0};
    gSensors[i].attr = gSensors[i].requested = 0;
    gSensors[i].rate = gSensors[i].stream = 0;
    if (native_ssc_samples[i * 7 + 3]) publish_sample(i, 0, 0, empty, 0);
}

#if MARBLE_ALS_PROBE || MARBLE_ALS_BRIDGE
// Keep relative light separate from the standard HID lux report. The
// bridge needs only the calibrated stream, never the ~47 Hz raw channel.
#if MARBLE_ALS_BRIDGE
enum {kAuxLights=1};
static uint64_t lightTicks, lightSnapshot;
static uint32_t lightGen, lightCrgb[8];
uint64_t marble_light_snapshot(void) {
    return __atomic_load_n(&lightSnapshot,__ATOMIC_ACQUIRE);
}
bool marble_als_snapshot(uint32_t out[8]) {
    if (!out) return false;
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        uint32_t g0 = __atomic_load_n(&lightGen, __ATOMIC_ACQUIRE);
        if (g0 & 1u) continue;
        for (unsigned k = 0; k < 8; ++k) out[k] = lightCrgb[k];
        uint32_t g1 = __atomic_load_n(&lightGen, __ATOMIC_ACQUIRE);
        if (g0 == g1) return out[0] != 0u;
    }
    return false;
}
static void light_reset(void) {
    lightTicks=0;
    uint32_t g = __atomic_load_n(&lightGen, __ATOMIC_RELAXED);
    __atomic_store_n(&lightGen, g | 1u, __ATOMIC_RELEASE);
    for (unsigned k = 0; k < 8; ++k) lightCrgb[k] = 0;
    __atomic_store_n(&lightGen, (g | 1u) + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&lightSnapshot,0,__ATOMIC_RELEASE);
}
static void light_capture(const MarbleSscStdEvent *ev, uint64_t ticks) {
    // Stock 16-channel report. Require a reliable sample and valid gain,
    // integration time and normalized C/R/G/B channels. data[1] includes
    // the panel contribution, so it must not be exposed as absolute lux.
    if (ticks<=lightTicks || ev->total_count!=16 || ev->count!=8 ||
        !ev->has_accuracy || ev->accuracy!=3 || !ev->valid[1] ||
        ev->value_milli[1]<0 || ev->value_milli[1]>INT32_MAX) return;
    for (unsigned k=2;k<8;++k)
        if (!ev->valid[k] || ev->value_milli[k]<(k<4?1:0)) return;
    lightTicks=ticks;
    uint32_t seq=(uint32_t)(marble_light_snapshot()>>32)+1;
    if (!seq) seq=1;
    uint32_t g = __atomic_load_n(&lightGen, __ATOMIC_RELAXED);
    __atomic_store_n(&lightGen, g | 1u, __ATOMIC_RELEASE);
    lightCrgb[0] = seq;
    lightCrgb[1] = (uint32_t)ev->value_milli[1];
    lightCrgb[2] = (uint32_t)ev->value_milli[4]; // C
    lightCrgb[3] = (uint32_t)ev->value_milli[5]; // R
    lightCrgb[4] = (uint32_t)ev->value_milli[6]; // G
    lightCrgb[5] = (uint32_t)ev->value_milli[7]; // B
    lightCrgb[6] = (uint32_t)ev->value_milli[2]; // gain
    lightCrgb[7] = (uint32_t)ev->value_milli[3]; // integration time ms
    __atomic_store_n(&lightGen, (g | 1u) + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&lightSnapshot,((uint64_t)seq<<32)|(uint32_t)ev->value_milli[1],__ATOMIC_RELEASE);
}
#else
enum {kAuxLights=2};
#endif
volatile uint32_t native_als_probe[3][24];
static struct SensorQuery gLightAux[kAuxLights] = {
    {.name="ambient_light_cal_strm"},
#if MARBLE_ALS_PROBE
    {.name="ambient_light_raw"},
#endif
};
static void light_trace(unsigned index, const MarbleSscStdEvent *ev)
{
    volatile uint32_t *row = native_als_probe[index];
    row[4] = ev->has_accuracy ? (uint32_t)ev->accuracy : UINT32_MAX;
    row[5] = ev->total_count;
    for (unsigned j=0; j<8; ++j) {
        uint32_t bits = j<ev->count ? ev->raw_f32[j] : 0;
        row[6+j] = bits;
        // Unsigned IEEE-754 ordering applies only to nonnegative finite values.
        if (bits < 0x7f800000u && bits > row[14+j]) row[14+j] = bits;
    }
    row[22] = MARBLE_SSC_MSG_STD_EVENT;
    ++row[3];
}
static void light_query(void)
{
    if (!gCapture || native_ssc_stats[12] != 15) return;
    for (unsigned i=0; i<kAuxLights; ++i) {
        struct SensorQuery *q=&gLightAux[i];
        volatile uint32_t *row=native_als_probe[i+1];
        uint8_t packet[256];
        int n;
        if (!q->asked) {
            n=marble_ssc_encode_suid_lookup(q->name,++gSscTxn,packet,sizeof packet);
            if (n>0 && !ssc_send(packet,(size_t)n)) {q->asked=1; row[0]=1;}
        } else if (!q->attr && (q->suid.low || q->suid.high)) {
            n=marble_ssc_encode_attr_request(q->suid,++gSscTxn,packet,sizeof packet);
            if (n>0 && !ssc_send(packet,(size_t)n)) {q->attr=1; row[0]=3;}
        } else if (q->attr && !q->requested && q->stream) {
#if MARBLE_ALS_BRIDGE
            if (q->stream!=1 || q->rate!=5000) continue;
            n=marble_ssc_encode_light_stream(q->suid,++gSscTxn,packet,sizeof packet);
#else
            n=marble_ssc_encode_enable(q->suid,q->stream==2,++gSscTxn,packet,sizeof packet);
#endif
            if (n>0 && !ssc_send(packet,(size_t)n)) {q->requested=1; row[0]=5;}
        }
    }
}
#endif

static void clear_queries(void)
{
    for (unsigned i = 0; i < kSensorCount; ++i) {
        reset_sensor(i);
        gSensors[i].asked = 0;
        gSensors[i].suid = (MarbleSscSuid){0, 0};
    }
#if MARBLE_ALS_PROBE || MARBLE_ALS_BRIDGE
#if MARBLE_ALS_BRIDGE
    light_reset();
#endif
    for (unsigned i=0; i<kAuxLights; ++i) gLightAux[i]=(struct SensorQuery){.name=gLightAux[i].name};
    for (unsigned i=0; i<3; ++i)
        for (unsigned j=0; j<24; ++j) native_als_probe[i][j]=0;
#endif
    if (gSscPublication)
        native_ssc_stats[11] = native_ssc_stats[12] = native_ssc_stats[13] = 0;
    gControlReply = gControlFound = gProbeRound = 0;
    peer_node = peer_port = 0;
}

static void ssc_send_queries(void)
{
    QcomQrtr *q = sensor_qrtr();
    if (!q || !ensure_ssc_publication()) return;
    int index = q->hello_received ? qcom_qrtr_find_remote(q, MARBLE_SSC_SERVICE) : -1;
    native_ssc_stats[6] = index;
    if (index < 0) {
        if (peer_port) clear_queries();
        return;
    }
    if (peer_node != q->remote[index].node || peer_port != q->remote[index].port) {
        clear_queries();
        peer_node = q->remote[index].node;
        peer_port = q->remote[index].port;
    }
    for (unsigned i = 0; i < kSensorCount; ++i) {
        struct SensorQuery *sensor = &gSensors[i];
        uint8_t packet[256];
        if (!sensor->asked) {
            int n = marble_ssc_encode_suid_lookup(sensor->name, ++gSscTxn, packet, sizeof packet);
            if (n > 0 && !ssc_send(packet, (size_t)n)) {
                sensor->asked = 1;
                native_ssc_stats[1]++;
            } else { native_ssc_stats[5]++; break; }
        }
        if (!sensor->attr && (sensor->suid.low || sensor->suid.high)) {
            int n = marble_ssc_encode_attr_request(sensor->suid, ++gSscTxn, packet, sizeof packet);
            if (n > 0 && !ssc_send(packet, (size_t)n)) {
                sensor->attr = 1;
                native_ssc_stats[7]++;
            } else { native_ssc_stats[5]++; break; }
        }
        if (gCapture && sensor->attr && !sensor->requested) {
            int n = marble_ssc_encode_enable(sensor->suid, i >= 2, ++gSscTxn, packet, sizeof packet);
            if (n <= 0 || ssc_send(packet, (size_t)n)) { native_ssc_stats[5]++; break; }
            sensor->requested = 1;
        }
    }
#if MARBLE_ALS_PROBE || MARBLE_ALS_BRIDGE
    light_query();
#endif
}

// Called only on the SLPI GLINK owner thread. When the screen turns off,
// disable Gyroscope and 5 Hz CRGB light on SLPI and batch Accel at 150 ms so
// raise-to-wake stays responsive without waking the AP 100+ times/sec.
void marble_ssc_sync_display(void)
{
    if (!gCapture || !peer_port) return;
    const int want = __atomic_load_n(&gDesiredDisplayOn, __ATOMIC_ACQUIRE);
    if (want == gAppliedDisplayOn) return;
    uint8_t packet[256];
    int ok = 1;
    // Accel (index 0): 150 ms batching while screen off, real-time while screen on.
    if (gSensors[0].requested && (gSensors[0].suid.low || gSensors[0].suid.high)) {
        int n = want
            ? marble_ssc_encode_enable(gSensors[0].suid, 0, ++gSscTxn, packet, sizeof packet)
            : marble_ssc_encode_enable_batched(gSensors[0].suid, 150000u, ++gSscTxn, packet, sizeof packet);
        if (n <= 0 || ssc_send(packet, (size_t)n)) { native_ssc_stats[5]++; ok = 0; }
    }
    // Gyroscope (index 1): disabled during screen-off, re-enabled on wake.
    if (gSensors[1].requested && (gSensors[1].suid.low || gSensors[1].suid.high)) {
        int n = want
            ? marble_ssc_encode_enable(gSensors[1].suid, 0, ++gSscTxn, packet, sizeof packet)
            : marble_ssc_encode_disable(gSensors[1].suid, ++gSscTxn, packet, sizeof packet);
        if (n <= 0 || ssc_send(packet, (size_t)n)) { native_ssc_stats[5]++; ok = 0; }
    }
#if MARBLE_ALS_PROBE || MARBLE_ALS_BRIDGE
    for (unsigned i = 0; i < kAuxLights; ++i) {
        struct SensorQuery *q = &gLightAux[i];
        if (!q->requested || (!q->suid.low && !q->suid.high)) continue;
        int n = want
#if MARBLE_ALS_BRIDGE
            ? marble_ssc_encode_light_stream(q->suid, ++gSscTxn, packet, sizeof packet)
#else
            ? marble_ssc_encode_enable(q->suid, q->stream == 2, ++gSscTxn, packet, sizeof packet)
#endif
            : marble_ssc_encode_disable(q->suid, ++gSscTxn, packet, sizeof packet);
        if (n <= 0 || ssc_send(packet, (size_t)n)) { native_ssc_stats[5]++; ok = 0; }
    }
#endif
    if (ok) gAppliedDisplayOn = want;
}

// Called only by the GLINK owner, never from the snapshot thread. Alternate
// default and full-list requests for missing SUIDs. Never re-enable live streams.
void marble_ssc_probe(uint32_t *reply, uint32_t *found, uint32_t *round)
{
    if (gCapture && peer_port && gProbeRound < 30 && native_ssc_stats[12] != 15) {
        uint8_t packet[256];
        ++gProbeRound;
        for (unsigned i = 0; i < 7; ++i) {
            if (i < 4 ? (native_ssc_stats[12] & (1 << i)) : (gControlFound & (1u << (i-4)))) continue;
            const char *name = i < 4 ? gSensors[i].name : gControls[i-4];
            int n = marble_ssc_encode_lookup_mode(name, gProbeRound & 1, ++gSscTxn, packet, sizeof packet);
            if (n <= 0 || ssc_send(packet,(size_t)n)) { native_ssc_stats[5]++; break; }
            native_ssc_stats[1]++;
        }
    }
    *reply=gControlReply; *found=gControlFound; *round=gProbeRound;
}

static void ssc_event(void *ctx, MarbleSscSuid source, uint32_t id, uint64_t ticks,
                      const uint8_t *data, size_t length)
{
    (void)ctx;
    const MarbleSscSuid lookup = {MARBLE_SSC_SUID_LOOKUP_LOW, MARBLE_SSC_SUID_LOOKUP_HIGH};
#if MARBLE_ALS_PROBE || MARBLE_ALS_BRIDGE
    for (unsigned i=0; i<kAuxLights; ++i) {
        struct SensorQuery *q=&gLightAux[i];
        if (!q->attr || !same_suid(q->suid,source)) continue;
        volatile uint32_t *row=native_als_probe[i+1];
        row[22]=id;
        if (id==MARBLE_SSC_MSG_ATTR_EVENT && length) {
            if (marble_ssc_capabilities(data,length,&q->rate,&q->stream)) {++row[23];return;}
            row[1]=q->stream; row[2]=q->rate;
            if (!q->requested) row[0]=4;
        } else if (q->requested && id==MARBLE_SSC_MSG_STD_EVENT && length && ticks) {
            MarbleSscStdEvent ev;
            if (!marble_ssc_decode_std_event(data,length,&ev) && ev.count) {
                light_trace(i+1,&ev);
#if MARBLE_ALS_BRIDGE
                light_capture(&ev,ticks);
#endif
            }
            else ++row[23];
        } else if (id==130) ++row[23];
        return;
    }
#endif
    if (id == MARBLE_SSC_MSG_SUID_EVENT && same_suid(source, lookup)) {
        MarbleSscSuidEvent event;
        if (marble_ssc_decode_suid_event(data, length, &event)) { native_ssc_stats[4]++; return; }
#if MARBLE_ALS_PROBE || MARBLE_ALS_BRIDGE
        for (unsigned i=0; i<kAuxLights; ++i) {
            struct SensorQuery *q=&gLightAux[i];
            if (strcmp(event.data_type,q->name)) continue;
            MarbleSscSuid next=event.count ? event.suids[0] : (MarbleSscSuid){0,0};
            for (unsigned j=0; j<kSensorCount; ++j)
                if (same_suid(next,gSensors[j].suid)) next=(MarbleSscSuid){0,0};
            for (unsigned j=0;j<kAuxLights;++j)
                if (i!=j && same_suid(next,gLightAux[j].suid)) next=(MarbleSscSuid){0,0};
            if (!same_suid(q->suid,next)) {
#if MARBLE_ALS_BRIDGE
                light_reset();
#endif
                *q=(struct SensorQuery){.name=q->name,.asked=1,.suid=next};
                for (unsigned j=0;j<24;++j) native_als_probe[i+1][j]=0;
            }
            if (!q->attr) native_als_probe[i+1][0]=(next.low || next.high)?2:1;
            return;
        }
#endif
        native_ssc_stats[3]++;
        for (unsigned i = 0; i < 3; ++i) {
            if (strcmp(event.data_type,gControls[i])) continue;
            gControlReply |= 1u << i;
            if (event.count && (event.suids[0].low || event.suids[0].high)) gControlFound |= 1u << i;
            else gControlFound &= ~(1u << i);
            return;
        }
        for (unsigned i = 0; i < kSensorCount; ++i) {
            if (strcmp(event.data_type, gSensors[i].name)) continue;
            const int32_t bit = 1 << i;
            native_ssc_stats[11] |= bit;
            MarbleSscSuid next = event.count ? event.suids[0] : (MarbleSscSuid){0, 0};
            if (!same_suid(gSensors[i].suid, next)) {
                gSensors[i].suid = next;
                reset_sensor(i);
                native_ssc_stats[13] &= ~bit;
                if (next.low || next.high) native_ssc_stats[12] |= bit;
                else native_ssc_stats[12] &= ~bit;
            }
            return;
        }
    } else if (id == MARBLE_SSC_MSG_ATTR_EVENT && length) {
        for (unsigned i = 0; i < kSensorCount; ++i)
            if (gSensors[i].attr && same_suid(gSensors[i].suid, source)) {
                if (marble_ssc_capabilities(data,length,&gSensors[i].rate,&gSensors[i].stream)) {
                    native_ssc_stats[4]++; return;
                }
                native_ssc_stats[8]++;
                native_ssc_stats[13] |= 1 << i;
                return;
            }
    } else if (id == MARBLE_SSC_MSG_STD_EVENT || id == MARBLE_SSC_MSG_PROX_EVENT ||
               id == MARBLE_SSC_MSG_PROX_RECURRENT) {
        for (unsigned i = 0; i < kSensorCount; ++i) {
            if (!gSensors[i].requested || !same_suid(gSensors[i].suid, source)) continue;
            volatile int32_t *slot = &native_ssc_samples[i * 7];
            const uint64_t previous = (uint32_t)slot[1] | (uint64_t)(uint32_t)slot[2] << 32;
            if (!length || !ticks || ticks <= previous || ((i == 3) != (id != MARBLE_SSC_MSG_STD_EVENT))) {
                native_ssc_stats[4]++; return;
            }
            int32_t values[3] = {0};
            unsigned count = i == 2 ? 1 : 3;
            if (id == MARBLE_SSC_MSG_STD_EVENT) {
                MarbleSscStdEvent event;
                if (marble_ssc_decode_std_event(data, length, &event) || event.count < count) {
                    native_ssc_stats[4]++; return;
                }
#if MARBLE_ALS_PROBE || MARBLE_ALS_BRIDGE
                if (i==2) {
                    native_als_probe[0][0]=5;
                    native_als_probe[0][1]=gSensors[i].stream;
                    native_als_probe[0][2]=gSensors[i].rate;
                    light_trace(0,&event);
                }
#endif
                for (unsigned value = 0; value < count; ++value) {
                    int64_t v = event.value_milli[value];
                    if (!event.valid[value] || v > INT32_MAX || v < INT32_MIN || (i == 2 && v < 0)) {
                        native_ssc_stats[4]++; return;
                    }
                    values[value] = (int32_t)v;
                }
            } else {
                MarbleSscProxEvent event;
                if (marble_ssc_decode_prox_event(data, length, &event)) { native_ssc_stats[4]++; return; }
                values[0] = event.near;
                values[1] = event.distance;
                values[2] = event.accuracy;
            }
            publish_sample(i, id, ticks, values, count);
            native_ssc_stats[14]++;
            return;
        }
    } else if (id == 130) native_ssc_stats[4]++;
}

static void ssc_receive(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from,
                        const uint8_t *data, uint32_t length)
{
    (void)context; (void)q; (void)port;
    MarbleSscQmi msg;
    if (q != sensor_qrtr() || !peer_port || node != peer_node || from != peer_port ||
        marble_ssc_parse_qmi(data, length, &msg)) { native_ssc_stats[4]++; return; }
    native_ssc_stats[2]++;
    if (msg.type == 2 && msg.message == MARBLE_SSC_MSG_CONTROL) {
        uint16_t n = 0;
        const uint8_t *v = marble_ssc_qmi_tlv(&msg, 2, &n);
        if (!v || n != 4) { native_ssc_stats[4]++; return; }
        native_ssc_stats[9]++;
        if (v[0] || v[1]) native_ssc_stats[10] = v[2] | (v[3] << 8);
        v = marble_ssc_qmi_tlv(&msg, 0x11, &n);
        if (v && n == 4) native_ssc_stats[15] = (int32_t)((uint32_t)v[0] | ((uint32_t)v[1] << 8) |
                                             ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24));
    } else if (marble_ssc_decode_report(&msg, ssc_event, NULL) < 0) native_ssc_stats[4]++;
}

#if defined(MARBLE_IOS27) && defined(KERNEL)
extern void marble_motion_notify(void);
#endif
static void publish(void)
{
    if (!gSscPublication) return;
    __atomic_fetch_add(&gSscPublication->generation, 1, __ATOMIC_ACQ_REL);
    for (unsigned i = 0; i < 16; ++i) {
        __atomic_store_n(&gSscPublication->words[i], (uint32_t)native_qrtr_stats[i], __ATOMIC_RELAXED);
        __atomic_store_n(&gSscPublication->words[i+16], (uint32_t)native_ssc_stats[i], __ATOMIC_RELAXED);
    }
    for (unsigned i = 0; i < kSensorCount; ++i) {
        MarbleSscSuid id = gSensors[i].suid;
        uint32_t w[4] = {(uint32_t)id.low, (uint32_t)(id.low >> 32), (uint32_t)id.high, (uint32_t)(id.high >> 32)};
        for (unsigned k = 0; k < 4; ++k) __atomic_store_n(&gSscPublication->words[32+4*i+k], w[k], __ATOMIC_RELAXED);
    }
    QcomQrtr *sq = sensor_qrtr();
    for (unsigned i = 0; i < 32; ++i)
        __atomic_store_n(&gSscPublication->words[48+i], (sq && i < sq->remote_count) ? sq->remote[i].service : 0, __ATOMIC_RELAXED);
    unsigned mask = 0;
    for (unsigned i = 0; i < kSensorCount; ++i) mask |= (unsigned)gSensors[i].requested << i;
    for (unsigned i = 0; i < 28; ++i)
        __atomic_store_n(&gSscPublication->words[80+i], (uint32_t)native_ssc_samples[i], __ATOMIC_RELAXED);
    __atomic_store_n(&gSscPublication->words[108], mask, __ATOMIC_RELAXED);
    __atomic_store_n(&gSscPublication->words[109], sq ? sq->remote_count : 0, __ATOMIC_RELAXED);
    uint32_t streams = 0;
    for (unsigned i = 0; i < kSensorCount; ++i) {
        __atomic_store_n(&gSscPublication->words[110+i], gSensors[i].rate, __ATOMIC_RELAXED);
        streams |= gSensors[i].stream << (8*i);
    }
    __atomic_store_n(&gSscPublication->words[114], streams, __ATOMIC_RELAXED);
    __atomic_fetch_add(&gSscPublication->generation, 1, __ATOMIC_RELEASE);
#if defined(MARBLE_IOS27) && defined(KERNEL)
    // Coalesce gyro with the next acceleration report. Prox and ALS are immediate.
    static uint32_t last[3];
    const uint32_t a=native_ssc_samples[0],l=native_ssc_samples[14],p=native_ssc_samples[21];
    if (a!=last[0] || l!=last[1] || p!=last[2]) {
        last[0]=a;last[1]=l;last[2]=p;marble_motion_notify();
    }
#endif
}

static void counters(void)
{
    QcomQrtr *q = &gQrtr;
    native_qrtr_stats[1] = (int32_t)q->rx_packets;
    native_qrtr_stats[2] = (int32_t)q->rx_data;
    native_qrtr_stats[3] = (int32_t)q->rx_bad;
    native_qrtr_stats[4] = (int32_t)q->tx_packets;
    native_qrtr_stats[5] = (int32_t)q->tx_refused;
    native_qrtr_stats[8] = q->hello_received ? (int32_t)q->remote_node : -1;
    native_qrtr_stats[9] = (int32_t)q->remote_count;
    native_qrtr_stats[12] = (int32_t)q->rx_unrouted;
    if (q->hello_received && native_qrtr_stats[0] == 2) native_qrtr_stats[0] = 3;
    ssc_send_queries();
    unsigned at = 0;
    const unsigned cap = sizeof native_qrtr_text;
    for (uint32_t i = 0; i < q->remote_count && at + 4 < cap; ++i) {
        if (at) native_qrtr_text[at++] = ' ';
        hex(native_qrtr_text, &at, cap, q->remote[i].service);
        if (at + 1 < cap) native_qrtr_text[at++] = ':';
        hex(native_qrtr_text, &at, cap, q->remote[i].instance);
    }
    native_qrtr_text[at] = 0;
    publish();
}

static void locator(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length)
{
    (void)context;
    uint8_t answer[480];
    QcomQmiMessage m;
    uint32_t size = 0;
    native_qrtr_stats[6]++;
    if (!qcom_qmi_parse(data, length, &m)) {
        const uint8_t *name = qcom_qmi_tlv(&m, 0x01, &size);
        if (name) native_qrtr_stats[13] = (int32_t)(size | (size ? (uint32_t)name[0] << 8 : 0));
    }
    const uint32_t n = qcom_servloc_answer(kDomains, sizeof kDomains / sizeof kDomains[0], data, length, answer, sizeof answer);
    if (n && !qcom_qrtr_send_data(q, port, node, from, answer, n)) native_qrtr_stats[7]++;
}

/* Stock slpir/slpius.jsn: notifier instance 90, sensor_pd. Only the
 * SLPI QRTR owner touches the endpoint. The snapshot thread reads one word. */
enum { kPdrPort=3, kPdrUp=4 };
static const char kSensorPath[] = "msm/slpi/sensor_pd";
static uint32_t pdNode, pdPort, pdStatus;
static uint16_t pdTxn, pdRegistration;
static void pd_status(unsigned state, unsigned detail) {
    __atomic_store_n(&pdStatus, 0x53000000u | ((detail & 0xffffu)<<8) | state, __ATOMIC_RELEASE);
}
uint32_t marble_slpi_pd_status(void) { return __atomic_load_n(&pdStatus,__ATOMIC_ACQUIRE); }
static void pd_clear(void) {
    pdNode=pdPort=pdRegistration=0;
    pd_status(0,0);
}
static uint16_t pd_next(void) {
    if (!++pdTxn) ++pdTxn;
    return pdTxn;
}
static void pd_discover(QcomQrtr *q) {
    if (!gCapture) return;
    int target=-1;
    for (unsigned i=0; i<q->remote_count; ++i) {
        if (q->remote[i].service!=0x42 || q->remote[i].node!=q->remote_node) continue;
        if ((q->remote[i].instance>>8)==90) { target=(int)i; break; }
        if (!pdPort) pd_status(1,q->remote[i].instance);
    }
    if (target<0 || !q->hello_received) {
        if (pdPort) pd_clear();
        return;
    }
    if (pdPort==q->remote[target].port && pdNode==q->remote[target].node) return;
    pd_clear();
    enum { n=sizeof kSensorPath-1 };
    uint16_t tx=pd_next();
    uint8_t req[14+n]={0,(uint8_t)tx,(uint8_t)(tx>>8),0x20,0,7+n,0,1,1,0,1,2,n,0};
    memcpy(req+14,kSensorPath,n);
    if (qcom_qrtr_send_data(q,kPdrPort,q->remote[target].node,q->remote[target].port,req,sizeof req)) {
        pd_status(7,0); return;
    }
    pdNode=q->remote[target].node; pdPort=q->remote[target].port; pdRegistration=tx;
    pd_status(2,q->remote[target].instance);
}
static void pd_receive(void *ctx,QcomQrtr *q,uint32_t local,uint32_t node,uint32_t from,
                       const uint8_t *data,uint32_t length) {
    (void)ctx;
    QcomQmiMessage m;
    if (local!=kPdrPort || !pdPort || node!=pdNode || from!=pdPort ||
        qcom_qmi_parse(data,length,&m) || m.length!=length-QCOM_QMI_HEADER) return;
    uint32_t bytes=0;
    const uint8_t *state;
    if (m.type==QCOM_QMI_RESPONSE && m.message==0x20 && pdRegistration && m.transaction==pdRegistration) {
        const uint8_t *rc=qcom_qmi_tlv(&m,2,&bytes);
        if (!rc || bytes!=4) return;
        pdRegistration=0;
        if (rc[0] || rc[1]) { pd_status(6,rc[2]|(rc[3]<<8)); return; }
        state=qcom_qmi_tlv(&m,0x10,&bytes);
        if (!state || bytes!=4) { pd_status(5,0); return; }
    } else if (m.type==QCOM_QMI_INDICATION && m.message==0x22) {
        enum { n=sizeof kSensorPath-1 };
        const uint8_t *path=qcom_qmi_tlv(&m,2,&bytes);
        if (!path || bytes!=n || memcmp(path,kSensorPath,n)) return;
        const uint8_t *tid=qcom_qmi_tlv(&m,3,&bytes);
        if (!tid || bytes!=2) return;
        state=qcom_qmi_tlv(&m,1,&bytes);
        if (!state || bytes!=4) return;
        uint16_t tx=pd_next();
        uint8_t ack[15+n]={0,(uint8_t)tx,(uint8_t)(tx>>8),0x23,0,8+n,0,1,n,0};
        memcpy(ack+10,kSensorPath,n);
        ack[10+n]=2; ack[11+n]=2; ack[13+n]=tid[0]; ack[14+n]=tid[1];
        pdRegistration=0; /* a delayed register reply cannot supersede an indication */
        if (qcom_qrtr_send_data(q,kPdrPort,node,from,ack,sizeof ack)) { pd_status(7,0x23); return; }
    } else return;
    uint32_t value=(uint32_t)state[0]|((uint32_t)state[1]<<8)|((uint32_t)state[2]<<16)|((uint32_t)state[3]<<24);
    pd_status(value==0x1fffffff?kPdrUp:value==0x0fffffff?3:5,value>>16);
}

static void linkState(void *context, int up)
{
    QrtrLink *link = (QrtrLink *)context;
    if (!link) link = &gAdspLink;
    QcomQrtr *q = link->q;
    if (link->slpi) pd_clear();
    if (up) {
        if (link->slpi) {
            q->hello_sent = q->hello_received = 0;
            q->remote_count = 0;
            q->remote_node = QCOM_QRTR_NODE_BROADCAST;
            clear_queries();
            if (ensure_ssc_publication()) native_ssc_stats[0] = 1;
            qcom_qrtr_start(q);
            ssc_send_queries();
            publish();
            return;
        }
        native_qrtr_stats[10]++;
        /* a fresh link: forget the old one's hello and services, keep ours */
        q->hello_sent = q->hello_received = 0;
        q->remote_count = 0;
        q->remote_node = QCOM_QRTR_NODE_BROADCAST;
        native_qrtr_stats[0] = 2;
        qcom_qrtr_start(q);
    } else {
        if (link->slpi) {
            if (ensure_ssc_publication()) native_ssc_stats[0] = 0;
            native_ssc_stats[6] = -1;
            q->hello_received = q->remote_count = 0;
            clear_queries();
            publish();
            return;
        }
        native_qrtr_stats[11]++;
        native_qrtr_stats[0] = 1;
        q->hello_received = q->remote_count = 0;
    }
    counters();
}

static void linkReceive(void *context, const uint8_t *data, uint32_t length)
{
    QrtrLink *link = (QrtrLink *)context;
    if (!link) link = &gAdspLink;
    qcom_qrtr_receive(link->q, data, length);
    if (link->slpi) {
        pd_discover(link->q);
        ssc_send_queries();
        publish();
        return;
    }
    counters();
}

void marble_qrtr_start(void)
{
    static const MarbleAdspClient client = {linkState, linkReceive};
    ensure_ssc_publication();
    qcom_qrtr_init(&gQrtr, kLocalNode, send, &gAdspLink);
    qcom_qrtr_add_service(&gQrtr, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, kLocatorPort, locator, NULL);
    qcom_qrtr_add_endpoint(&gQrtr, kSscPort, ssc_receive, NULL);
    gChannel = marble_adsp_channel("IPCRTR", 2048, 8, 0, &client, NULL);
    gAdspLink.channel = gChannel;
    native_qrtr_stats[0] = gChannel ? 1 : -1;
}

void marble_qrtr_slpi_start(void)
{
    static const MarbleAdspClient client = {linkState, linkReceive};
    if (!gSlpiQrtrRuntime) {
#if defined(KERNEL)
        gSlpiQrtrRuntime = (SlpiQrtrRuntime *)IOMallocZero(sizeof(*gSlpiQrtrRuntime));
#else
        gSlpiQrtrRuntime = &gHostSlpiRuntime;
#endif
        if (!gSlpiQrtrRuntime) { native_qrtr_stats[0] = -3; return; }
        gSlpiQrtrRuntime->link.q = &gSlpiQrtrRuntime->qrtr;
        gSlpiQrtrRuntime->link.slpi = 1;
    }
    qcom_qrtr_init(&gSlpiQrtrRuntime->qrtr, kLocalNode, send, &gSlpiQrtrRuntime->link);
    qcom_qrtr_add_service(&gSlpiQrtrRuntime->qrtr, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, kLocatorPort, locator, NULL);
    qcom_qrtr_add_endpoint(&gSlpiQrtrRuntime->qrtr, kSscPort, ssc_receive, NULL);
    qcom_qrtr_add_endpoint(&gSlpiQrtrRuntime->qrtr, kPdrPort, pd_receive, NULL);
    gSlpiQrtrRuntime->channel = marble_slpi_channel("IPCRTR", 0x4400, 8, 0, &client, &gSlpiQrtrRuntime->link);
    gSlpiQrtrRuntime->link.channel = gSlpiQrtrRuntime->channel;
    if (!gSlpiQrtrRuntime->channel) native_qrtr_stats[0] = -2;
}
