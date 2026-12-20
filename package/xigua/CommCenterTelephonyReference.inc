/* SPDX-License-Identifier: BSD-2-Clause-Patent */
// Each subscription is queried on an isolated QRTR client. DEL_CLIENT
// releases these bindings without changing the Apple clients or DDS.
namespace {
enum TelephonyReply { ReadImei, BindSubscription, ReadDmsSubscription, ReadRegistration, ReadServices,
                      ReadEnabled, ReadSmsReady, ReadSmsCenter };

struct TelephonyQuery {
    unsigned service;
    uint16_t message;
    TelephonyReply reply;
    uint8_t subscription;
};

constexpr TelephonyQuery kTelephonyQueries[] = {
    {0x02, 0x25, ReadImei, 0},
    {0x02, 0x54, BindSubscription, 2}, {0x02, 0x55, ReadDmsSubscription, 2},
    {0x02, 0x25, ReadImei, 2},
    {0x21, 0x33, BindSubscription, 0}, {0x21, 0x20, ReadRegistration, 0}, {0x21, 0x21, ReadServices, 0},
    {0x21, 0x33, BindSubscription, 1}, {0x21, 0x20, ReadRegistration, 1}, {0x21, 0x21, ReadServices, 1},
    {0x12, 0x98, BindSubscription, 0}, {0x12, 0x90, ReadEnabled, 0},
    {0x12, 0x98, BindSubscription, 1}, {0x12, 0x90, ReadEnabled, 1},
    {0x05, 0x4c, BindSubscription, 0}, {0x05, 0x5c, ReadSmsReady, 0}, {0x05, 0x34, ReadSmsCenter, 0},
    {0x05, 0x4c, BindSubscription, 1}, {0x05, 0x5c, ReadSmsReady, 1}, {0x05, 0x34, ReadSmsCenter, 1},
};
constexpr unsigned kTelephonyProbeCount = sizeof kTelephonyQueries / sizeof *kTelephonyQueries;

struct TelephonyProbe {
    unsigned next, extra_scans;
    uint16_t transaction = 0x8d00;
    int slot = -1;
    unsigned node, port, start_at, deadline;
    bool pending;
};
TelephonyProbe bb_telephony_probe;

static bool bb_telephony_flag(const char *name)
{
    DTEntry chosen;
    const void *value = nullptr;
    unsigned bytes = 0;
    uint32_t enabled = 0;
    if (SecureDTLookupEntry(nullptr, "/chosen", &chosen) == kSuccess &&
        SecureDTGetProperty(chosen, name, &value, &bytes) == kSuccess &&
        value && bytes == sizeof(enabled)) memcpy(&enabled, value, sizeof(enabled));
    return enabled == 1;
}

static void bb_telephony_advance(bool skip_subscription)
{
    auto &p = bb_telephony_probe;
    if (skip_subscription) {
        do { ++p.next; }
        while (p.next < kTelephonyProbeCount && kTelephonyQueries[p.next].reply != BindSubscription);
    } else {
        ++p.next;
    }
    if (p.slot >= 0 && (p.next == kTelephonyProbeCount || kTelephonyQueries[p.next].reply == BindSubscription)) {
        cbq_client_free(&bb_qmux, unsigned(p.slot));
        p.slot = -1;
    }
    p.pending = false;
}

static int bb_telephony_field(const uint8_t *sdu, uint32_t len, unsigned type, unsigned width)
{
    uint32_t bytes = 0;
    const auto *value = cbd_find(sdu, len, type, &bytes);
    if (!value || bytes != width) return -1;
    if (width == 1) return value[0];
    return static_cast<int>(cbd_rd32(value));
}

static bool bb_telephony_reference_reply(const cbq_result &r, const uint8_t *sdu, uint32_t len)
{
    auto &p = bb_telephony_probe;
    if (!p.pending || r.local_port != CBQ_PORT_BASE + unsigned(p.slot)) return false;
    const auto &query = kTelephonyQueries[p.next];
    if (len < 14 || sdu[0] != CBQ_QMI_RESPONSE || cbd_rd16(sdu + 1) != p.transaction ||
        cbd_rd16(sdu + 3) != query.message || cbd_rd16(sdu + 5) != len - 7 ||
        !cbd_sdu_ok(sdu, len)) return true;

    const unsigned error = cbd_error(sdu, len);
    unsigned sub = query.subscription;
    bool skip_subscription = query.reply == BindSubscription && error;
    switch (query.reply) {
    case ReadImei: {
        uint32_t bytes = 0;
        const auto *imei = cbd_find(sdu, len, 0x11, &bytes);
        printf("XIGUA telephony read: DMS IDs error=%u imei_present=%u bytes=%u\n",
               error, imei != nullptr, bytes);
        if (sub == 2) {
            bool valid = !error && imei && bytes == 15;
            for (unsigned i = 0; valid && i < bytes; ++i)
                valid = imei[i] >= '0' && imei[i] <= '9';
            printf("XIGUA DMS bound readback: subscription=%u result=%u imei_valid=%u\n",
                   sub, error, valid);
        }
        break;
    }
    case ReadDmsSubscription: {
        const auto actual = bb_telephony_field(sdu, len, 0x10, 4);
        skip_subscription = error || actual != int(sub);
        printf("XIGUA DMS bound readback: expected=%u actual=%d result=%u\n",
               sub, actual, error);
        break;
    }
    case BindSubscription:
        printf("XIGUA telephony read: bind service=%u subscription=%u error=%u\n", query.service, sub, error);
        break;
    case ReadRegistration: {
        const int registration = bb_telephony_field(sdu, len, 0x12, 4);
        const int technology = bb_telephony_field(sdu, len, 0x14, 4);
        printf("XIGUA telephony read: IMSA subscription=%u error=%u registration=%d technology=%d\n",
               sub, error, registration, technology);
        break;
    }
    case ReadServices: {
        const int voice = bb_telephony_field(sdu, len, 0x11, 4);
        printf("XIGUA telephony read: IMSA subscription=%u error=%u sms=%d voice=%d\n",
               sub, error, bb_telephony_field(sdu, len, 0x10, 4), voice);
        break;
    }
    case ReadEnabled:
        printf("XIGUA telephony read: IMSS subscription=%u error=%u voice=%d registration=%d sms=%d\n",
               sub, error, bb_telephony_field(sdu, len, 0x11, 1), bb_telephony_field(sdu, len, 0x19, 1),
               bb_telephony_field(sdu, len, 0x1b, 1));
        break;
    case ReadSmsReady:
        printf("XIGUA telephony read: WMS subscription=%u error=%u ready=%d\n",
               sub, error, bb_telephony_field(sdu, len, 0x11, 4));
        break;
    case ReadSmsCenter:
        printf("XIGUA telephony read: WMS SMSC subscription=%u error=%u\n", sub, error);
        break;
    }
    bb_telephony_advance(skip_subscription);
    return true;
}

extern "C" void xigua_audio_modem_call_state(uint32_t state) __attribute__((weak_import));
extern "C" void xigua_audio_modem_call_list(const uint32_t *, uint32_t count) __attribute__((weak_import));
enum class VoiceBindingState : uint8_t { Unbound, Pending, Confirmed };

struct VoiceBinding {
    uint32_t node;
    uint32_t port;
    uint32_t deadline_ms;
    uint16_t transaction;
    uint8_t sub;
    VoiceBindingState state;
};

static VoiceBinding bb_voice_bindings[XIGUA_BB_QRTR_LIFETIME_PORTS];
static uint32_t bb_voice_sub_calls[2][16 * 3];
static unsigned bb_voice_sub_count[2];

static VoiceBinding *bb_voice_binding(const cbq_result &r)
{
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    return r.service == 9 && r.channel != CBQ_INTERNAL && slot < XIGUA_BB_QRTR_LIFETIME_PORTS
        ? &bb_voice_bindings[slot] : nullptr;
}

static void bb_voice_bind_sent(const cbq_result &r, const uint8_t *original, const uint8_t *wire)
{
    auto *binding = bb_voice_binding(r);
    if (!binding || r.len < CBQ_SDU_HDR || cbd_rd16(original + 3) != 0x44) return;
    *binding = {};
    static int enabled = -1;
    if (enabled < 0) enabled = bb_telephony_flag("xigua-modem-owned-voice-status");
    if (enabled && r.len == 11 && wire[7] == 1 && cbd_rd16(wire + 8) == 1 && wire[10] <= 1) {
        *binding = {r.node, r.port, bb_now_ms() + 2000, cbd_rd16(wire + 1), wire[10], VoiceBindingState::Pending};
    }
}

static void bb_voice_peer_removed(uint32_t node, uint32_t port)
{
    bool confirmed = false;
    for (auto &binding : bb_voice_bindings)
        if (binding.node == node && binding.port == port) {
            confirmed = confirmed || binding.state == VoiceBindingState::Confirmed;
            binding = {};
        }
    if (confirmed) {
        bb_voice_sub_count[0] = bb_voice_sub_count[1] = 0;
        if (xigua_audio_modem_call_list) xigua_audio_modem_call_list(nullptr, 0);
    }
}

// Confirmed VOICE clients for either subscription carry the physical USIMs' call states.
// The stock Eureka driver routes modem-owned speech through its GSM formatter
// and its ordinary voice branch. Keep protocol state and media owned by MPSS.
static void bb_voice_status_reply(const cbq_result &r, uint32_t node, uint32_t port,
                                  uint8_t *sdu, uint32_t size)
{
    auto *binding = bb_voice_binding(r);
    if (!binding || binding->state == VoiceBindingState::Unbound ||
        binding->node != node || binding->port != port ||
        size < CBQ_SDU_HDR || cbd_rd16(sdu + 5) != size - CBQ_SDU_HDR || !cbd_sdu_ok(sdu, size))
        return;
    const unsigned message = cbd_rd16(sdu + 3);
    if (sdu[0] == CBQ_QMI_RESPONSE && message == 0x44) {
        if (binding->state == VoiceBindingState::Pending && cbd_rd16(sdu + 1) == binding->transaction) {
            const bool confirmed = int32_t(bb_now_ms() - binding->deadline_ms) < 0 && !cbd_error(sdu, size);
            binding->state = confirmed ? VoiceBindingState::Confirmed : VoiceBindingState::Unbound;
        }
        return;
    }
    if (binding->state != VoiceBindingState::Confirmed || sdu[0] != CBQ_QMI_INDICATION || message != 0x2e)
        return;
    unsigned bytes = 0;
    auto *calls = const_cast<uint8_t *>(cbd_find(sdu, size, 1, &bytes));
    if (!calls || !bytes || calls[0] > 16 || bytes != 1u + 7u * calls[0]) return;

    // Publish the merged ordinary-VoLTE/VoNR call list across both subscriptions before
    // formatter adaptation so an empty list on the idle SIM never clears an active call.
    if (xigua_audio_modem_call_list) {
        const unsigned sub = binding->sub < 2 ? binding->sub : 0;
        unsigned count = 0;
        for (unsigned i = 0; i < calls[0]; ++i) {
            const auto *call = calls + 1 + 7 * i;
            if (call[2] != 2 || (call[4] != 4 && call[4] != 8)) continue;
            bb_voice_sub_calls[sub][count * 3] = call[0] | (sub << 8);
            bb_voice_sub_calls[sub][count * 3 + 1] = call[1];
            bb_voice_sub_calls[sub][count * 3 + 2] = call[3];
            ++count;
        }
        bb_voice_sub_count[sub] = count;
        uint32_t merged[16 * 3] = {};
        unsigned total = 0;
        for (unsigned s = 0; s < 2 && total < 16; ++s) {
            for (unsigned i = 0; i < bb_voice_sub_count[s] && total < 16; ++i) {
                merged[total * 3] = bb_voice_sub_calls[s][i * 3];
                merged[total * 3 + 1] = bb_voice_sub_calls[s][i * 3 + 1];
                merged[total * 3 + 2] = bb_voice_sub_calls[s][i * 3 + 2];
                ++total;
            }
        }
        xigua_audio_modem_call_list(merged, total);
    }

    // QMI VOICE All Call Status TLV 1 has seven bytes per call. Apply the
    // compatibility convention only to ordinary LTE (4) / NR (8) voice-over-IP (2).
    // Emergency, supplementary, non-LTE and other call types keep their fields.
    for (unsigned i = 0; i < calls[0]; ++i) {
        auto *call = calls + 1 + 7 * i;
        if (call[2] != 2 || (call[4] != 4 && call[4] != 8)) continue;
        if (!xigua_audio_modem_call_list && xigua_audio_modem_call_state)
            xigua_audio_modem_call_state(call[1]);
        const unsigned mode = call[4];
        call[2] = 0;
        call[4] = 2;
        static unsigned reports;
        if (reports++ < 48)
            printf("XIGUA VOICE formatter trial: sub=%u call=%u state=%u modem_mode=%u formatter_mode=2 modem_type=2 formatter_type=0\n",
                   binding->sub, call[0], call[1], mode);
    }
}

static void bb_telephony_reference_poll()
{
    static int enabled = -1;
    if (enabled < 0) enabled = bb_telephony_flag("xigua-telephony-reference");
    auto &p = bb_telephony_probe;
    if (!enabled) return;
    const unsigned now = bb_now_ms();
    if (p.next == kTelephonyProbeCount) {
        if (p.extra_scans >= 2) return;
        ++p.extra_scans;
        p.next = 0;
        p.start_at = now + 45000;
    }
    if (!p.start_at) {
        if (bb_pci_bootstage != 3) return;
        p.start_at = now + 12000;
    }
    if (int32_t(now - p.start_at) < 0) return;
    const auto &query = kTelephonyQueries[p.next];

    if (p.pending) {
        if (int32_t(now - p.deadline) < 0) return;
        printf("XIGUA telephony read: timeout service=%u message=%x\n", query.service, query.message);
        bb_telephony_advance(true);
        return;
    }
    if (query.service == 0x02 && query.reply == BindSubscription) {
        static int readback_enabled = -1;
        if (readback_enabled < 0) readback_enabled = bb_telephony_flag("xigua-dms-bound-readback");
        if (!readback_enabled) {
            bb_telephony_advance(true);
            return;
        }
    }
    const auto *peer = cbq_server_find(&bb_qmux, query.service);
    if (!peer || (p.slot >= 0 && (p.node != peer->node || p.port != peer->port))) {
        printf("XIGUA telephony read: QRTR peer unavailable service=%u\n", query.service);
        bb_telephony_advance(true);
        return;
    }
    if (p.slot < 0) {
        p.slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, query.service);
        if (p.slot < 0) { p.next = kTelephonyProbeCount; return; }
        p.node = peer->node;
        p.port = peer->port;
    }

    const unsigned payload = query.reply != BindSubscription ? 0 : query.service == 5 ? 1 : 4;
    const uint8_t type = query.service == 0x21 ? 0x10 : 0x01;
    uint8_t request[14] = {CBQ_QMI_REQUEST, 0, 0, 0, 0, uint8_t(payload ? 3 + payload : 0), 0,
        type, uint8_t(payload), 0, query.subscription, 0, 0, 0};
    cbq_wr16(request + 1, ++p.transaction);
    cbq_wr16(request + 3, query.message);
    if (!bb_queue_tx(CBQ_PORT_BASE + unsigned(p.slot), p.node, p.port, request,
                     CBQ_SDU_HDR + request[5])) {
        bb_telephony_advance(true);
        return;
    }
    p.pending = true;
    p.deadline = now + 3000;
}
}
