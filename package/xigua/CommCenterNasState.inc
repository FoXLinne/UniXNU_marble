/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Dual-subscription shared NAS multiplexer.
 * Keeps at most two internal MPSS NAS clients (one per physical subscription)
 * so iOS 27 CommCenter's 16+ concurrent NAS clients never exhaust MPSS QMI_NAS
 * client slots and each SIM's registration, signal and selection stay isolated.
 * The MPSS worker owns this client and all state under bb_lock. */
#include "QcomModemServiceState.h"
#include "XiguaNasControlLifetime.h"
#include "XiguaNasPlmnName.h"
#include "XiguaNasImsPref.h"
#include "XiguaBasebandControlContext.h"

namespace {
constexpr unsigned kNasRegisterEvents = 3, kNasSystemIndication = 0x4e;
constexpr unsigned kNasRegisterSystem = 0x18, kNasRegisterSignal = 0x19;
constexpr unsigned kNasGetSignal = 0x4f, kNasSignalIndication = 0x51;
constexpr uint32_t kNasReadTimeout = 3000, kNasRetry = 5000, kNasRefresh = 15000;
constexpr uint32_t kNasIndicationFresh = 10000;
constexpr unsigned kNasLteSignalTlv = 0x14, kNasNrSignalTlv = 0x17;
constexpr unsigned kNasInformationUnavailable = 74;
constexpr uint16_t kNasRelayBase = 0x9000;
constexpr unsigned kNasRegisterServing = 0x13, kNasServingSystem = 0x24;
constexpr unsigned kNasRegisterOperatorName = 0x1e, kNasGetOperatorName = 0x39;
constexpr unsigned kNasOperatorNameIndication = 0x40, kNasGetPlmnName = 0x44;

struct NasStateClient {
    uint16_t subscribe_txn, signal_subscribe_txn, bind_txn;
    uint8_t sub;
    bool explicit_bind;
    bool subscribed, bound_secondary, signal_client, serving_subscribed, operator_name_subscribed;
    bool ims_pref_subscribed;
    bool requests_logical_primary, signal_proxied;
    uint32_t signal_delivered, signal_subscribe_ms, system_delivered, serving_delivered;
    uint32_t operator_name_delivered, ims_pref_delivered;
};
struct NasRelay {
    uint16_t modem_txn, host_txn, message;
    uint16_t slot;
    uint8_t sub;
    uint32_t sent_ms;
};
struct NasSubOwner {
    QmNasClient client;
    uint64_t epoch;
    uint32_t due, deadline;
    uint16_t serial;
    uint8_t bind_attempts, register_attempts, refresh_timeouts, opname_attempts;
    bool pending, registered, register_pending, opname_pending, opname_queried, register_without_opname;
    bool syspref_pending, syspref_queried, syspref_set_pending, syspref_applied;
    bool plmn_valid;
    uint8_t plmn_pcs, opname_pcs;
    uint16_t plmn_mcc, plmn_mnc, opname_mcc, opname_mnc;
    uint32_t system_time, signal_time, serving_time, operator_name_time, ims_pref_time;
    uint32_t signal_sequence, system_sequence, serving_sequence, operator_name_sequence, ims_pref_sequence;
    unsigned system_size, signal_size, serving_size, operator_name_size, ims_pref_size;
    uint8_t system_indication[2048], signal_indication[128], serving_indication[256];
    uint8_t operator_name_indication[512];
    uint8_t ims_pref_indication[32];
    XiguaNasImsPrefState ims_pref;
    uint32_t serving_reports;
};
struct NasStateRefresh {
    NasSubOwner owners[2];
    NasStateClient hosts[XIGUA_BB_QRTR_LIFETIME_PORTS];
    NasRelay relay[64];
    uint16_t relay_serial = kNasRelayBase;
};
static NasStateRefresh bb_nas_state;
static uint8_t bb_nas_nr_ps_promoted[2];
static uint8_t bb_nas_client_sub[XIGUA_BB_QRTR_LIFETIME_PORTS];
static XiguaBasebandControlContext bb_native_control;
void bb_native_boot_context_updated(uint32_t now);
void bb_native_power_context_updated(uint32_t now);

bool bb_nas_control_ready(uint32_t now)
{
    // MPSS control admission is independent of packet/WDA readiness and works
    // in both 1:1 dual-SIM mode and legacy single-SIM alias mode.
    const XiguaNasControlOwner owner = {bb_native_control.epoch,
        bb_native_control.deadline_ms <= UINT32_MAX ? (uint32_t)bb_native_control.deadline_ms : 0,
        bb_native_control.admitted, 1u, 1u};
    return xigua_nas_control_ready(owner, now);
}

unsigned bb_nas_host_sub(unsigned slot)
{
    if (bb_xigua_alias_allowed()) return 1u;
    return slot < XIGUA_BB_QRTR_LIFETIME_PORTS && bb_nas_state.hosts[slot].sub == 1 ? 1u : 0u;
}

bool bb_nas_owner_active(unsigned sub)
{
    if (sub >= 2) return false;
    const auto &o = bb_nas_state.owners[sub];
    const auto *peer = cbq_server_find(&bb_qmux, kNasService);
    return bb_nas_control_ready(bb_now_ms()) && o.epoch == bb_native_control.epoch &&
        o.client.local_port && o.client.bound && peer &&
        peer->node == o.client.node && peer->port == o.client.port;
}

bool bb_nas_owner_available(unsigned sub, const cbq_result &r)
{
    if (sub >= 2) return false;
    const auto &o = bb_nas_state.owners[sub];
    return o.client.local_port && o.epoch == bb_native_control.epoch && o.client.bound &&
        r.node == o.client.node && r.port == o.client.port;
}

bool bb_nas_owner_serving()
{
    for (unsigned s = 0; s < 2; ++s) {
        const auto &o = bb_nas_state.owners[s];
        if (o.client.local_port && o.client.bound && o.epoch == bb_native_control.epoch) return true;
    }
    return false;
}

void bb_nas_state_request(const cbq_result &r, const uint8_t *sdu)
{
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    if (r.service != kNasService || slot >= XIGUA_BB_QRTR_LIFETIME_PORTS ||
        r.len < 7 || sdu[0] != 0 ||
        cbd_rd16(sdu + 5) != r.len - 7)
        return;
    auto &host = bb_nas_state.hosts[slot];
    const uint16_t message = cbd_rd16(sdu + 3);
    if (message == QmNasBind) {
        if (r.len == 11 && sdu[7] == 1 && cbd_rd16(sdu + 8) == 1 && sdu[10] <= 1) {
            const uint8_t phys = bb_xigua_alias_allowed() ? 1u : sdu[10];
            bb_nas_client_sub[slot] = phys;
            host.sub = phys;
            host.explicit_bind = true;
            host.requests_logical_primary = sdu[10] == 0;
        } else {
            host.requests_logical_primary = false;
        }
        return;
    }
    if (message == kNasGetSignal && r.len == 7) {
        host.signal_client = true;
        return;
    }
    if (message != kNasRegisterEvents) return;
    uint32_t length = 0;
    const uint8_t *signal = cbd_find(sdu, r.len, kNasRegisterSignal, &length);
    if (signal && length == 1 && *signal <= 1) host.signal_client = *signal != 0;
    length = 0;
    const uint8_t *flag = cbd_find(sdu, r.len, kNasRegisterSystem, &length);
    if (flag && length == 1 && *flag <= 1) {
        host.subscribe_txn = *flag ? cbd_rd16(sdu + 1) : 0;
        host.subscribed = false;
    }
}

bool bb_nas_proxy_signal_subscription(const cbq_result &r, const uint8_t *sdu)
{
    (void)r;
    (void)sdu;
    return false;
}

// Filter Apple-private notification TLVs from NAS Register Indications (0x03)
// if a request ever bypasses the shared multiplexer before control admission.
bool bb_nas_handle_register(const cbq_result &r, const uint8_t *&sdu, unsigned &bytes)
{
    if (r.service != kNasService || bytes < 7 || sdu[0] != 0 ||
        cbd_rd16(sdu + 3) != kNasRegisterEvents || cbd_rd16(sdu + 5) != bytes - 7 ||
        !cbd_sdu_ok(sdu, bytes))
        return false;

    static uint8_t translated[256];
    uint8_t seen[32] = {};
    unsigned used = 7;
    for (unsigned at = 7; at < bytes;) {
        const unsigned type = sdu[at];
        const unsigned size = cbd_rd16(sdu + at + 1);
        if (seen[type / 8] & (1u << (type % 8))) return false;
        seen[type / 8] |= static_cast<uint8_t>(1u << (type % 8));
        if ((type >= 0x10 && type <= 0x20 && type != 0x11 && type != 0x16 && size == 1) ||
            (type == 0x21 && size == 2)) {
            const unsigned count = cbd_tlv(translated + used, sizeof(translated) - used,
                                           type, sdu + at + 3, size);
            if (!count) return false;
            used += count;
        }
        at += 3 + size;
    }
    if (bytes > 7 && used == 7) {
        const unsigned n = cbq_private_answer(sdu, r.service, r.cid, CBQ_ERR_NOT_SUPPORTED,
                                              nullptr, 0, bb_out, sizeof bb_out);
        if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
        static unsigned dropped_only_private;
        if (dropped_only_private++ < 16)
            printf("XIGUA NAS state: private-only register events cid=%u txn=%u bytes=%u\n",
                   r.cid, cbd_rd16(sdu + 1), bytes);
        return true;
    }
    if (used >= bytes) return false;
    memcpy(translated, sdu, 7);
    cbq_wr16(translated + 5, used - 7);
    bytes = used;
    sdu = translated;
    return false;
}

void bb_nas_state_binding(const cbq_result &r, const uint8_t *sdu)
{
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    if (r.service != kNasService || slot >= XIGUA_BB_QRTR_LIFETIME_PORTS ||
        r.len < 7 || sdu[0] != 0 || cbd_rd16(sdu + 3) != QmNasBind) return;
    auto &host = bb_nas_state.hosts[slot];
    host.bound_secondary = false;
    host.bind_txn = r.len == 11 && sdu[7] == 1 && cbd_rd16(sdu + 8) == 1 && sdu[10] == 1
        ? cbd_rd16(sdu + 1) : 0;
}

void bb_nas_state_register_reply(const cbq_result &r, const uint8_t *sdu, unsigned bytes)
{
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    if (r.service != kNasService || slot >= XIGUA_BB_QRTR_LIFETIME_PORTS ||
        bytes < 14 || sdu[0] != 2 || cbd_rd16(sdu + 5) != bytes - 7)
        return;
    auto &host = bb_nas_state.hosts[slot];
    const unsigned transaction = cbd_rd16(sdu + 1);
    if (!transaction) return;
    uint32_t length = 0;
    const uint8_t *result = cbd_find(sdu, bytes, 2, &length);
    const bool success = result && length == 4 && !cbd_rd32(result);
    const unsigned message = cbd_rd16(sdu + 3);
    if (message == QmNasBind && host.bind_txn == transaction) {
        host.bind_txn = 0;
        host.bound_secondary = success;
    } else if (message == kNasRegisterEvents && host.subscribe_txn == transaction) {
        host.subscribe_txn = 0;
        host.subscribed = success;
    }
}

void bb_nas_note_serving(unsigned sub, const uint8_t *sdu, unsigned bytes, uint32_t now)
{
    unsigned len = 0;
    const auto *serving = cbd_find(sdu, bytes, 1, &len);
    if (!serving || len < 5 || len != 5u + serving[4]) return;
    if (!bb_xigua_alias_allowed() || sub == 1) {
        bb_dds.registration = serving[0];
        bb_dds.cs_attach = serving[1];
        bb_dds.ps_attach = serving[2];
        bool data_rat = false;
        for (unsigned i = 0; i < serving[4]; ++i) data_rat |= serving[5 + i] == 8 || serving[5 + i] == 12;
        if (serving[0] == 1 && serving[2] == 1 && data_rat) bb_dds.registered = now;
    }
    auto &o = bb_nas_state.owners[sub];
    if (o.serving_reports++ < 16)
        printf("XIGUA NAS state: owner sub=%u serving type=%u registration=%u cs=%u ps=%u rats=%u time_ms=%u\n",
               sub, sdu[0], serving[0], serving[1], serving[2], serving[4], now);
}

bool bb_nas_slot_registered(unsigned sub)
{
    return sub < 2 && bb_nas_state.owners[sub].plmn_valid;
}

void bb_nas_note_plmn(unsigned sub, const uint8_t *sdu, unsigned bytes, uint32_t now)
{
    if (sub >= 2) return;
    uint16_t mcc = 0, mnc = 0;
    uint8_t pcs = 0;
    if (!xigua_nas_extract_plmn(sdu, bytes, &mcc, &mnc, &pcs)) return;
    auto &o = bb_nas_state.owners[sub];
    const bool changed = !o.plmn_valid || o.plmn_mcc != mcc || o.plmn_mnc != mnc || o.plmn_pcs != pcs;
    o.plmn_valid = true;
    o.plmn_mcc = mcc;
    o.plmn_mnc = mnc;
    o.plmn_pcs = pcs;
    if (changed) {
        o.opname_queried = false;
        o.opname_attempts = 0;
        if (!o.pending && !o.register_pending && !o.opname_pending &&
            !o.syspref_pending && !o.syspref_set_pending)
            o.due = now;
        printf("XIGUA NAS opname: sub=%u plmn=%u-%0*u pcs=%u time_ms=%u\n",
               sub, mcc, pcs ? 3 : 2, mnc, pcs, now);
        bb_activation_on_slot_registered(sub);
    }
}

void bb_nas_note_system(unsigned sub, const QmServiceState &radio, uint32_t now)
{
    const auto packet = [](const QmServiceRatState &rat) {
        return rat.service == 2 && rat.true_service == 2 && (rat.domain == 2 || rat.domain == 3);
    };
    if (!bb_nas_owner_active(sub) || (!packet(radio.lte) && !packet(radio.nr))) return;
    if (!bb_xigua_alias_allowed() || sub == 1) {
        bb_dds.registration = 1;
        bb_dds.ps_attach = 1;
        bb_dds.registered = now;
    }
}

bool bb_nas_answer_signal(const cbq_result &r, const uint8_t *request);
void bb_nas_ack_consumers();

void bb_nas_relay_answer(const cbq_result &r, const uint8_t *request, unsigned error)
{
    const unsigned n = cbq_private_answer(request, r.service, r.cid, error,
                                          nullptr, 0, bb_out, sizeof bb_out);
    if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
}

// Multiplex all CommCenter NAS clients onto two internal MPSS NAS owners
// (owners[0] for SIM 1 / sub 0, owners[1] for SIM 2 / sub 1).
bool bb_nas_relay_request(const cbq_result &r, const uint8_t *sdu)
{
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    if (r.service != kNasService || r.channel >= CBQ_CHANNELS || slot >= bb_qmux.modem_slots ||
        !bb_nas_control_ready(bb_now_ms()) ||
        r.len < 7 || r.len - 7 != cbd_rd16(sdu + 5) || !cbd_sdu_ok(sdu, r.len)) return false;
    auto &state = bb_nas_state;
    auto &host = state.hosts[slot];
    const unsigned message = cbd_rd16(sdu + 3), txn = cbd_rd16(sdu + 1);
    if (message == QmNasBind) {
        unsigned length = 0;
        const auto *sub_v = cbd_find(sdu, r.len, 1, &length);
        if (r.len != 11 || !sub_v || length != 1 || *sub_v > 1 || !txn) {
            bb_nas_relay_answer(r, sdu, CBQ_ERR_NOT_SUPPORTED);
            return true;
        }
        const unsigned phys = bb_xigua_alias_allowed() ? 1u : *sub_v;
        if (!bb_nas_owner_available(phys, r)) {
            bb_nas_relay_answer(r, sdu, kNasInformationUnavailable);
            return true;
        }
        if (!host.explicit_bind || host.sub != phys) {
            host.system_delivered = 0;
            host.signal_delivered = 0;
            host.serving_delivered = 0;
            host.operator_name_delivered = 0;
            host.ims_pref_delivered = 0;
        }
        host.sub = static_cast<uint8_t>(phys);
        host.explicit_bind = true;
        host.requests_logical_primary = *sub_v == 0;
        host.bound_secondary = phys == 1;
        bb_nas_client_sub[slot] = static_cast<uint8_t>(phys);
        bb_signal_binding[slot].explicit_bind = 1;
        bb_nas_relay_answer(r, sdu, 0);
        static unsigned reports;
        if (reports++ < 48)
            printf("XIGUA NAS shared binding: verified cid=%u logical=%u physical=%u time_ms=%u\n",
                   r.cid, *sub_v, phys, bb_now_ms());
        return true;
    }
    const unsigned sub = bb_nas_host_sub(slot);
    auto &owner = state.owners[sub];
    const bool available = bb_nas_owner_available(sub, r);
    if (message == kNasRegisterEvents) {
        bool has_standard = false, system_valid = false, signal_valid = false;
        bool serving_valid = false, opname_valid = false, ims_pref_valid = false;
        uint8_t system_val = 0, signal_val = 0, serving_val = 0, opname_val = 0, ims_pref_val = 0;
        static unsigned reg_logs;
        const bool log_reg = reg_logs < 64;
        if (log_reg) ++reg_logs;
        for (unsigned at = 7; at < r.len;) {
            const unsigned type = sdu[at];
            const unsigned sz = cbd_rd16(sdu + at + 1);
            const uint8_t *val = sdu + at + 3;
            if (log_reg)
                printf("XIGUA NAS register: cid=%u sub=%u tlv=0x%x sz=%u v0=%u\n",
                       r.cid, sub, type, sz, sz ? val[0] : 0u);
            if ((type >= 0x10 && type <= 0x20 && type != 0x11 && type != 0x16 && sz == 1 && *val <= 1) ||
                (type == 0x21 && sz == 2) ||
                (type == XIGUA_NAS_REG_IMS_PREF_TLV && sz == 1 && *val <= 1)) {
                has_standard = true;
                if (type == kNasRegisterSystem) { system_valid = true; system_val = *val; }
                if (type == kNasRegisterSignal) { signal_valid = true; signal_val = *val; }
                if (type == kNasRegisterServing) { serving_valid = true; serving_val = *val; }
                if (type == kNasRegisterOperatorName) { opname_valid = true; opname_val = *val; }
                if (type == XIGUA_NAS_REG_IMS_PREF_TLV) { ims_pref_valid = true; ims_pref_val = *val; }
            }
            at += 3 + sz;
        }
        if (!has_standard) {
            bb_nas_relay_answer(r, sdu, CBQ_ERR_NOT_SUPPORTED);
            return true;
        }
        if (available && owner.registered && txn) {
            if (system_valid) {
                host.subscribed = system_val != 0;
                host.subscribe_txn = 0;
                host.system_delivered = 0;
            }
            if (signal_valid) {
                host.signal_proxied = signal_val != 0;
                host.signal_client = signal_val != 0;
                host.signal_subscribe_txn = 0;
                host.signal_delivered = 0;
            }
            if (serving_valid) {
                host.serving_subscribed = serving_val != 0;
                host.serving_delivered = 0;
            }
            if (opname_valid) {
                host.operator_name_subscribed = opname_val != 0;
                host.operator_name_delivered = 0;
            }
            if (ims_pref_valid) {
                host.ims_pref_subscribed = ims_pref_val != 0;
                host.ims_pref_delivered = 0;
            }
            bb_nas_relay_answer(r, sdu, 0);
            bb_nas_ack_consumers();
        } else {
            bb_nas_relay_answer(r, sdu, kNasInformationUnavailable);
        }
        return true;
    }
    if (message == XIGUA_NAS_GET_IMS_PREF) {
        const uint32_t now = bb_now_ms();
        uint8_t tlv[16];
        unsigned tlen = 0;
        if (available && owner.ims_pref.valid) {
            tlen = xigua_nas_ims_pref_encode_tlv(XIGUA_NAS_IMS_PREF_RESP_TLV,
                                                 owner.ims_pref.radio_if, owner.ims_pref.mask,
                                                 tlv, sizeof(tlv));
        }
        const unsigned n = cbq_private_answer(sdu, r.service, r.cid,
                                              tlen ? 0u : kNasInformationUnavailable,
                                              tlen ? tlv : nullptr, tlen, bb_out, sizeof(bb_out));
        if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
        static unsigned ims_get_logs;
        if (ims_get_logs++ < 32)
            printf("XIGUA NAS ims_pref: get sub=%u cid=%u valid=%u rat=0x%x mask=%llu time_ms=%u\n",
                   sub, r.cid, owner.ims_pref.valid, owner.ims_pref.radio_if,
                   (unsigned long long)owner.ims_pref.mask, now);
        return true;
    }
    if (message == XIGUA_NAS_UPDATE_IMS_STATUS || message == XIGUA_NAS_IMS_SUB_CHANGE ||
        message == XIGUA_NAS_SET_IMS_PROC_TYPE || message == XIGUA_NAS_STOP_IMS_REG_UAC) {
        bb_nas_relay_answer(r, sdu, available ? 0u : kNasInformationUnavailable);
        return true;
    }
    if (message == XIGUA_NAS_UPDATE_VONR) {
        uint32_t vonr_state = 0;
        const bool ok = xigua_nas_vonr_request_valid(sdu, r.len, &vonr_state) != 0;
        bb_nas_relay_answer(r, sdu, ok ? 0u : CBQ_ERR_NOT_SUPPORTED);
        static unsigned vonr_logs;
        if (ok && vonr_logs++ < 32)
            printf("XIGUA NAS vonr: sub=%u cid=%u state=%u time_ms=%u\n",
                   sub, r.cid, vonr_state, bb_now_ms());
        return true;
    }
    if (message == XIGUA_NAS_START_IMS_REG_UAC) {
        const uint8_t rat = owner.ims_pref.valid && owner.ims_pref.radio_if
            ? owner.ims_pref.radio_if : XIGUA_NAS_RAT_NR5G;
        const uint32_t uac_status = XIGUA_NAS_UAC_STATUS_ALLOWED;
        uint8_t tlv[12];
        const unsigned tlen = xigua_nas_uac_encode_status_tlv(uac_status, tlv, sizeof(tlv));
        const unsigned n = cbq_private_answer(sdu, r.service, r.cid,
                                              available && tlen ? 0u : kNasInformationUnavailable,
                                              available && tlen ? tlv : nullptr,
                                              available && tlen ? tlen : 0u,
                                              bb_out, sizeof(bb_out));
        if (n) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, n);
        static unsigned uac_reg_logs;
        if (uac_reg_logs++ < 32)
            printf("XIGUA NAS uac_reg: start sub=%u cid=%u rat=0x%x status=%u time_ms=%u\n",
                   sub, r.cid, rat, uac_status, bb_now_ms());
        return true;
    }
    if (message == XIGUA_NAS_IMS_CALL_STATE) {
        uint32_t call_status = 0;
        uint64_t call_type = 0;
        const bool parsed = xigua_nas_call_state_parse(sdu, r.len, &call_status, &call_type) != 0;
        bb_nas_relay_answer(r, sdu, available ? 0u : kNasInformationUnavailable);
        if (available && parsed && call_status == XIGUA_NAS_CALL_STATUS_START) {
            const uint8_t rat = owner.ims_pref.valid && owner.ims_pref.radio_if
                ? owner.ims_pref.radio_if : XIGUA_NAS_RAT_NR5G;
            const uint32_t uac_resp = XIGUA_NAS_UAC_STATUS_ALLOWED;
            uint8_t ind[64];
            const unsigned ind_len = xigua_nas_build_uac_call_ind(uac_resp, call_type, rat, 0u,
                                                                  ind, sizeof(ind));
            if (ind_len && CBQ_HDR + ind_len <= sizeof(bb_out)) {
                const unsigned hdr = cbq_frame_header(bb_out, ind_len, kNasService, r.cid);
                memcpy(bb_out + hdr, ind, ind_len);
                bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, hdr + ind_len);
            }
            static unsigned uac_call_logs;
            if (uac_call_logs++ < 48)
                printf("XIGUA NAS uac_call: sub=%u cid=%u call_type=0x%llx rat=0x%x resp=%u time_ms=%u\n",
                       sub, r.cid, (unsigned long long)call_type, rat, uac_resp, bb_now_ms());
        }
        return true;
    }
    if (message == XIGUA_NAS_SET_SYS_SEL_PREF) {
        static unsigned relay33_logs;
        if (relay33_logs++ < 16) {
            char tlvs[128] = {};
            unsigned pos = 0;
            for (unsigned at = 7; at + 3 <= r.len && pos + 8 < sizeof(tlvs);) {
                const unsigned t = sdu[at], z = cbd_rd16(sdu + at + 1);
                if (z > r.len - (at + 3)) break;
                pos += static_cast<unsigned>(snprintf(tlvs + pos, sizeof(tlvs) - pos,
                                                      "%s%02x:%u", pos ? "," : "", t, z));
                at += 3 + z;
            }
            printf("XIGUA NAS relay33: sub=%u cid=%u bytes=%u tlvs=%s time_ms=%u\n",
                   sub, r.cid, r.len, tlvs, bb_now_ms());
        }
    }
    switch (message) {
    case 0x20: case 0x24: case 0x25: case 0x31: case 0x33: case 0x34:
    case 0x38: case 0x39: case 0x44: case 0x4d: case 0x4f: case 0x50: case 0x6c:
        break;
    default:
        bb_nas_relay_answer(r, sdu, CBQ_ERR_NOT_SUPPORTED);
        return true;
    }
    if (bb_nas_answer_signal(r, sdu)) return true;
    uint8_t request[512];
    if (!available || !txn || r.len > sizeof request || state.relay_serial == UINT16_MAX) {
        bb_nas_relay_answer(r, sdu, kNasInformationUnavailable);
        return true;
    }
    for (auto &entry : state.relay) {
        if (entry.modem_txn) continue;
        const uint16_t modem_txn = ++state.relay_serial;
        memcpy(request, sdu, r.len);
        cbq_wr16(request + 1, modem_txn);
        if (bb_queue_tx(owner.client.local_port, owner.client.node, owner.client.port, request, r.len)) {
            entry = {modem_txn, uint16_t(txn), uint16_t(message), uint16_t(slot), uint8_t(sub), bb_now_ms()};
            return true;
        }
        break;
    }
    bb_nas_relay_answer(r, sdu, kNasInformationUnavailable);
    return true;
}

