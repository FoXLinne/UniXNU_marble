/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * UCSI 1.2/2.0 over Qualcomm PMIC GLINK (owner 32779), aligned with Linux
 * drivers/usb/typec/ucsi/ucsi.c, ucsi_glink.c, and upstream QcomDwc3:
 *   - Init: FirstRead -> [ClearReset ->] PPM_RESET -> SET_NTFY_ENABLE(MIN) ->
 *     GET_CAPABILITY -> GET_CONNECTOR_CAP(1..N) -> [GET_ALT_MODES] ->
 *     GET_CONNECTOR_STATUS(1..N) -> SET_NTFY_ENABLE(supported_ntfy) ->
 *     PostEnableRead -> Ready
 *   - Strict UCSI 6.5.4 separate ACK_CC (bit 17) and ACK_CI (bit 16)
 *   - UCSI 6.5.2 CANCEL on unexpected CCI_BUSY (non-PPM_RESET commands)
 *   - Async IND_READ stale CC cleanup (kUcsiAckStaleCc) and GET_ERROR_STATUS
 *   - GLINK lost-reply recovery via ucsi_reply_timeout() without replaying writes
 * No I/O and no waits: the owner hands in each message and tick, and sends what
 * comes back in out. */
#ifndef QCOM_UCSI_H
#define QCOM_UCSI_H
#include <stdint.h>
#include <string.h>
#define QCOM_UCSI_OWNER 32779u
#define QCOM_UCSI_V2_BUFFER 528u
#define QCOM_UCSI_MAX_MESSAGE (12u + QCOM_UCSI_V2_BUFFER + 4u)
enum {kUcsiOpRead = 0x11, kUcsiOpWrite = 0x12, kUcsiOpNotify = 0x13};
enum {kUcsiOffVersion = 0, kUcsiOffCci = 4, kUcsiOffControl = 8, kUcsiOffMessageIn = 16};
enum : uint32_t {
    kUcsiCciNotSupported = 1u << 25,
    kUcsiCciCancelComplete = 1u << 26,
    kUcsiCciResetComplete = 1u << 27,
    kUcsiCciBusy = 1u << 28,
    kUcsiCciAckComplete = 1u << 29,
    kUcsiCciError = 1u << 30,
    kUcsiCciCommandComplete = 1u << 31
};
enum : uint16_t {
    kUcsiCapAltModeDetails = 1u << 2,
    kUcsiCapPdoDetails = 1u << 3,
    kUcsiCapExtSupplyNtfy = 1u << 5,
    kUcsiCapPdReset = 1u << 7,
    kUcsiCapGetAttentionVdo = 1u << 9,
    kUcsiCapFwUpdateReq = 1u << 10,
    kUcsiCapSecurityReq = 1u << 11,
    kUcsiCapSetRetimerMode = 1u << 12
};
static const uint64_t
    kUcsiReset = 0x01ull,
    kUcsiCancel = 0x02ull,
    kUcsiClearReset = 0x05ull,
    kUcsiCmdEnableMin = 0x05ull | (1ull << 16) | (1ull << 31),
    kUcsiEnableAll = 0x05ull | 0xdbe70000ull,
    kUcsiGetCapability = 0x06ull,
    kUcsiCmdGetConnCap = 0x07ull,
    kUcsiCmdGetAltModes = 0x0cull,
    kUcsiCmdGetCamSup = 0x0dull,
    kUcsiStatus = 0x12ull | (1ull << 16),
    kUcsiGetErrorStatus = 0x13ull,
    kUcsiAckCommand = 0x04ull | (1ull << 17),
    kUcsiAckChange = 0x04ull | (1ull << 16);