void bb_nas_relay_expire(uint32_t now, bool closing, unsigned match_sub = 2)
{
    auto &state = bb_nas_state;
    for (auto &entry : state.relay) {
        if (!entry.modem_txn) continue;
        if (match_sub < 2 && entry.sub != match_sub) continue;
        const auto &client = bb_qmux.client[entry.slot];
        if (client.used && !closing && now - entry.sent_ms < kNasReadTimeout) continue;
        if (client.used) {
            const unsigned bytes = cbq_private_message(CBQ_QMI_RESPONSE, entry.host_txn, entry.message,
                                                       kNasService, client.cid, kNasInformationUnavailable, nullptr, 0,
                                                       bb_out, sizeof bb_out);
            if (bytes) bb_push(client.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, bytes);
        }
        entry = {};
    }
}

void bb_nas_owner_release(unsigned sub)
{
    if (sub >= 2) return;
    auto &o = bb_nas_state.owners[sub];
    bb_nas_relay_expire(bb_now_ms(), true, sub);
    if (o.client.local_port) cbq_client_free(&bb_qmux, o.client.local_port - CBQ_PORT_BASE);
    o.client = {};
    o.pending = false;
    o.register_pending = false;
    o.opname_pending = false;
    o.opname_queried = false;
    o.opname_attempts = 0;
    o.syspref_pending = false;
    o.syspref_queried = false;
    o.syspref_set_pending = false;
    o.syspref_applied = false;
    o.plmn_valid = false;
    o.plmn_mcc = o.plmn_mnc = o.opname_mcc = o.opname_mnc = 0;
    o.plmn_pcs = o.opname_pcs = 0;
    o.register_without_opname = false;
    o.registered = false;
    o.system_size = o.signal_size = o.serving_size = o.operator_name_size = o.ims_pref_size = 0;
    o.ims_pref = {};
    bb_nas_nr_ps_promoted[sub] = 0;
}

bool bb_nas_indication_current(unsigned sub, const uint8_t *sdu, unsigned bytes, uint32_t now)
{
    return bb_nas_control_ready(now) && bb_nas_owner_active(sub) &&
        xigua_nas_control_indication_valid(sdu, bytes);
}

void bb_nas_report_signal(unsigned sub, const uint8_t *sdu, unsigned bytes, uint32_t now)
{
    static unsigned reports[2];
    if (sub >= 2 || reports[sub]++ >= 12) return;
    uint32_t nr_size = 0, lte_size = 0;
    const uint8_t *nr = cbd_find(sdu, bytes, kNasNrSignalTlv, &nr_size);
    const uint8_t *lte = cbd_find(sdu, bytes, kNasLteSignalTlv, &lte_size);
    printf("XIGUA NAS signal: sub=%u LTE_RSRP=%d NR_RSRP=%d time_ms=%u\n", sub,
           lte && lte_size == 6 ? (int16_t)cbd_rd16(lte + 2) : 32767,
           nr && nr_size == 4 ? (int16_t)cbd_rd16(nr) : 32767, now);
}

bool bb_nas_answer_signal(const cbq_result &r, const uint8_t *request)
{
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    if (r.service != kNasService || slot >= bb_qmux.modem_slots || r.len != 7 ||
        request[0] != 0 || !cbd_rd16(request + 1) ||
        cbd_rd16(request + 3) != kNasGetSignal || cbd_rd16(request + 5)) return false;
    const unsigned sub = bb_nas_host_sub(slot);
    const auto &client = bb_qmux.client[slot];
    const auto &o = bb_nas_state.owners[sub];
    const auto *peer = cbq_server_find(&bb_qmux, kNasService);
    const uint32_t now = bb_now_ms();
    if (!client.used || client.service != kNasService ||
        client.cid != r.cid || client.channel != r.channel || client.channel == CBQ_INTERNAL ||
        !o.registered || !o.signal_size || o.epoch != bb_native_control.epoch ||
        !peer || peer->node != o.client.node || peer->port != o.client.port ||
        r.node != peer->node || r.port != peer->port ||
        now - o.signal_time > kNasIndicationFresh ||
        !bb_nas_indication_current(sub, o.signal_indication, o.signal_size, now)) return false;
    uint8_t fields[32];
    unsigned used = 0;
    bool have_nr = false;
    const unsigned types[] = {kNasLteSignalTlv, kNasNrSignalTlv};
    for (const unsigned type : types) {
        uint32_t length = 0;
        const uint8_t *values = cbd_find(o.signal_indication, o.signal_size, type, &length);
        if (!xigua_nas_signal_field_valid(type, values, length)) continue;
        const unsigned count = cbd_tlv(fields + used, sizeof(fields) - used, type, values, length);
        if (!count) return false;
        used += count;
        have_nr |= type == kNasNrSignalTlv;
    }
    if (!used) return false;
    if (have_nr) {
        uint32_t length = 0;
        const uint8_t *rsrq = cbd_find(o.signal_indication, o.signal_size, 0x18, &length);
        if (rsrq && length == 2)
            used += cbd_tlv(fields + used, sizeof(fields) - used, 0x18, rsrq, length);
    }
    const unsigned size = cbq_private_answer(request, r.service, r.cid, 0, fields, used,
                                             bb_out, sizeof(bb_out));
    if (!size) return false;
    bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, size);
    return true;
}