enum QcomUcsiState {
    kUcsiIdleOff,
    kUcsiFirstRead,
    kUcsiClearing,
    kUcsiResetting,
    kUcsiEnabling,
    kUcsiAckEnable,
    kUcsiAskStatus,
    kUcsiAckStatus,
    kUcsiAckChangeSent,
    kUcsiReady,
    kUcsiFailed,
    /* UCSI 1.2/2.0 init, connector-change, error-status, and recovery states */
    kUcsiEnableMin,
    kUcsiAckEnableMin,
    kUcsiGetCap,
    kUcsiAckGetCap,
    kUcsiGetConnCap,
    kUcsiAckGetConnCap,
    kUcsiGetInitStatus,
    kUcsiAckInitStatus,
    kUcsiPostEnableRead,
    kUcsiIndRead,
    kUcsiAckStaleCc,
    kUcsiCancelling,
    kUcsiAckCancel,
    kUcsiGetInitAltModes,
    kUcsiAckInitAltModes,
    kUcsiGetCamSup,
    kUcsiAckCamSup,
    kUcsiAskPostStatus,
    kUcsiAckPostStatus,
    kUcsiGetErrStatus,
    kUcsiAckErrStatus
};
enum {kUcsiPartnerDfp = 1, kUcsiPartnerUfp = 2, kUcsiPartnerCableUfp = 4};
enum {kUcsiPollMs = 20, kUcsiPollsPerCommand = 250, kUcsiBusyGracePolls = 150, kUcsiMaxRecoveries = 3};
struct QcomUcsi {
    int state;
    uint32_t buffer_bytes, version, cci, status, polls, polling, changes, errors, connection_generation;
    int change_pending, change_read;   /* connector change latched; status read and awaiting ACK_CI */
    int connected, partner, usb, status_valid;   /* latest GET_CONNECTOR_STATUS */
    uint32_t request_data_object;
    unsigned missedReplies;
    int connect_change_latched;
    /* UCSI 1.2/2.0 metadata & recovery tracking */
    uint8_t num_connectors, init_conn_idx, active_conn, pending_conn_change;
    uint16_t features;
    uint32_t last_conn_cap;
    uint64_t ntfy_mask;
    uint8_t power_op_mode, power_dir;
    uint8_t cam_supported, post_change_pending, post_loops;
    uint16_t init_alt_svid, last_err_status;
    int cmd_had_error, cmd_need_err_status, ready, cancel_next_state, err_resume_state;
    uint32_t busy_polls, recoveries;
};
static inline void ucsi_put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}
static inline uint32_t ucsi_get32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static inline uint16_t ucsi_get16(const uint8_t *p) {return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));}
static inline uint64_t ucsi_supported_ntfy(uint32_t version, uint16_t features) {
    uint64_t ntfy = 0xdbe70000ull;
    if (features != 0u) {
        if (!(features & kUcsiCapAltModeDetails)) ntfy &= ~(1ull << 24);
        if (!(features & kUcsiCapPdoDetails)) ntfy &= ~((1ull << 22) | (1ull << 21));
        if (!(features & kUcsiCapExtSupplyNtfy)) ntfy &= ~(1ull << 17);
        if (!(features & kUcsiCapPdReset)) ntfy &= ~(1ull << 23);
    }
    if (version <= 0x0120u) return ntfy;
    ntfy |= (1ull << 32); /* UCSI_NTFY_SINK_PATH_STS_CHANGE */
    if (features & kUcsiCapGetAttentionVdo) ntfy |= (1ull << 19);
    if (features & kUcsiCapFwUpdateReq) ntfy |= (1ull << 20);
    if (features & kUcsiCapSecurityReq) ntfy |= (1ull << 26);
    if (features & kUcsiCapSetRetimerMode) ntfy |= (1ull << 29);
    return ntfy;
}
static inline uint32_t ucsi_read_request(uint8_t *out) {
    ucsi_put32(out, QCOM_UCSI_OWNER); ucsi_put32(out + 4, 1); ucsi_put32(out + 8, kUcsiOpRead);
    return 12;
}
static inline uint32_t ucsi_write_request(const struct QcomUcsi *u, uint8_t *out, uint64_t control) {
    memset(out, 0, 12 + u->buffer_bytes + 4);
    ucsi_put32(out, QCOM_UCSI_OWNER); ucsi_put32(out + 4, 1); ucsi_put32(out + 8, kUcsiOpWrite);
    ucsi_put32(out + 12 + kUcsiOffControl, (uint32_t)control);
    ucsi_put32(out + 12 + kUcsiOffControl + 4, (uint32_t)(control >> 32));
    return 12 + u->buffer_bytes + 4;
}
static inline void ucsi_fail(struct QcomUcsi *u) {
    ++u->errors;
    u->state = kUcsiFailed;
    u->status_valid = 0;
    u->polling = 0;
    u->ready = 0;
}
/* The channel came up: ask for the buffer. Returns the bytes to send. */
static inline uint32_t ucsi_start(struct QcomUcsi *u, uint8_t *out) {
    memset(u, 0, sizeof *u);
    u->state = kUcsiFirstRead;
    u->num_connectors = 1;
    u->init_conn_idx = 1;
    u->active_conn = 1;
    return ucsi_read_request(out);
}
static inline uint32_t ucsi_command(struct QcomUcsi *u, int state, uint8_t *out, uint64_t control) {
    u->state = state; u->polls = 0; u->polling = 0; u->cmd_had_error = 0; u->cmd_need_err_status = 0; u->busy_polls = 0;
    return ucsi_write_request(u, out, control);
}
static inline uint32_t ucsi_ack_after_cmd(struct QcomUcsi *u, int ack_state, uint32_t cci, uint8_t *out) {
    const int had_err = (cci & (kUcsiCciError | kUcsiCciNotSupported)) != 0u;
    const int need_err_st = (cci & kUcsiCciError) != 0u && !(cci & kUcsiCciNotSupported);
    const uint32_t n = ucsi_command(u, ack_state, out, kUcsiAckCommand);
    u->cmd_had_error = had_err;
    u->cmd_need_err_status = need_err_st;
    return n;
}
static inline uint32_t ucsi_read_error_status(struct QcomUcsi *u, int resume_state, uint8_t *out) {
    u->err_resume_state = resume_state;
    return ucsi_command(u, kUcsiGetErrStatus, out, kUcsiGetErrorStatus);
}
static inline void ucsi_apply_conn_status(struct QcomUcsi *u, uint32_t cci, const uint8_t *mi) {
    const uint32_t data_len = (cci >> 8) & 0xffu;
    if (data_len < 4u) {
        ++u->errors;
        u->status_valid = 0;
        return;
    }
    /* UCSI_CONSTAT: change_connect bit 14, opmode bits 18:16, connected bit 19,
     * power_dir bit 20, partner flag USB bit 21, partner type bits 31:29. */
    const uint32_t status = ucsi_get32(mi);
    const int connected = (int)((status >> 19) & 1u);
    const int connect_change = (int)((status >> 14) & 1u);
    if (!u->status_valid || connected != u->connected || (connect_change && !u->connect_change_latched)) {
        u->connection_generation++;
    }
    if (connect_change) u->connect_change_latched = 1;
    u->status = status;
    u->request_data_object = data_len >= 8u ? ucsi_get32(mi + 4) : 0u;
    u->connected = connected;
    u->power_op_mode = (uint8_t)((status >> 16) & 7u);
    u->power_dir = (uint8_t)((status >> 20) & 1u);
    u->usb = (int)((status >> 21) & 1u);
    u->partner = (int)(status >> 29);
    u->status_valid = 1;
}
static inline uint32_t ucsi_after_cancel_or_err(struct QcomUcsi *u, int state, uint8_t *out) {
    switch (state) {
    case kUcsiEnableMin:
    case kUcsiGetCap:
    case kUcsiEnabling:
        u->state = kUcsiFailed; u->status_valid = 0; u->polling = 0; u->ready = 0; return 0;
    case kUcsiGetConnCap:
        if (u->features & kUcsiCapAltModeDetails) {
            return ucsi_command(u, kUcsiGetInitAltModes, out,
                                kUcsiCmdGetAltModes | ((uint64_t)u->init_conn_idx << 24));
        }
        return ucsi_command(u, kUcsiGetInitStatus, out, 0x12ull | ((uint64_t)u->init_conn_idx << 16));
    case kUcsiGetInitAltModes:
        return ucsi_command(u, kUcsiGetInitStatus, out, 0x12ull | ((uint64_t)u->init_conn_idx << 16));
    case kUcsiGetInitStatus:
        if (u->init_conn_idx < u->num_connectors) {
            u->init_conn_idx++;
            return ucsi_command(u, kUcsiGetConnCap, out, kUcsiCmdGetConnCap | ((uint64_t)u->init_conn_idx << 16));
        }
        u->ntfy_mask = ucsi_supported_ntfy(u->version, u->features);
        return ucsi_command(u, kUcsiEnabling, out, 0x05ull | u->ntfy_mask);
    case kUcsiAskStatus:
    case kUcsiGetCamSup:
        if (u->change_read || u->pending_conn_change) {
            u->pending_conn_change = 0;
            u->change_read = 0; u->changes++;
            return ucsi_command(u, kUcsiAckChangeSent, out, kUcsiAckChange);
        }
        u->post_loops = 0;
        u->state = kUcsiReady; u->polling = 0; return 0;
    case kUcsiAskPostStatus:
        u->post_loops = 0;
        u->state = kUcsiReady; u->polling = 0; return 0;
    case kUcsiGetErrStatus:
        return ucsi_after_cancel_or_err(u, u->err_resume_state, out);
    default:
        u->state = u->ready ? kUcsiReady : kUcsiFailed;
        if (u->state == kUcsiFailed) u->status_valid = 0;
        u->polling = 0;
        return 0;
    }
}
static inline uint32_t ucsi_busy_cancel(struct QcomUcsi *u, uint8_t *out) {
    u->cmd_had_error = 1;
    u->errors++;
    u->cancel_next_state = u->state;
    return ucsi_command(u, kUcsiCancelling, out, kUcsiCancel);
}
/* A complete read answer. */
static inline uint32_t ucsi_advance(struct QcomUcsi *u, uint8_t *out, const uint8_t *buffer) {
    const uint32_t cci = ucsi_get32(buffer + kUcsiOffCci);
    const uint8_t *mi = buffer + kUcsiOffMessageIn;
    u->cci = cci;
    if (!u->version) u->version = ucsi_get16(buffer + kUcsiOffVersion);
    /* Check BUSY: poll briefly for transient PPM busy before escalating to CANCEL per UCSI 6.5.2. */
    if (cci & kUcsiCciBusy) {
        if (u->state == kUcsiPostEnableRead || u->state == kUcsiIndRead) {
            if (++u->busy_polls < kUcsiBusyGracePolls) {
                u->polling = 1;
                return 0;
            }
            u->state = kUcsiReady; u->polling = 0; u->busy_polls = 0; return 0;
        }
        if (u->state != kUcsiResetting && u->state != kUcsiFirstRead && u->state != kUcsiReady &&
            u->state != kUcsiCancelling && u->state != kUcsiAckCancel) {
            if (u->ready && ++u->busy_polls < kUcsiBusyGracePolls) {
                u->polling = 1;
                return 0;
            }
            u->busy_polls = 0;
            return ucsi_busy_cancel(u, out);
        }
        u->polling = u->state != kUcsiReady;
        return 0;
    }
    u->busy_polls = 0;
    const uint32_t conn = (cci >> 1) & 0x7fu;
    if (conn >= 1u && conn <= 3u && !u->change_read && u->ready) {
        u->change_pending = 1;
        u->pending_conn_change = (uint8_t)conn;
    }
    switch (u->state) {
    case kUcsiFirstRead:
        if (!u->version) {ucsi_fail(u); return 0;}
        /* ucsi_reset_ppm: a latched reset completion is cleared first via SET_NTFY_ENABLE(0). */
        if (cci & kUcsiCciResetComplete) return ucsi_command(u, kUcsiClearing, out, kUcsiClearReset);
        return ucsi_command(u, kUcsiResetting, out, kUcsiReset);
    case kUcsiClearing:
        if (cci & kUcsiCciCommandComplete) return ucsi_command(u, kUcsiResetting, out, kUcsiReset);
        break;
    case kUcsiResetting:
        if (cci & kUcsiCciResetComplete) {
            if (cci & (kUcsiCciError | kUcsiCciNotSupported)) {ucsi_fail(u); return 0;}
            return ucsi_command(u, kUcsiEnableMin, out, kUcsiCmdEnableMin);
        }
        if ((cci & ~kUcsiCciResetComplete) != 0u && u->polls < 10u) {
            u->polls++;
            return ucsi_write_request(u, out, kUcsiReset);
        }
        break;
    case kUcsiEnableMin:
        if (cci & (kUcsiCciCommandComplete | kUcsiCciError | kUcsiCciNotSupported)) {
            if (cci & (kUcsiCciError | kUcsiCciNotSupported)) u->errors++;
            return ucsi_ack_after_cmd(u, kUcsiAckEnableMin, cci, out);
        }
        break;
    case kUcsiAckEnableMin:
        if (cci & kUcsiCciAckComplete) {
            if (u->cmd_need_err_status) return ucsi_read_error_status(u, kUcsiEnableMin, out);
            if (u->cmd_had_error) {u->state = kUcsiFailed; u->status_valid = 0; u->polling = 0; return 0;}
            return ucsi_command(u, kUcsiGetCap, out, kUcsiGetCapability);
        }
        break;
    case kUcsiGetCap:
        if (cci & (kUcsiCciCommandComplete | kUcsiCciError | kUcsiCciNotSupported)) {
            if (cci & (kUcsiCciError | kUcsiCciNotSupported)) {
                u->errors++;
            } else {
                uint8_t ncon = mi[4] & 0x7fu;
                if (ncon == 0u) ncon = 1u;
                if (ncon > 3u) ncon = 3u;
                u->num_connectors = ncon;
                u->features = ucsi_get16(mi + 5);
            }
            return ucsi_ack_after_cmd(u, kUcsiAckGetCap, cci, out);
        }
        break;
    case kUcsiAckGetCap:
        if (cci & kUcsiCciAckComplete) {
            if (u->cmd_need_err_status) return ucsi_read_error_status(u, kUcsiGetCap, out);
            if (u->cmd_had_error) {u->state = kUcsiFailed; u->status_valid = 0; u->polling = 0; return 0;}
            u->init_conn_idx = 1;
            return ucsi_command(u, kUcsiGetConnCap, out, kUcsiCmdGetConnCap | ((uint64_t)u->init_conn_idx << 16));
        }
        break;
    case kUcsiGetConnCap:
        if (cci & (kUcsiCciCommandComplete | kUcsiCciError | kUcsiCciNotSupported)) {
            if (cci & (kUcsiCciError | kUcsiCciNotSupported)) u->errors++;
            else if (u->init_conn_idx == 1u) u->last_conn_cap = ucsi_get32(mi);
            return ucsi_ack_after_cmd(u, kUcsiAckGetConnCap, cci, out);
        }
        break;
    case kUcsiAckGetConnCap:
        if (cci & kUcsiCciAckComplete) {
            if (u->cmd_need_err_status) return ucsi_read_error_status(u, kUcsiGetConnCap, out);
            if (u->features & kUcsiCapAltModeDetails) {
                return ucsi_command(u, kUcsiGetInitAltModes, out,
                                    kUcsiCmdGetAltModes | ((uint64_t)u->init_conn_idx << 24));
            }
            return ucsi_command(u, kUcsiGetInitStatus, out, 0x12ull | ((uint64_t)u->init_conn_idx << 16));
        }
        break;
    case kUcsiGetInitAltModes:
        if (cci & (kUcsiCciCommandComplete | kUcsiCciError | kUcsiCciNotSupported)) {
            if (!(cci & (kUcsiCciError | kUcsiCciNotSupported)) && u->init_conn_idx == 1u)
                u->init_alt_svid = ucsi_get16(mi);
            return ucsi_ack_after_cmd(u, kUcsiAckInitAltModes, cci, out);
        }
        break;
    case kUcsiAckInitAltModes:
        if (cci & kUcsiCciAckComplete) {
            if (u->cmd_need_err_status) return ucsi_read_error_status(u, kUcsiGetInitAltModes, out);
            return ucsi_command(u, kUcsiGetInitStatus, out, 0x12ull | ((uint64_t)u->init_conn_idx << 16));
        }
        break;
    case kUcsiGetInitStatus:
        if (cci & (kUcsiCciCommandComplete | kUcsiCciError | kUcsiCciNotSupported)) {
            if (cci & (kUcsiCciError | kUcsiCciNotSupported)) {u->errors++; u->status_valid = 0;}
            else if (u->init_conn_idx == 1u) ucsi_apply_conn_status(u, cci, mi);
            return ucsi_ack_after_cmd(u, kUcsiAckInitStatus, cci, out);
        }
        break;
    case kUcsiAckInitStatus:
        if (cci & kUcsiCciAckComplete) {
            if (u->cmd_need_err_status) return ucsi_read_error_status(u, kUcsiGetInitStatus, out);
            if (u->init_conn_idx < u->num_connectors) {
                u->init_conn_idx++;
                return ucsi_command(u, kUcsiGetConnCap, out, kUcsiCmdGetConnCap | ((uint64_t)u->init_conn_idx << 16));
            }
            u->ntfy_mask = ucsi_supported_ntfy(u->version, u->features);
            return ucsi_command(u, kUcsiEnabling, out, 0x05ull | u->ntfy_mask);
        }
        break;
    case kUcsiEnabling:
        if (cci & (kUcsiCciCommandComplete | kUcsiCciError | kUcsiCciNotSupported)) {
            if (cci & (kUcsiCciError | kUcsiCciNotSupported)) u->errors++;
            return ucsi_ack_after_cmd(u, kUcsiAckEnable, cci, out);
        }
        break;
    case kUcsiAckEnable:
        if (cci & kUcsiCciAckComplete) {
            if (u->cmd_need_err_status) return ucsi_read_error_status(u, kUcsiEnabling, out);
            if (u->cmd_had_error) {u->state = kUcsiFailed; u->status_valid = 0; u->polling = 0; return 0;}
            u->ready = 1; u->recoveries = 0; u->post_loops = 0;
            u->state = kUcsiPostEnableRead; u->polls = 0; u->polling = 0;
            return ucsi_read_request(out);
        }
        break;
    case kUcsiPostEnableRead:
    case kUcsiIndRead:
        if (conn >= 1u && conn <= 3u) {
            u->active_conn = (uint8_t)conn;
            u->change_pending = 0;
            u->pending_conn_change = (uint8_t)conn;
            u->change_read = 1;
            return ucsi_command(u, kUcsiAskStatus, out, 0x12ull | ((uint64_t)conn << 16));
        }
        if (u->state == kUcsiIndRead && (cci & (kUcsiCciCommandComplete | kUcsiCciError))) {
            return ucsi_command(u, kUcsiAckStaleCc, out, kUcsiAckCommand);
        }
        u->state = kUcsiReady; u->polling = 0;
        return 0;
    case kUcsiAckStaleCc:
        if (cci & kUcsiCciAckComplete) {
            u->state = kUcsiReady; u->polling = 0;
            return 0;
        }
        break;
    case kUcsiCancelling:
        if (cci & (kUcsiCciCancelComplete | kUcsiCciCommandComplete | kUcsiCciError | kUcsiCciNotSupported)) {
            return ucsi_command(u, kUcsiAckCancel, out, kUcsiAckCommand);
        }
        break;
    case kUcsiAckCancel:
        if (cci & kUcsiCciAckComplete) {
            return ucsi_after_cancel_or_err(u, u->cancel_next_state, out);
        }
        break;
    case kUcsiAskStatus:
        if (cci & (kUcsiCciError | kUcsiCciNotSupported)) {
            u->errors++;
            u->status_valid = 0;
            return ucsi_ack_after_cmd(u, kUcsiAckStatus, cci, out);
        }
        if (cci & kUcsiCciCommandComplete) {
            if (u->active_conn == 1u) ucsi_apply_conn_status(u, cci, mi);
            return ucsi_ack_after_cmd(u, kUcsiAckStatus, cci, out);
        }
        break;
    case kUcsiAckStatus:
        if (cci & kUcsiCciAckComplete) {
            if (u->cmd_need_err_status) return ucsi_read_error_status(u, kUcsiAskStatus, out);
            if (u->change_read) {
                return ucsi_command(u, kUcsiGetCamSup, out, kUcsiCmdGetCamSup | ((uint64_t)u->active_conn << 16));
            }
            if (u->change_pending) {
                const uint8_t next_conn = u->pending_conn_change ? u->pending_conn_change : 1u;
                u->active_conn = next_conn;
                u->change_pending = 0; u->change_read = 1;
                return ucsi_command(u, kUcsiAskStatus, out, 0x12ull | ((uint64_t)next_conn << 16));
            }
            u->post_loops = 0;
            u->state = kUcsiReady; u->polling = 0;
            return 0;
        }
        break;
    case kUcsiGetCamSup:
        if (cci & (kUcsiCciCommandComplete | kUcsiCciError | kUcsiCciNotSupported)) {
            if (!(cci & (kUcsiCciError | kUcsiCciNotSupported)) && u->active_conn == 1u)
                u->cam_supported = mi[0];
            return ucsi_ack_after_cmd(u, kUcsiAckCamSup, cci, out);
        }
        break;
    case kUcsiAckCamSup:
        if (cci & kUcsiCciAckComplete) {
            if (u->cmd_need_err_status) return ucsi_read_error_status(u, kUcsiGetCamSup, out);
            u->change_read = 0; u->pending_conn_change = 0; u->changes++;
            return ucsi_command(u, kUcsiAckChangeSent, out, kUcsiAckChange);
        }
        break;
    case kUcsiAckChangeSent:
        if (cci & kUcsiCciAckComplete) {
            u->connect_change_latched = 0;
            if (u->change_pending) {
                const uint8_t next_conn = u->pending_conn_change ? u->pending_conn_change : 1u;
                u->active_conn = next_conn;
                u->change_pending = 0; u->change_read = 1;
                return ucsi_command(u, kUcsiAskStatus, out, 0x12ull | ((uint64_t)next_conn << 16));
            }
            const uint8_t post_conn = u->active_conn ? u->active_conn : 1u;
            u->post_change_pending = 0;
            return ucsi_command(u, kUcsiAskPostStatus, out, 0x12ull | ((uint64_t)post_conn << 16));
        }
        break;
    case kUcsiAskPostStatus:
        if (cci & (kUcsiCciError | kUcsiCciNotSupported)) {
            u->errors++;
            u->post_change_pending = 0;
            return ucsi_ack_after_cmd(u, kUcsiAckPostStatus, cci, out);
        }
        if (cci & kUcsiCciCommandComplete) {
            const uint32_t st = ucsi_get32(mi);
            if (u->active_conn == 1u) ucsi_apply_conn_status(u, cci, mi);
            u->post_change_pending = ((st & 0xffffu) != 0u) ? 1u : 0u;
            return ucsi_ack_after_cmd(u, kUcsiAckPostStatus, cci, out);
        }
        break;
    case kUcsiAckPostStatus:
        if (cci & kUcsiCciAckComplete) {
            if (u->cmd_need_err_status) return ucsi_read_error_status(u, kUcsiAskPostStatus, out);
            if (u->change_pending || (u->post_change_pending && u->post_loops < 4u)) {
                const uint8_t next_conn = (u->change_pending && u->pending_conn_change)
                    ? u->pending_conn_change : (u->active_conn ? u->active_conn : 1u);
                if (!u->change_pending) u->post_loops++;
                u->post_change_pending = 0;
                u->active_conn = next_conn;
                u->change_pending = 0; u->change_read = 1;
                return ucsi_command(u, kUcsiAskStatus, out, 0x12ull | ((uint64_t)next_conn << 16));
            }
            u->post_change_pending = 0; u->post_loops = 0;
            u->state = kUcsiReady; u->polling = 0;
            return 0;
        }
        break;
    case kUcsiGetErrStatus:
        if (cci & (kUcsiCciCommandComplete | kUcsiCciError | kUcsiCciNotSupported)) {
            if (!(cci & (kUcsiCciError | kUcsiCciNotSupported))) u->last_err_status = ucsi_get16(mi);
            return ucsi_command(u, kUcsiAckErrStatus, out, kUcsiAckCommand);
        }
        break;
    case kUcsiAckErrStatus:
        if (cci & kUcsiCciAckComplete) {
            return ucsi_after_cancel_or_err(u, u->err_resume_state, out);
        }
        break;
    case kUcsiReady:
        u->polling = 0;
        u->polls = 0;
        if (u->change_pending) {
            const uint8_t next_conn = u->pending_conn_change ? u->pending_conn_change : 1u;
            u->active_conn = next_conn;
            u->change_pending = 0; u->change_read = 1; u->post_loops = 0;
            return ucsi_command(u, kUcsiAskStatus, out, 0x12ull | ((uint64_t)next_conn << 16));
        }
        return 0;
    default:
        return 0;
    }
    u->polling = 1;   /* state did not advance: tick reads again */
    return 0;
}
/* A message of the USB-C owner. Returns the bytes to send. */
static inline uint32_t ucsi_receive(struct QcomUcsi *u, const uint8_t *data, uint32_t length, uint8_t *out) {
    if (length < 12 || ucsi_get32(data) != QCOM_UCSI_OWNER || u->state == kUcsiIdleOff) return 0;
    const uint32_t opcode = ucsi_get32(data + 8);
    if (u->state == kUcsiFailed) {
        if (opcode != kUcsiOpNotify) return 0;
        const uint32_t errors = u->errors;
        const uint32_t bytes = ucsi_start(u, out);
        u->errors = errors;
        return bytes;
    }
    if (opcode == kUcsiOpNotify) {
        if (u->state == kUcsiReady) u->state = kUcsiIndRead;
        return ucsi_read_request(out);
    }
    if (opcode == kUcsiOpWrite) return ucsi_read_request(out);
    if (opcode != kUcsiOpRead || length < 16 + 48) return 0;
    const uint32_t bytes = length - 16;
    if (bytes != 48 && bytes != QCOM_UCSI_V2_BUFFER) return 0;
    u->missedReplies = 0;
    u->buffer_bytes = bytes;
    return ucsi_advance(u, out, data + 12);
}
/* Recover a lost GLINK reply by reading CCI, never replay a write. */
static inline uint32_t ucsi_reply_timeout(struct QcomUcsi *u, uint8_t *out) {
    if (u->state == kUcsiIdleOff || u->state == kUcsiFailed) return 0;
    if (++u->missedReplies > 3) {
        if (u->ready && u->recoveries < kUcsiMaxRecoveries && u->buffer_bytes) {
            u->errors++;
            u->recoveries++;
            u->missedReplies = 0;
            u->ready = 0;
            u->change_pending = 0; u->change_read = 0; u->pending_conn_change = 0;
            return ucsi_command(u, kUcsiResetting, out, kUcsiReset);
        }
        ucsi_fail(u);
        return 0;
    }
    return ucsi_read_request(out);
}
/* Every kUcsiPollMs while polling is set. Returns the bytes to send. */
static inline uint32_t ucsi_tick(struct QcomUcsi *u, uint8_t *out) {
    if (!u->polling) return 0;
    if (++u->polls > kUcsiPollsPerCommand) {
        if (u->ready && u->recoveries < kUcsiMaxRecoveries && u->buffer_bytes) {
            u->errors++;
            u->recoveries++;
            u->ready = 0;
            u->change_pending = 0; u->change_read = 0; u->pending_conn_change = 0;
            return ucsi_command(u, kUcsiResetting, out, kUcsiReset);
        }
        ucsi_fail(u);
        return 0;
    }
    u->polling = 0;
    return ucsi_read_request(out);
}
#endif