unsigned bb_nas_publish_indication(unsigned sub, const uint8_t *sdu, unsigned bytes)
{
    if (sub >= 2) return 0;
    const auto &o = bb_nas_state.owners[sub];
    const unsigned message = cbd_rd16(sdu + 3);
    unsigned forwarded = 0;
    for (unsigned slot = 0; slot < bb_qmux.modem_slots; ++slot) {
        auto &host = bb_nas_state.hosts[slot];
        const auto &client = bb_qmux.client[slot];
        if (!client.used || client.service != kNasService || client.channel == CBQ_INTERNAL) continue;
        if (bb_nas_host_sub(slot) != sub) continue;
        bool deliver = false;
        if (message == kNasSystemIndication) {
            deliver = host.subscribed && host.system_delivered != o.system_sequence;
        } else if (message == kNasSignalIndication) {
            deliver = (host.signal_client || host.signal_proxied) && host.signal_delivered != o.signal_sequence;
        } else if (message == kNasServingSystem) {
            deliver = host.serving_subscribed && host.serving_delivered != o.serving_sequence;
        } else if (message == kNasOperatorNameIndication) {
            deliver = host.operator_name_subscribed && host.operator_name_delivered != o.operator_name_sequence;
        } else if (message == XIGUA_NAS_IMS_PREF_IND) {
            deliver = host.ims_pref_subscribed && host.ims_pref_delivered != o.ims_pref_sequence;
        }
        if (!deliver || bytes > sizeof(bb_out) - CBQ_HDR) continue;
        const unsigned header = cbq_frame_header(bb_out, bytes, kNasService, client.cid);
        memcpy(bb_out + header, sdu, bytes);
        bb_push(client.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, header + bytes);
        if (message == kNasSignalIndication) host.signal_delivered = o.signal_sequence;
        else if (message == kNasSystemIndication) host.system_delivered = o.system_sequence;
        else if (message == kNasServingSystem) host.serving_delivered = o.serving_sequence;
        else if (message == kNasOperatorNameIndication) host.operator_name_delivered = o.operator_name_sequence;
        else if (message == XIGUA_NAS_IMS_PREF_IND) host.ims_pref_delivered = o.ims_pref_sequence;
        ++forwarded;
        static unsigned fwd_logs;
        if (fwd_logs++ < 64)
            printf("XIGUA NAS state: sub=%u indication msg=%x forwarded cid=%u bytes=%u time_ms=%u\n",
                   sub, message, client.cid, bytes, bb_now_ms());
    }
    return forwarded;
}

void bb_nas_owner_poll(unsigned sub, const cbq_server *peer, uint32_t now, bool control)
{
    auto &o = bb_nas_state.owners[sub];
    if (!control || !peer ||
        (o.client.local_port && (o.epoch != bb_native_control.epoch ||
                                 peer->node != o.client.node || peer->port != o.client.port))) {
        bb_nas_owner_release(sub);
        return;
    }
    if (o.client.pending || o.pending || o.register_pending || o.opname_pending ||
        o.syspref_pending || o.syspref_set_pending) {
        if (now < o.deadline) return;
        printf("XIGUA NAS state: sub=%u timeout bound=%u register=%u opname=%u syspref=%u/%u time_ms=%u\n",
               sub, o.client.bound, o.register_pending, o.opname_pending,
               o.syspref_pending, o.syspref_set_pending, now);
        if (o.client.pending) bb_nas_owner_release(sub);
        if (o.pending && o.refresh_timeouts < 2) ++o.refresh_timeouts;
        if (o.opname_pending) o.opname_queried = true;
        if (o.syspref_pending) o.syspref_queried = true;
        if (o.syspref_set_pending) o.syspref_applied = true;
        o.pending = false;
        o.register_pending = false;
        o.opname_pending = false;
        o.syspref_pending = false;
        o.syspref_set_pending = false;
        o.due = now + kNasRetry;
        return;
    }
    if (now < o.due) return;
    if (o.serial >= kNasRelayBase - 1) return;
    o.due = now + kNasRetry;
    uint8_t request[32];
    uint16_t txn = ++o.serial;
    if (!o.client.local_port) {
        if (o.bind_attempts == 2) return;
        const int slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, kNasService);
        if (slot < 0) return;
        ++o.bind_attempts;
        printf("XIGUA NAS state: bridge bind sub=%u control=%u txn=%u time_ms=%u\n", sub, control, txn, now);
        o.epoch = bb_native_control.epoch;
        qm_nas_init(&o.client, CBQ_PORT_BASE + static_cast<unsigned>(slot),
                    peer->node, peer->port, 1, sub);
        const auto bytes = qm_nas_request(&o.client, QmNasBind, txn, request, sizeof(request));
        if (!bytes || !bb_queue_tx(o.client.local_port, peer->node, peer->port, request, bytes)) {
            bb_nas_owner_release(sub);
            return;
        }
        o.deadline = now + kNasReadTimeout;
        return;
    }
    if (!o.registered && !o.register_attempts) {
        const uint8_t subscribe_full[] = {0, static_cast<uint8_t>(txn), static_cast<uint8_t>(txn >> 8),
                                          kNasRegisterEvents, 0, 16, 0, kNasRegisterSystem, 1, 0, 1,
                                          kNasRegisterSignal, 1, 0, 1, kNasRegisterServing, 1, 0, 1,
                                          kNasRegisterOperatorName, 1, 0, 1};
        const uint8_t subscribe_min[] = {0, static_cast<uint8_t>(txn), static_cast<uint8_t>(txn >> 8),
                                         kNasRegisterEvents, 0, 12, 0, kNasRegisterSystem, 1, 0, 1,
                                         kNasRegisterSignal, 1, 0, 1, kNasRegisterServing, 1, 0, 1};
        const uint8_t *msg = o.register_without_opname ? subscribe_min : subscribe_full;
        const unsigned msg_len = o.register_without_opname ? sizeof(subscribe_min) : sizeof(subscribe_full);
        if (!bb_queue_tx(o.client.local_port, peer->node, peer->port, msg, msg_len)) return;
        o.register_pending = true;
        ++o.register_attempts;
        o.deadline = now + kNasReadTimeout;
        printf("XIGUA NAS state: bridge subscribe sub=%u txn=%u opname=%u time_ms=%u\n",
               sub, txn, !o.register_without_opname, now);
        return;
    }
    if (!o.syspref_applied) {
        const unsigned n = xigua_nas_build_syspref_data_centric(txn, request, sizeof(request));
        if (n && bb_queue_tx(o.client.local_port, peer->node, peer->port, request, n)) {
            o.syspref_set_pending = true;
            o.deadline = now + kNasReadTimeout;
            return;
        }
    }
    if (o.plmn_valid && !o.opname_queried && o.opname_attempts < 3) {
        const unsigned n = xigua_nas_build_plmn_name_req(txn, o.plmn_mcc, o.plmn_mnc, o.plmn_pcs,
                                                         request, sizeof(request));
        if (n && bb_queue_tx(o.client.local_port, peer->node, peer->port, request, n)) {
            o.opname_pending = true;
            ++o.opname_attempts;
            o.deadline = now + kNasReadTimeout;
            printf("XIGUA NAS opname: sub=%u query44 plmn=%u-%0*u pcs=%u attempt=%u time_ms=%u\n",
                   sub, o.plmn_mcc, o.plmn_pcs ? 3 : 2, o.plmn_mnc, o.plmn_pcs, o.opname_attempts, now);
            return;
        }
    }
    if (o.refresh_timeouts >= 2) return;
    const auto bytes = qm_service_state_request(kNasService, QmNasSystemInfo, txn, request, sizeof(request));
    if (!bytes || !bb_queue_tx(o.client.local_port, peer->node, peer->port, request, bytes)) return;
    o.pending = true;
    o.deadline = now + kNasReadTimeout;
    static unsigned refresh_logs[2];
    if (refresh_logs[sub]++ < 8)
        printf("XIGUA NAS state: sub=%u requested fresh system info time_ms=%u\n", sub, now);
}

void bb_nas_state_poll()
{
    const auto *peer = cbq_server_find(&bb_qmux, kNasService);
    const uint32_t now = bb_now_ms();
    const bool control = bb_nas_control_ready(now);
    bb_nas_relay_expire(now, false);
    for (unsigned sub = 0; sub < 2; ++sub)
        bb_nas_owner_poll(sub, peer, now, control);
    bb_activation_prov_poll(now);
}

void bb_nas_ack_consumers()
{
    const uint32_t now = bb_now_ms();
    for (unsigned sub = 0; sub < 2; ++sub) {
        const auto &o = bb_nas_state.owners[sub];
        if (!o.registered || !bb_nas_owner_active(sub)) continue;
        if (o.system_size && now - o.system_time <= kNasIndicationFresh &&
            bb_nas_indication_current(sub, o.system_indication, o.system_size, now))
            bb_nas_publish_indication(sub, o.system_indication, o.system_size);
        if (o.signal_size && now - o.signal_time <= kNasIndicationFresh &&
            bb_nas_indication_current(sub, o.signal_indication, o.signal_size, now))
            bb_nas_publish_indication(sub, o.signal_indication, o.signal_size);
        if (o.serving_size && now - o.serving_time <= kNasIndicationFresh)
            bb_nas_publish_indication(sub, o.serving_indication, o.serving_size);
        if (o.operator_name_size)
            bb_nas_publish_indication(sub, o.operator_name_indication, o.operator_name_size);
        if (o.ims_pref_size)
            bb_nas_publish_indication(sub, o.ims_pref_indication, o.ims_pref_size);
    }
}

unsigned bb_nas_append(uint8_t *out, unsigned capacity, const uint8_t *sdu, unsigned bytes,
                       unsigned source, unsigned target)
{
    uint32_t length = 0;
    const uint8_t *value = cbd_find(sdu, bytes, source, &length);
    return value ? cbd_tlv(out, capacity, target, value, length) : 0;
}

__attribute__((noinline)) void bb_nas_promote_nr_domain(uint8_t *sdu, unsigned bytes, unsigned sub = 0)
{
    const unsigned idx = sub < 2 ? sub : 0;
    if (bb_sim_known && !bb_sim_present[idx]) {
        bb_nas_nr_ps_promoted[idx] = 0;
        return;
    }
    const unsigned off = cbd_rd16(sdu + 3) == QmNasSystemInfo ? 0x4au : 0x4cu;
    uint8_t *info = nullptr;
    bool nr_srv = false, saw_st = false;
    for (unsigned at = 7; at + 3 <= bytes;) {
        const unsigned t = sdu[at], z = cbd_rd16(sdu + at + 1);
        at += 3;
        if (z > bytes - at) return;
        if (t == off && z == 3) { saw_st = true; nr_srv = sdu[at] == 2; }
        else if (t == off + 1 && z >= 4) info = sdu + at;
        at += z;
    }
    if (saw_st && !nr_srv) { bb_nas_nr_ps_promoted[idx] = 0; return; }
    if (!nr_srv || !info) return;
    if (info[0] == 1 && info[1] == 2) { info[1] = 3; bb_nas_nr_ps_promoted[idx] = 1; }
    if (info[2] == 1 && info[3] == 2) info[3] = 3;
}

__attribute__((noinline)) void bb_nas_update_ims_pref(unsigned sub, const uint8_t *sdu, unsigned bytes, uint32_t now)
{
    if (sub >= 2 || !sdu || !cbd_sdu_ok(sdu, bytes)) return;
    auto &o = bb_nas_state.owners[sub];
    static unsigned sysinfo_logs[2];
    const unsigned msg = cbd_rd16(sdu + 3);
    if (sysinfo_logs[sub] < 10 &&
        ((sdu[0] == 2 && msg == QmNasSystemInfo && !cbd_error(sdu, bytes)) ||
         (sdu[0] == 4 && msg == kNasSystemIndication))) {
        char tlvs[128] = {};
        unsigned pos = 0;
        for (unsigned at = 7; at + 3 <= bytes && pos + 8 < sizeof(tlvs);) {
            const unsigned t = sdu[at], z = cbd_rd16(sdu + at + 1);
            if (z > bytes - (at + 3)) break;
            pos += static_cast<unsigned>(snprintf(tlvs + pos, sizeof(tlvs) - pos,
                                                  "%s%02x:%u", pos ? "," : "", t, z));
            at += 3 + z;
        }
        ++sysinfo_logs[sub];
        printf("XIGUA NAS sysinfo: sub=%u type=%u msg=%x bytes=%u tlvs=%s time_ms=%u\n",
               sub, sdu[0], msg, bytes, tlvs, now);
    }
    if (!xigua_nas_ims_pref_observe_sysinfo(&o.ims_pref, sdu, bytes)) return;
    uint8_t ind[32];
    const unsigned n = xigua_nas_ims_pref_build_ind(o.ims_pref.radio_if, o.ims_pref.mask, ind, sizeof(ind));
    if (n && n <= sizeof(o.ims_pref_indication)) {
        memcpy(o.ims_pref_indication, ind, n);
        o.ims_pref_size = n;
        o.ims_pref_time = now;
        if (++o.ims_pref_sequence == 0) ++o.ims_pref_sequence;
        static unsigned ims_pref_logs[2];
        if (ims_pref_logs[sub]++ < 24)
            printf("XIGUA NAS ims_pref: sub=%u rat=0x%x mask=%llu nr=%u/%u lte=%u/%u time_ms=%u\n",
                   sub, o.ims_pref.radio_if, (unsigned long long)o.ims_pref.mask,
                   o.ims_pref.nr_service, o.ims_pref.nr_vops,
                   o.ims_pref.lte_service, o.ims_pref.lte_vops, now);
        bb_nas_publish_indication(sub, o.ims_pref_indication, n);
    }
}

void bb_nas_direct_reply(const cbq_result &r, uint8_t *sdu, unsigned bytes)
{
    if (r.service != kNasService || bytes < 7 || cbd_rd16(sdu + 5) != bytes - 7 ||
        !cbd_sdu_ok(sdu, bytes))
        return;
    const unsigned msg = cbd_rd16(sdu + 3);
    const bool sys_reply = sdu[0] == 2 && msg == QmNasSystemInfo && !cbd_error(sdu, bytes);
    const bool sys_ind = sdu[0] == 4 && msg == kNasSystemIndication;
    if (!sys_reply && !sys_ind) return;
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    const unsigned sub = bb_nas_host_sub(slot);
    bb_nas_promote_nr_domain(sdu, bytes, sub);
    xigua_nas_ims_pref_promote_nr_vops(sdu, bytes);
    bb_nas_update_ims_pref(sub, sdu, bytes, bb_now_ms());
}

void bb_nas_forward_state(unsigned sub, const uint8_t *sdu, unsigned bytes, const QmServiceState &radio)
{
    uint8_t tlvs[128];
    unsigned used = bb_nas_append(tlvs, sizeof(tlvs), sdu, bytes, 0x14, 0x14);
    used += bb_nas_append(tlvs + used, sizeof(tlvs) - used, sdu, bytes, 0x19, 0x19);
    used += bb_nas_append(tlvs + used, sizeof(tlvs) - used, sdu, bytes, 0x4a, 0x4c);
    used += bb_nas_append(tlvs + used, sizeof(tlvs) - used, sdu, bytes, 0x4b, 0x4d);
    unsigned forwarded = 0;
    for (unsigned slot = 0; used && slot < bb_qmux.modem_slots; ++slot) {
        const auto &host = bb_nas_state.hosts[slot];
        const auto &client = bb_qmux.client[slot];
        if (!host.subscribed || !client.used || client.service != kNasService ||
            client.channel == CBQ_INTERNAL || bb_nas_host_sub(slot) != sub) continue;
        const unsigned count = cbq_private_indication(kNasSystemIndication, kNasService, client.cid,
                                                      tlvs, used, bb_out, sizeof(bb_out));
        if (!count) continue;
        bb_nas_promote_nr_domain(bb_out + CBQ_HDR, count - CBQ_HDR, sub);
        bb_push(client.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, count);
        ++forwarded;
    }
    static unsigned fwd_state_logs[2];
    if (sub < 2 && fwd_state_logs[sub]++ < 16)
        printf("XIGUA NAS state: sub=%u LTE=%u/%u NR=%u/%u domains=%u/%u reported=%u time_ms=%u\n",
               sub, radio.lte.service, radio.lte.true_service, radio.nr.service, radio.nr.true_service,
               radio.lte.domain, radio.nr.domain, forwarded, bb_now_ms());
}

bool bb_nas_state_reply(const cbq_result &r, uint32_t node, uint32_t peer, const uint8_t *sdu, unsigned bytes)
{
    if (r.service != kNasService) return false;
    unsigned sub = 2;
    for (unsigned s = 0; s < 2; ++s) {
        if (bb_nas_state.owners[s].client.local_port &&
            r.local_port == bb_nas_state.owners[s].client.local_port) {
            sub = s;
            break;
        }
    }
    if (sub >= 2) return false;
    auto &o = bb_nas_state.owners[sub];
    auto &client = o.client;
    const uint32_t now = bb_now_ms();
    if (!bb_nas_control_ready(now) ||
        o.epoch != bb_native_control.epoch || node != client.node ||
        peer != client.port || bytes < 7 || cbd_rd16(sdu + 5) != bytes - 7 || !cbd_sdu_ok(sdu, bytes))
        return true;
    const auto transaction = cbd_rd16(sdu + 1);
    const auto message = cbd_rd16(sdu + 3);
    if (message == kNasServingSystem && sdu[0] == 4 && client.bound && o.registered) {
        bb_nas_note_serving(sub, sdu, bytes, now);
        if (bytes <= sizeof(o.serving_indication)) {
            memcpy(o.serving_indication, sdu, bytes);
            o.serving_size = bytes;
            o.serving_time = now;
            if (++o.serving_sequence == 0) ++o.serving_sequence;
            bb_nas_publish_indication(sub, o.serving_indication, bytes);
        }
        return true;
    }
    if (sdu[0] == 4 && o.registered) {
        bb_nas_ack_consumers();
        if (message == kNasSystemIndication && bytes <= sizeof(o.system_indication)) {
            memcpy(o.system_indication, sdu, bytes);
            bb_nas_promote_nr_domain(o.system_indication, bytes, sub);
            xigua_nas_ims_pref_promote_nr_vops(o.system_indication, bytes);
            bb_nas_note_plmn(sub, o.system_indication, bytes, now);
            bb_nas_update_ims_pref(sub, o.system_indication, bytes, now);
            o.system_size = bytes;
            o.system_time = now;
            if (++o.system_sequence == 0) ++o.system_sequence;
            if (bb_nas_indication_current(sub, o.system_indication, bytes, now))
                bb_nas_publish_indication(sub, o.system_indication, bytes);
        }
        if (message == kNasSignalIndication && bytes <= sizeof(o.signal_indication)) {
            bb_nas_report_signal(sub, sdu, bytes, now);
            memcpy(o.signal_indication, sdu, bytes);
            o.signal_size = bytes;
            o.signal_time = now;
            if (++o.signal_sequence == 0) ++o.signal_sequence;
            if (bb_nas_indication_current(sub, sdu, bytes, now))
                bb_nas_publish_indication(sub, sdu, bytes);
        }
        if (message == kNasOperatorNameIndication && bytes <= sizeof(o.operator_name_indication)) {
            memcpy(o.operator_name_indication, sdu, bytes);
            o.operator_name_size = bytes;
            o.operator_name_time = now;
            o.opname_queried = true;
            if (++o.operator_name_sequence == 0) ++o.operator_name_sequence;
            printf("XIGUA NAS opname: sub=%u ind=40 bytes=%u time_ms=%u\n", sub, bytes, now);
            bb_nas_publish_indication(sub, o.operator_name_indication, bytes);
        }
        return true;
    }
    if (sdu[0] == 2 && transaction >= kNasRelayBase) {
        for (auto &entry : bb_nas_state.relay) {
            if (!entry.modem_txn || entry.sub != sub || entry.modem_txn != transaction || entry.message != message)
                continue;
            const auto &host = bb_qmux.client[entry.slot];
            if (host.used && host.service == kNasService && host.channel < CBQ_CHANNELS &&
                now - entry.sent_ms < kNasReadTimeout &&
                bytes <= sizeof bb_out - CBQ_HDR) {
                if (message == 0x44 || message == kNasGetOperatorName)
                    printf("XIGUA NAS relay opname: sub=%u cid=%u msg=%x bytes=%u err=%u\n",
                           sub, host.cid, message, bytes, cbd_error(sdu, bytes));
                cbq_frame_header(bb_out, bytes, kNasService, host.cid);
                memcpy(bb_out + CBQ_HDR, sdu, bytes);
                cbq_wr16(bb_out + CBQ_HDR + 1, entry.host_txn);
                if (message == QmNasSystemInfo && !cbd_error(sdu, bytes)) {
                    bb_nas_promote_nr_domain(bb_out + CBQ_HDR, bytes, sub);
                    xigua_nas_ims_pref_promote_nr_vops(bb_out + CBQ_HDR, bytes);
                    bb_nas_update_ims_pref(sub, bb_out + CBQ_HDR, bytes, now);
                }
                bb_push(host.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, CBQ_HDR + bytes);
            }
            entry = {};
            break;
        }
        return true;
    }
    if (sdu[0] != 2 || now >= o.deadline) return true;
    if (client.pending && message == QmNasBind && transaction == client.transaction) {
        const int result = qm_nas_receive(&client, r.local_port, node, peer, client.epoch, sdu, bytes);
        printf("XIGUA NAS state: sub=%u bind status=%d bound=%u time_ms=%u\n", sub, result, client.bound, now);
        if (client.bound) o.due = now;
        else bb_nas_owner_release(sub);
    } else if (o.register_pending && message == kNasRegisterEvents && transaction == o.serial) {
        o.register_pending = false;
        uint32_t size = 0;
        const uint8_t *result = cbd_find(sdu, bytes, 2, &size);
        o.registered = result && size == 4 && !cbd_rd32(result);
        printf("XIGUA NAS state: sub=%u bridge subscribe acknowledged=%u error=%u opname=%u time_ms=%u\n",
               sub, o.registered, result && size == 4 ? cbd_rd16(result + 2) : 255u,
               !o.register_without_opname, now);
        if (o.registered) {
            o.due = now;
            bb_nas_ack_consumers();
        } else if (!o.register_without_opname) {
            o.register_without_opname = true;
            o.register_attempts = 0;
            o.due = now;
        }
    } else if (o.syspref_set_pending && message == XIGUA_NAS_SET_SYS_SEL_PREF && transaction == o.serial) {
        o.syspref_set_pending = false;
        o.syspref_applied = true;
        o.due = now;
        printf("XIGUA NAS syspref set: sub=%u err=%u time_ms=%u\n", sub, cbd_error(sdu, bytes), now);
    } else if (o.opname_pending && message == kNasGetPlmnName && transaction == o.serial) {
        o.opname_pending = false;
        const unsigned err = cbd_error(sdu, bytes);
        XiguaNasPlmnNameParts parts = {};
        uint8_t ind[sizeof(o.operator_name_indication)];
        const unsigned ind_len = !err
            ? xigua_nas_build_opname_ind_from_plmn_resp(sdu, bytes, ind, sizeof(ind), &parts)
            : 0;
        printf("XIGUA NAS opname: sub=%u reply44 plmn=%u-%0*u bytes=%u err=%u spn=%u/%u short=%u/%u long=%u/%u ind=%u time_ms=%u\n",
               sub, o.plmn_mcc, o.plmn_pcs ? 3 : 2, o.plmn_mnc, bytes, err,
               parts.spn_enc, parts.spn_len, parts.short_enc, parts.short_len,
               parts.long_enc, parts.long_len, ind_len, now);
        if (ind_len > 7) {
            memcpy(o.operator_name_indication, ind, ind_len);
            o.operator_name_size = ind_len;
            o.operator_name_time = now;
            o.opname_queried = true;
            o.opname_mcc = o.plmn_mcc;
            o.opname_mnc = o.plmn_mnc;
            o.opname_pcs = o.plmn_pcs;
            if (++o.operator_name_sequence == 0) ++o.operator_name_sequence;
            bb_nas_publish_indication(sub, o.operator_name_indication, ind_len);
            o.due = now + kNasRefresh;
        } else if (err == kNasInformationUnavailable && o.opname_attempts < 3) {
            o.due = now + kNasRetry;
        } else {
            o.opname_queried = true;
            o.due = now + kNasRefresh;
        }
    } else if (o.pending && message == QmNasSystemInfo && transaction == o.serial) {
        o.pending = false;
        o.due = now + kNasRefresh;
        QmServiceState radio = {};
        const int result = qm_service_state_response(kNasService, QmNasSystemInfo, transaction, sdu, bytes, &radio);
        if (result) {
            printf("XIGUA NAS state: sub=%u system info status=%d remote=%u time_ms=%u\n",
                   sub, result, radio.error, now);
        } else {
            static unsigned info_logs[2];
            if (info_logs[sub]++ < 12)
                printf("XIGUA NAS state: sub=%u bridge system info LTE=%u/%u NR=%u/%u time_ms=%u\n",
                       sub, radio.lte.service, radio.lte.true_service, radio.nr.service, radio.nr.true_service, now);
            bb_nas_note_plmn(sub, sdu, bytes, now);
            bb_nas_note_system(sub, radio, now);
            bb_nas_update_ims_pref(sub, sdu, bytes, now);
            if (bb_nas_owner_active(sub)) {
                bb_nas_ack_consumers();
                bb_nas_forward_state(sub, sdu, bytes, radio);
            }
        }
    }
    return true;
}
}

/* Called by the same MPSS owner before the serialized bridge poll. This does
 * not create a WDS context, change RF mode or claim packet readiness. */
extern "C" void xigua_baseband_control_context(uint64_t epoch, unsigned admitted, uint64_t deadline_ms)
{
    IOLock *lock = bb_lock;
    if (lock) IOLockLock(lock);
    bb_native_control = {epoch, deadline_ms, admitted};
    bb_native_power_context_updated(bb_now_ms());
    bb_native_boot_context_updated(bb_now_ms());
    if (lock) IOLockUnlock(lock);
}
